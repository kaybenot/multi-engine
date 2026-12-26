#include "me/assets/MeshLods.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>

#include <meshoptimizer.h>

#include "me/core/JobSystem.h"
#include "me/core/Math.h"

namespace me {
namespace {

struct PositionKey {
    uint32_t bits[3];
    bool operator==(const PositionKey&) const = default;
};
struct PositionHash {
    size_t operator()(const PositionKey& k) const {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t b : k.bits) h = (h ^ b) * 1099511628211ull;
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

// Which place each vertex is at: vertices at the same position (a surface's seams) have the same one.
std::vector<uint32_t> weldedPlaces(const MeshData& mesh, uint32_t& count) {
    std::vector<uint32_t> places(mesh.vertices.size());
    std::unordered_map<PositionKey, uint32_t, PositionHash> known;
    known.reserve(mesh.vertices.size());
    for (size_t v = 0; v < places.size(); ++v) {
        PositionKey k;
        for (int i = 0; i < 3; ++i) {
            const float p = mesh.vertices[v].position[i] + 0.0f;  // (-0 and 0 are one place)
            std::memcpy(&k.bits[i], &p, sizeof(p));
        }
        places[v] = known.try_emplace(k, static_cast<uint32_t>(known.size())).first->second;
    }
    count = static_cast<uint32_t>(known.size());
    return places;
}

// Vertices where two parts meet stay: each part is simplified on its own, and a seam that moved in one of them only would open.
std::vector<unsigned char> lockSeams(const MeshData& mesh, const std::vector<SubMesh>& parts, const std::vector<uint32_t>& places, uint32_t placeCount) {
    std::vector<unsigned char> lock(mesh.vertices.size(), 0);
    if (parts.size() < 2) return lock;
    constexpr uint32_t kNone = UINT32_MAX, kSeveral = UINT32_MAX - 1;
    std::vector<uint32_t> owner(placeCount, kNone);
    for (uint32_t p = 0; p < parts.size(); ++p)
        for (uint32_t i = 0; i < parts[p].indexCount; ++i) {
            uint32_t& o = owner[places[mesh.indices[parts[p].firstIndex + i]]];
            o = o == kNone || o == p ? p : kSeveral;
        }
    for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
        if (owner[places[v]] == kSeveral) lock[v] = meshopt_SimplifyVertex_Lock;
    return lock;
}

// ---- pictures: does a copy look like the full mesh from where it is drawn?
// Both are drawn small, from a few directions, as gray surfaces in a light from above: what covers a pixel, and how bright it
// is. The simplifier's error only says how far surfaces are from each other, which says nothing about a thin stem or a leaf
// that is gone.

constexpr int kPictureSize = 160;       // pixels; larger meshes are seen in part
constexpr int kPictureSamples = 3;      // per pixel and direction
constexpr int kPictureViews = 5;
constexpr float kPictureDifference = 0.03f;  // how much its pixels may always differ (root mean square, white = 1)
constexpr float kUsualDifference = 0.1f;   // where moving the mesh changes more than this, a copy may change less: a row of dashes is no stem.
constexpr float kStemDifference = 0.75f;   // (this share of it. Among leaves, which hide each other in no order, no one sees one go)
constexpr float kPictureBias = 0.06f;   // share of the covered area a copy may lose or gain: many of them, far away, would look thin
constexpr float kPictureStep = 1.35f;   // from one size of the pixels to the next
constexpr float kLargestPixel = 1.0f / 12.0f;  // share of the mesh's size: a copy that looks wrong even at this size is of no use

struct Picture {
    std::vector<float> depth;
    std::vector<float> light;
};

struct PictureView {
    Vec3 right, up, toEye, center;
};

class Pictures {
public:
    Pictures(const MeshData& mesh, float size, bool leaves) : mesh_(mesh), size_(size), share_(leaves ? 1.0f : kStemDifference) {
        for (int i = 0; i < kPictureViews; ++i) {  // spread over the sphere; the point looked at is one of the mesh's
            const float y = 0.9f - 1.6f * (static_cast<float>(i) + 0.5f) / kPictureViews, around = static_cast<float>(i) * 2.399963f, r = std::sqrt(1.0f - y * y);
            PictureView& v = views_[i];
            v.toEye = {r * std::cos(around), y, r * std::sin(around)};
            v.right = normalize(cross(Vec3{0, 1, 0}, v.toEye));
            v.up = cross(v.toEye, v.right);
            const float* at = mesh.vertices[mesh.indices[(mesh.indices.size() * (2 * static_cast<size_t>(i) + 1)) / (2 * kPictureViews)]].position;
            v.center = {at[0], at[1], at[2]};
        }
    }

    // The smallest size of a pixel (m), `from` or more, at which the copy looks like the mesh; infinity when it does at none up to `most`.
    float pixelSize(const std::vector<uint32_t>& indices, const std::vector<MeshVertex>& more, float from, float most = std::numeric_limits<float>::infinity()) {
        for (int step = stepOf(from); pixelOf(step) <= std::min(size_ * kLargestPixel, most) || step == stepOf(from); ++step) {
            const Difference d = compare(indices, more, step);
            const float allowed = std::max(std::min(d.moved, kUsualDifference), share_ * d.moved);
            if (d.light <= std::max(allowed, kPictureDifference) && std::abs(d.cover - 1.0f) <= kPictureBias) return step == stepOf(from) ? from : std::max(from, pixelOf(step));
        }
        return std::numeric_limits<float>::infinity();
    }

    // How much the copy covers, as a share of what the mesh does, with pixels of about this size.
    float cover(const std::vector<uint32_t>& indices, const std::vector<MeshVertex>& more, float pixel) { return compare(indices, more, stepOf(pixel)).cover; }

private:
    struct Difference {
        float light = 0.0f;  // of the pixels, root mean square
        float moved = 0.0f;  // the same for the mesh and itself, moved by half a pixel: nobody sees less than that
        float cover = 1.0f;
    };
    struct Full {
        std::array<Picture, kPictureViews> views;  // (depth: how much of a pixel is covered)
        float moved = 0.0f;
    };

    // The sizes of pixels come in steps, so that the pictures of the full mesh are drawn once for all copies.
    int stepOf(float pixel) const { return std::max(static_cast<int>(std::lround(std::log(std::max(pixel / (size_ * 1e-4f), 1.0f)) / std::log(kPictureStep))), 0); }
    float pixelOf(int step) const { return size_ * 1e-4f * std::pow(kPictureStep, static_cast<float>(step)); }

    void draw(const PictureView& view, float pixel, const std::vector<uint32_t>& indices, const std::vector<MeshVertex>& more, Picture& out, float shift = 0.0f) const {
        constexpr int side = kPictureSize * kPictureSamples;
        out.depth.assign(size_t{side} * side, -std::numeric_limits<float>::infinity());
        out.light.assign(size_t{side} * side, 0.0f);
        const float scale = kPictureSamples / pixel;
        const Vec3 sun = normalize(Vec3{0.4f, 0.8f, 0.45f});
        struct Corner {
            float x, y, z, light;
        };
        const size_t own = mesh_.vertices.size(), earlier = own + mesh_.lodVertices.size();
        const float middle = (static_cast<float>(kPictureSize) * 0.5f + shift) * kPictureSamples;
        const auto corner = [&](uint32_t index) {
            const MeshVertex& v = index < own ? mesh_.vertices[index] : index < earlier ? mesh_.lodVertices[index - own] : more[index - earlier];
            const Vec3 p = Vec3{v.position[0], v.position[1], v.position[2]} - view.center, n{v.normal[0], v.normal[1], v.normal[2]};
            const float facing = dot(n, view.toEye) < 0.0f ? -1.0f : 1.0f;  // (leaves are seen from both sides)
            return Corner{dot(p, view.right) * scale + middle, dot(p, view.up) * scale + middle, dot(p, view.toEye), 0.25f + 0.75f * std::max(0.0f, facing * dot(n, sun))};
        };
        for (size_t t = 0; t + 2 < indices.size(); t += 3) {
            const Corner a = corner(indices[t]), b = corner(indices[t + 1]), c = corner(indices[t + 2]);
            const float left = std::min({a.x, b.x, c.x}), right = std::max({a.x, b.x, c.x}), low = std::min({a.y, b.y, c.y}), high = std::max({a.y, b.y, c.y});
            if (!(right > 0.0f && left < side && high > 0.0f && low < side)) continue;
            const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            if (!(std::abs(area) > 1e-9f)) continue;
            const int x0 = static_cast<int>(std::ceil(std::max(left - 0.5f, 0.0f))), x1 = static_cast<int>(std::floor(std::min(right - 0.5f, side - 1.0f)));
            const int y0 = static_cast<int>(std::ceil(std::max(low - 0.5f, 0.0f))), y1 = static_cast<int>(std::floor(std::min(high - 0.5f, side - 1.0f)));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const float px = static_cast<float>(x) + 0.5f - a.x, py = static_cast<float>(y) + 0.5f - a.y;
                    const float wb = (px * (c.y - a.y) - py * (c.x - a.x)) / area, wc = ((b.x - a.x) * py - (b.y - a.y) * px) / area, wa = 1.0f - wb - wc;
                    if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
                    const size_t at = static_cast<size_t>(y) * side + static_cast<size_t>(x);
                    const float z = wa * a.z + wb * b.z + wc * c.z;
                    if (z <= out.depth[at]) continue;
                    out.depth[at] = z;
                    out.light[at] = wa * a.light + wb * b.light + wc * c.light;
                }
        }
    }

    // The samples of each pixel together: how much of it is covered, how bright it is.
    static void average(const Picture& in, std::vector<float>& cover, std::vector<float>& light) {
        cover.assign(size_t{kPictureSize} * kPictureSize, 0.0f);
        light.assign(size_t{kPictureSize} * kPictureSize, 0.0f);
        constexpr size_t side = kPictureSize * kPictureSamples;
        constexpr float each = 1.0f / (kPictureSamples * kPictureSamples);
        for (size_t y = 0; y < side; ++y)
            for (size_t x = 0; x < side; ++x) {
                if (std::isinf(in.depth[y * side + x])) continue;
                const size_t to = y / kPictureSamples * kPictureSize + x / kPictureSamples;
                cover[to] += each;
                light[to] += each * in.light[y * side + x];
            }
    }

    struct Sums {
        double light = 0.0, pixels = 0.0, covered = 0.0, copyCovered = 0.0;
        void add(const Picture& full, const std::vector<float>& cover, const std::vector<float>& bright) {
            for (size_t i = 0; i < cover.size(); ++i) {
                if (cover[i] <= 0.0f && full.depth[i] <= 0.0f) continue;
                const double d = bright[i] - full.light[i];
                light += d * d;
                pixels += 1.0;
                covered += full.depth[i];
                copyCovered += cover[i];
            }
        }
        float difference() const { return pixels > 0.0 ? static_cast<float>(std::sqrt(light / pixels)) : 0.0f; }
    };

    struct Scratch {  // of one view
        Picture picture;
        std::vector<float> cover, light;
        Sums sums;
    };
    // Each view on a thread of its own; the sums are added in their order, so the result is the same with any number of threads.
    template <typename Fn>
    Sums sumOf(const Fn& each) {
        JobSystem::instance().parallelFor(kPictureViews, 1, [&](size_t begin, size_t end, unsigned) {
            for (size_t v = begin; v < end; ++v) {
                scratch_[v].sums = {};
                each(v, scratch_[v]);
            }
        });
        Sums all;
        for (const Scratch& s : scratch_) {
            all.light += s.sums.light;
            all.pixels += s.sums.pixels;
            all.covered += s.sums.covered;
            all.copyCovered += s.sums.copyCovered;
        }
        return all;
    }

    Difference compare(const std::vector<uint32_t>& indices, const std::vector<MeshVertex>& more, int step) {
        const float pixel = pixelOf(step);
        const auto [known, added] = full_.try_emplace(step);
        Full& full = known->second;
        if (added) {
            full.moved = sumOf([&](size_t v, Scratch& s) {
                             draw(views_[v], pixel, mesh_.indices, {}, s.picture);
                             average(s.picture, full.views[v].depth, full.views[v].light);
                             draw(views_[v], pixel, mesh_.indices, {}, s.picture, 0.5f);
                             average(s.picture, s.cover, s.light);
                             s.sums.add(full.views[v], s.cover, s.light);
                         }).difference();
        }
        const Sums sums = sumOf([&](size_t v, Scratch& s) {
            draw(views_[v], pixel, indices, more, s.picture);
            average(s.picture, s.cover, s.light);
            s.sums.add(full.views[v], s.cover, s.light);
        });
        return {sums.difference(), full.moved, sums.covered > 0.0 ? static_cast<float>(sums.copyCovered / sums.covered) : 1.0f};
    }

    const MeshData& mesh_;
    float size_;
    float share_;  // how much of `moved` a copy may differ by where that is a lot
    PictureView views_[kPictureViews];
    std::map<int, Full> full_;  // of the full mesh, by step
    std::array<Scratch, kPictureViews> scratch_;
};

// ---- loose pieces: leaves, needles, stems, blades
// A part made of many small pieces that touch nothing cannot lose triangles for long: a leaf of two triangles is as simple as it
// gets, and leaves that go make the tree thin. So some of the pieces go, spread evenly, and the others grow until together they
// cover what all of them did ("Stochastic Simplification of Aggregate Detail", Cook, Halstead, Planck, Ryu 2007).

constexpr float kLargestGrowth = 16.0f;  // of a piece's area

struct Piece {
    std::vector<uint32_t> triangles;  // the first index of each, in the mesh's indices
    Vec3 min{INFINITY, INFINITY, INFINITY}, max{-INFINITY, -INFINITY, -INFINITY};
    float area = 0.0f;
    uint32_t rank = 0;  // the higher the sooner it goes
    bool small = false;
    float size() const { return std::sqrt(lengthSq(max - min)); }
    bool slim() const { return area < 0.2f * lengthSq(max - min); }  // a stem, a needle, a blade
};

struct LoosePart {
    std::vector<Piece> pieces;
    std::vector<uint32_t> pieceOf;  // by place of a vertex (weldedPlaces)
    float smallArea = 0.0f;
    float leafArea = 0.0f;  // of the small ones that are not slim
    float typicalSize = 0.0f;  // of a small piece
    bool loose = false;
};

Vec3 positionOf(const MeshVertex& v) { return {v.position[0], v.position[1], v.position[2]}; }

LoosePart findPieces(const MeshData& mesh, const SubMesh& part, const std::vector<uint32_t>& places, uint32_t placeCount) {
    LoosePart out;
    std::vector<uint32_t> parent(placeCount);
    for (uint32_t i = 0; i < placeCount; ++i) parent[i] = i;
    const auto root = [&](uint32_t p) {
        while (parent[p] != p) p = parent[p] = parent[parent[p]];
        return p;
    };
    const uint32_t end = part.firstIndex + part.indexCount;
    for (uint32_t i = part.firstIndex; i + 2 < end; i += 3) {
        const uint32_t a = root(places[mesh.indices[i]]);
        parent[root(places[mesh.indices[i + 1]])] = a;
        parent[root(places[mesh.indices[i + 2]])] = a;
    }
    out.pieceOf.assign(placeCount, UINT32_MAX);
    Vec3 min{INFINITY, INFINITY, INFINITY}, max{-INFINITY, -INFINITY, -INFINITY};
    const auto grow = [](Vec3& lo, Vec3& hi, Vec3 p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    };
    for (uint32_t i = part.firstIndex; i + 2 < end; i += 3) {
        uint32_t& index = out.pieceOf[root(places[mesh.indices[i]])];
        if (index == UINT32_MAX) {
            index = static_cast<uint32_t>(out.pieces.size());
            out.pieces.emplace_back();
        }
        Piece& piece = out.pieces[index];
        piece.triangles.push_back(i);
        const Vec3 a = positionOf(mesh.vertices[mesh.indices[i]]), b = positionOf(mesh.vertices[mesh.indices[i + 1]]), c = positionOf(mesh.vertices[mesh.indices[i + 2]]);
        piece.area += 0.5f * std::sqrt(lengthSq(cross(b - a, c - a)));
        for (const Vec3& p : {a, b, c}) {
            grow(piece.min, piece.max, p);
            grow(min, max, p);
        }
    }
    for (uint32_t p = 0; p < placeCount; ++p) out.pieceOf[p] = out.pieceOf[root(p)];
    const float size = std::sqrt(lengthSq(max - min));
    float area = 0.0f;
    std::vector<uint32_t> order;
    std::vector<float> sizes;
    for (uint32_t i = 0; i < out.pieces.size(); ++i) {
        Piece& piece = out.pieces[i];
        area += piece.area;
        piece.small = piece.size() < 0.25f * size;
        if (!piece.small) continue;
        out.smallArea += piece.area;
        if (!piece.slim()) out.leafArea += piece.area;
        order.push_back(i);
        sizes.push_back(piece.size());
    }
    out.loose = order.size() >= 16 && out.smallArea >= 0.6f * area;
    if (!out.loose) return out;
    std::nth_element(sizes.begin(), sizes.begin() + static_cast<std::ptrdiff_t>(sizes.size() / 2), sizes.end());
    out.typicalSize = sizes[sizes.size() / 2];
    // Which go first: along a curve that keeps neighbors together every second one, then every second of the rest, and so on
    // (the place's bits backwards), so that no branch goes bare. What a copy keeps, the more detailed ones have too.
    const auto curve = [&](uint32_t i) {
        const Vec3 at = (out.pieces[i].min + out.pieces[i].max) * 0.5f - min;
        const float scale = 1023.0f / std::max({max.x - min.x, max.y - min.y, max.z - min.z, 1e-12f});
        const uint32_t cell[3] = {static_cast<uint32_t>(at.x * scale), static_cast<uint32_t>(at.y * scale), static_cast<uint32_t>(at.z * scale)};
        uint32_t code = 0;
        for (uint32_t bit = 0; bit < 10; ++bit)
            for (uint32_t axis = 0; axis < 3; ++axis) code |= (cell[axis] >> bit & 1u) << (bit * 3 + axis);
        return code;
    };
    std::vector<std::pair<uint32_t, uint32_t>> along;
    for (const uint32_t i : order) along.emplace_back(curve(i), i);
    std::sort(along.begin(), along.end());
    const uint32_t bits = std::bit_width(static_cast<uint32_t>(along.size() - 1));
    for (uint32_t n = 0; n < along.size(); ++n) {
        uint32_t backwards = 0;
        for (uint32_t bit = 0; bit < bits; ++bit) backwards |= (n >> bit & 1u) << (bits - 1 - bit);
        out.pieces[along[n].second].rank = backwards;
    }
    return out;
}

// Takes triangles of `indices` (a simplified loose part) until about `target` indices are left, whole pieces at a time, and lets
// the pieces that stay cover what all of them did. Grown pieces get vertices of their own, at the end of `more`.
void thinOut(const MeshData& mesh, const LoosePart& part, const std::vector<uint32_t>& places, size_t target, float correction, std::vector<uint32_t>& indices,
             std::vector<MeshVertex>& more) {
    struct Left {
        std::vector<uint32_t> indices;
        float area = 0.0f;
    };
    std::vector<Left> left(part.pieces.size());
    const auto areaOf = [&](uint32_t a, uint32_t b, uint32_t c) {
        const Vec3 p = positionOf(mesh.vertices[a]);
        return 0.5f * std::sqrt(lengthSq(cross(positionOf(mesh.vertices[b]) - p, positionOf(mesh.vertices[c]) - p)));
    };
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        Left& l = left[part.pieceOf[places[indices[i]]]];
        l.indices.insert(l.indices.end(), {indices[i], indices[i + 1], indices[i + 2]});
        l.area += areaOf(indices[i], indices[i + 1], indices[i + 2]);
    }
    std::vector<uint32_t> order;
    size_t count = 0;
    for (uint32_t i = 0; i < left.size(); ++i) {
        if (part.pieces[i].small) order.push_back(i);
        else count += left[i].indices.size();
    }
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return part.pieces[a].rank < part.pieces[b].rank; });
    std::vector<unsigned char> keep(left.size(), 0);
    for (uint32_t i = 0; i < left.size(); ++i) keep[i] = !part.pieces[i].small;
    float kept = 0.0f;
    for (const uint32_t i : order) {
        if (left[i].indices.empty()) continue;
        if (kept > 0.0f && count + left[i].indices.size() > target) break;
        count += left[i].indices.size();
        kept += part.pieces[i].area;
        keep[i] = 1;
    }
    if (!(kept > 0.0f)) return;
    const float grow = part.smallArea / kept * correction;

    indices.clear();
    std::unordered_map<uint32_t, uint32_t> moved;  // a vertex of the piece -> its own
    std::unordered_map<uint32_t, Vec3> outward;    // by place
    for (uint32_t i = 0; i < left.size(); ++i) {
        if (!keep[i] || left[i].indices.empty()) continue;
        const Piece& piece = part.pieces[i];
        const Left& l = left[i];
        const float wanted = piece.small ? piece.area * grow : piece.area * correction;
        const float ratio = l.area > 0.0f ? std::min(wanted / l.area, kLargestGrowth) : 1.0f;
        if (ratio < 1.04f) {
            indices.insert(indices.end(), l.indices.begin(), l.indices.end());
            continue;
        }
        moved.clear();
        // Leaves grow in every direction. Stems, needles and blades only get wider: each place goes where the area grows
        // the fastest, away from the middle line.
        const float size = piece.size();
        const bool slim = piece.slim();
        const Vec3 middle = (piece.min + piece.max) * 0.5f;
        const float scale = std::sqrt(ratio);
        float distance = 0.0f;
        if (slim) {
            outward.clear();
            for (size_t t = 0; t + 2 < l.indices.size(); t += 3) {
                const Vec3 p[3] = {positionOf(mesh.vertices[l.indices[t]]), positionOf(mesh.vertices[l.indices[t + 1]]), positionOf(mesh.vertices[l.indices[t + 2]])};
                const Vec3 normal = cross(p[1] - p[0], p[2] - p[0]);
                const float length = std::sqrt(lengthSq(normal));
                if (!(length > 0.0f)) continue;
                for (size_t k = 0; k < 3; ++k) {
                    Vec3& to = outward[places[l.indices[t + k]]];
                    to = to + cross(normal * (1.0f / length), p[(k + 2) % 3] - p[(k + 1) % 3]) * 0.5f;
                }
            }
            float gain = 0.0f;  // m^2 for each m
            for (const auto& [place, to] : outward) gain += std::sqrt(lengthSq(to));
            distance = gain > 0.0f ? std::min((wanted - l.area) / gain, size * 0.25f) : 0.0f;
        }
        for (const uint32_t v : l.indices) {
            const auto [it, added] = moved.try_emplace(v, static_cast<uint32_t>(mesh.vertices.size() + mesh.lodVertices.size() + more.size()));
            if (added) {
                MeshVertex copy = mesh.vertices[v];
                Vec3 p = positionOf(copy);
                if (slim) {
                    const Vec3 to = outward[places[v]];
                    const float length = std::sqrt(lengthSq(to));
                    if (length > 0.0f) p = p + to * (distance / length);
                } else {
                    p = middle + (p - middle) * scale;
                }
                copy.position[0] = p.x;
                copy.position[1] = p.y;
                copy.position[2] = p.z;
                more.push_back(copy);
            }
            indices.push_back(it->second);
        }
    }
}

}  // namespace

void buildMeshLods(MeshData& mesh, const MeshLodSettings& settings) {
    mesh.lods.clear();
    mesh.lodVertices.clear();
    const size_t vertexCount = mesh.vertices.size();
    if (!settings.enabled || !vertexCount || mesh.indices.size() / 3 <= settings.minTriangles) return;

    std::vector<SubMesh> parts = mesh.submeshes;
    if (parts.empty()) parts.push_back({0, static_cast<uint32_t>(mesh.indices.size()), 0});
    uint32_t placeCount = 0;
    const std::vector<uint32_t> places = weldedPlaces(mesh, placeCount);
    const std::vector<unsigned char> lock = lockSeams(mesh, parts, places, placeCount);
    // (moved vertices have no weights of bones and no blend shapes; ground keeps its edges)
    const bool mayThin = settings.thinLeaves && !settings.keepEdges && !mesh.skinned() && mesh.shapes.empty();
    std::vector<LoosePart> pieces(parts.size());
    if (mayThin)
        for (size_t p = 0; p < parts.size(); ++p) pieces[p] = findPieces(mesh, parts[p], places, placeCount);

    // what else should look the same: the shading normal, the texture's place, the color (its alpha too: a layer's weight)
    constexpr size_t kAttributes = 11;
    const float lightWeight = mesh.hasLightUvs() ? 0.5f : 0.0f;  // the place in the lightmap: the light would slide otherwise
    const float weights[kAttributes] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.1f, 0.1f, 0.1f, 0.1f, lightWeight, lightWeight};
    std::vector<float> attributes(vertexCount * kAttributes);
    for (size_t v = 0; v < vertexCount; ++v) {
        const MeshVertex& in = mesh.vertices[v];
        float* a = &attributes[v * kAttributes];
        for (int i = 0; i < 3; ++i) a[i] = in.normal[i];
        for (int i = 0; i < 2; ++i) a[3 + i] = in.uv[i];
        for (int i = 0; i < 4; ++i) a[5 + i] = static_cast<float>((in.color >> (i * 8)) & 255) / 255.0f;
        for (int i = 0; i < 2; ++i) a[9 + i] = static_cast<float>(in.lightUv[i]) / 65535.0f;
    }
    const float* positions = mesh.vertices[0].position;
    const unsigned int options = meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute | (settings.keepEdges ? static_cast<unsigned int>(meshopt_SimplifyLockBorder) : 0u);
    const float size = meshopt_simplifyScale(positions, vertexCount, sizeof(MeshVertex));
    if (!(size > 0.0f) || !std::isfinite(size)) return;
    std::optional<Pictures> pictures;
    if (settings.checkPictures) {
        float leaves = 0.0f, area = 0.0f;
        for (const LoosePart& part : pieces) {
            if (part.loose) leaves += part.leafArea;
            for (const Piece& piece : part.pieces) area += piece.area;
        }
        pictures.emplace(mesh, size, leaves > 0.7f * area);
    }

    const auto targetOf = [](const SubMesh& part, float share) { return std::max<size_t>(static_cast<size_t>(static_cast<float>(part.indexCount / 3) * share), 1) * 3; };

    // One way to make a copy: with `thin`, loose parts keep what they cover (thinOut); without, they are simplified like any surface.
    struct Copy {
        MeshLod lod;
        std::vector<MeshVertex> more;  // the vertices of this copy alone
        std::vector<std::vector<uint32_t>> simplified;  // by part
        size_t triangles() const { return lod.indices.size() / 3; }
    };
    const auto simplify = [&](float share, bool thin, Copy& copy) {
        copy.simplified.resize(parts.size());
        for (size_t p = 0; p < parts.size(); ++p) {  // from the full mesh every time: errors do not add up
            const SubMesh& part = parts[p];
            if (part.indexCount == 0) continue;
            const bool loose = thin && pieces[p].loose;
            const float limit = loose ? std::min(settings.maxError * size, 0.3f * pieces[p].typicalSize) : settings.maxError * size;
            std::vector<uint32_t>& out = copy.simplified[p];
            out.resize(part.indexCount);
            float error = 0.0f;
            // (Prune: bolts and other small things on a surface go as a whole when they are too small to see, loose pieces do not.
            // Sparse: only this part's vertices.)
            out.resize(meshopt_simplifyWithAttributes(out.data(), mesh.indices.data() + part.firstIndex, part.indexCount, positions, vertexCount, sizeof(MeshVertex), attributes.data(),
                                                      kAttributes * sizeof(float), weights, kAttributes, lock.data(), targetOf(part, share), limit,
                                                      options | (loose ? 0u : static_cast<unsigned int>(meshopt_SimplifyPrune)), &error));
            copy.lod.error = std::max(copy.lod.error, error);
        }
    };
    // `correction`: what loose parts should cover, as a share of what they do in the full mesh; 0: they stay as they were simplified
    const auto assemble = [&](Copy& copy, float share, float correction) {
        copy.lod.indices.clear();
        copy.lod.parts.clear();
        copy.more.clear();
        for (size_t p = 0; p < parts.size(); ++p) {
            std::vector<uint32_t> indices = copy.simplified[p];
            if (correction > 0.0f && pieces[p].loose) thinOut(mesh, pieces[p], places, targetOf(parts[p], share), correction, indices, copy.more);
            copy.lod.parts.push_back({static_cast<uint32_t>(copy.lod.indices.size()), static_cast<uint32_t>(indices.size()), parts[p].material});
            copy.lod.indices.insert(copy.lod.indices.end(), indices.begin(), indices.end());
        }
    };
    const bool anyLoose = std::any_of(pieces.begin(), pieces.end(), [](const LoosePart& p) { return p.loose; });

    size_t triangles = mesh.indices.size() / 3;
    float error = 0.0f;
    for (uint32_t level = 0; level < settings.count && triangles > settings.minTriangles; ++level) {
        const float share = std::pow(std::clamp(settings.reduction, 0.05f, 0.95f), static_cast<float>(level + 1));
        const auto simpler = [&](const Copy& c) { return c.triangles() > 0 && static_cast<float>(c.triangles()) <= static_cast<float>(triangles) * 0.85f; };
        constexpr float none = std::numeric_limits<float>::infinity();
        Copy thin;
        float thinError = none;
        if (anyLoose) {
            simplify(share, true, thin);
            assemble(thin, share, 1.0f);
            if (simpler(thin)) {
                thinError = std::max(error, thin.lod.error);
                if (pictures) {
                    // pieces lie over each other, more or less than the ones that are gone did: what they cover is measured
                    float correction = 1.0f;
                    for (int round = 0; round < 2; ++round) {
                        const float cover = pictures->cover(thin.lod.indices, thin.more, std::max(thinError, size * 0.004f));
                        if (std::abs(cover - 1.0f) < 0.02f || !(cover > 0.1f)) break;
                        correction = std::clamp(correction / cover, 0.3f, 3.0f);
                        assemble(thin, share, correction);
                    }
                    thinError = pictures->pixelSize(thin.lod.indices, thin.more, thinError);
                }
            }
        }
        const bool tooMany = static_cast<float>(mesh.lodVertices.size() + thin.more.size()) > settings.extraVertices * static_cast<float>(vertexCount);
        // the usual way needs no memory for vertices: taken when it is about as good
        const float enough = tooMany ? none : thinError * 1.2f;
        Copy copy;
        simplify(share, false, copy);
        assemble(copy, share, 0.0f);
        float copyError = simpler(copy) ? std::max(error, copy.lod.error) : none;
        if (copyError <= enough && std::isfinite(copyError) && pictures) copyError = pictures->pixelSize(copy.lod.indices, copy.more, copyError, enough);
        if (copyError > enough) {
            copy = std::move(thin);
            copyError = thinError;
        } else if (tooMany && !std::isfinite(copyError) && std::isfinite(thinError)) {
            continue;  // the next one needs half as many
        }
        if (!std::isfinite(copyError)) break;  // no gain left, or it does not look like the mesh: a simpler one would not either
        triangles = copy.triangles();
        error = copyError;
        copy.lod.error = error;
        for (const SubMesh& part : copy.lod.parts) {
            uint32_t* first = copy.lod.indices.data() + part.firstIndex;
            meshopt_optimizeVertexCache(first, first, part.indexCount, vertexCount + mesh.lodVertices.size() + copy.more.size());
        }
        mesh.lodVertices.insert(mesh.lodVertices.end(), copy.more.begin(), copy.more.end());
        mesh.lods.push_back(std::move(copy.lod));
    }
}

void buildMeshTangents(MeshData& mesh) {
    const size_t vertexCount = mesh.vertices.size();
    // the triangles that need them
    std::vector<uint32_t> corners, indices;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const uint32_t* v = &mesh.indices[t];
        if (mesh.vertices[v[0]].tangent && mesh.vertices[v[1]].tangent && mesh.vertices[v[2]].tangent) continue;
        const float *a = mesh.vertices[v[0]].uv, *b = mesh.vertices[v[1]].uv, *c = mesh.vertices[v[2]].uv;
        if (a[0] == b[0] && a[1] == b[1] && a[0] == c[0] && a[1] == c[1]) continue;  // no texture coordinates
        // seen from the side its normals point to, whichever way round the triangle is (parts mirrored by a negative scale)
        const auto position = [&](uint32_t k) { return Vec3{mesh.vertices[v[k]].position[0], mesh.vertices[v[k]].position[1], mesh.vertices[v[k]].position[2]}; };
        const auto normal = [&](uint32_t k) { return Vec3{mesh.vertices[v[k]].normal[0], mesh.vertices[v[k]].normal[1], mesh.vertices[v[k]].normal[2]}; };
        const bool inside = dot(cross(position(1) - position(0), position(2) - position(0)), normal(0) + normal(1) + normal(2)) < 0.0f;
        for (const uint32_t k : {0u, inside ? 2u : 1u, inside ? 1u : 2u}) {
            corners.push_back(static_cast<uint32_t>(t) + k);
            indices.push_back(v[k]);
        }
    }
    if (indices.empty()) return;
    // V grows downwards in the engine; the bitangent has to point to the top of the image (packTangent)
    std::vector<float> uvs(vertexCount * 2);
    for (size_t v = 0; v < vertexCount; ++v) {
        uvs[v * 2] = mesh.vertices[v].uv[0];
        uvs[v * 2 + 1] = 1.0f - mesh.vertices[v].uv[1];
    }
    std::vector<float> tangents(indices.size() * 4);
    meshopt_generateTangents(tangents.data(), indices.data(), indices.size(), mesh.vertices[0].position, vertexCount, sizeof(MeshVertex), mesh.vertices[0].normal,
                             sizeof(MeshVertex), uvs.data(), sizeof(float) * 2, meshopt_TangentCompatible | meshopt_TangentZeroFallback);
    std::unordered_map<uint64_t, uint32_t> copies;  // (vertex, tangent) -> the vertex that has it
    const bool skinned = mesh.skinned();
    std::vector<uint32_t> copied;  // what each vertex added was copied from
    for (size_t i = 0; i < indices.size(); ++i) {
        const float* t = &tangents[i * 4];
        const uint32_t v = indices[i];
        const Vec3 direction{t[0], t[1], t[2]};
        if (!(lengthSq(direction) > 0.25f)) continue;  // no area on the texture
        const uint32_t packed = packTangent(direction, t[3] < 0.0f);
        const uint64_t key = (uint64_t{v} << 32) | packed;
        auto it = copies.find(key);
        if (it == copies.end()) {
            uint32_t to = v;
            if (mesh.vertices[v].tangent == 0) {
                mesh.vertices[v].tangent = packed;
            } else if (mesh.vertices[v].tangent != packed) {
                to = static_cast<uint32_t>(mesh.vertices.size());
                MeshVertex copy = mesh.vertices[v];
                copy.tangent = packed;
                mesh.vertices.push_back(copy);
                copied.push_back(v);
                if (skinned) {
                    const SkinVertex weights = mesh.skin[v];
                    mesh.skin.push_back(weights);
                }
            }
            it = copies.emplace(key, to).first;
        }
        mesh.indices[corners[i]] = it->second;
    }
    copyShapeDeltas(mesh, copied);
}

}  // namespace me
