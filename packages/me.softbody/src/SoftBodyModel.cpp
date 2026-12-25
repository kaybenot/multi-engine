#include "me/softbody/SoftBodyModel.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"
#include "me/core/Math.h"
#include "me/core/VirtualFiles.h"
#include "me/physics/CollisionMesh.h"
#include "me/rendering/RenderingAssets.h"

namespace me {

// ------------------------------------------------------------------ .softbody

bool parseSoftBodyPaint(std::string_view text, SoftBodyPaint& out, std::string* error) {
    out = {};
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    const auto points = j.is_object() ? j.find("points") : j.end();
    if (!j.is_object() || points == j.end() || !points->is_array()) {
        if (error) *error = "not a .softbody file (a JSON object with points)";
        return false;
    }
    out.points.reserve(points->size());
    for (const nlohmann::json& p : *points) {
        if (!p.is_array() || p.size() != 4 || !std::all_of(p.begin(), p.end(), [](const nlohmann::json& v) { return v.is_number(); })) {
            if (error) *error = "a point is not four numbers (x, y, z, reach)";
            return false;
        }
        out.points.push_back({{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()}, p[3].get<float>()});
    }
    return true;
}

std::string softBodyPaintJson(const SoftBodyPaint& paint) {
    // a line per point: a change of a few points is a small difference in version control
    std::string out = "{\n  \"version\": 1,\n  \"points\": [";
    for (size_t i = 0; i < paint.points.size(); ++i) {
        const SoftBodyPaint::Point& p = paint.points[i];
        out += i ? ",\n    " : "\n    ";
        // (floats, not doubles: the shortest text that reads back the same)
        out += nlohmann::json::array({p.position.x, p.position.y, p.position.z, p.reach}).dump();
    }
    return out + (paint.points.empty() ? "]\n}\n" : "\n  ]\n}\n");
}

bool readSoftBodyPaint(const std::filesystem::path& file, SoftBodyPaint& out, std::string* error) {
    std::string text, why;
    if (!vfs::read(file, text)) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    if (parseSoftBodyPaint(text, out, &why)) return true;
    if (error) *error = file.string() + ": " + why;
    return false;
}

bool writeSoftBodyPaint(const std::filesystem::path& file, const SoftBodyPaint& paint, std::string* error) {
    const std::string text = softBodyPaintJson(paint);
    const auto write = [&](const std::filesystem::path& to) {
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();  // the last bytes go to the disk here: a full disk shows now
        return !out.fail();
    };
    // Beside it first, then in its place in one step: a crash or a full disk never leaves half a painting. (A hidden name:
    // a scan of the assets at this moment does not take it for one.)
    std::error_code ec;
    const std::filesystem::path target = std::filesystem::is_symlink(file, ec) ? std::filesystem::weakly_canonical(file, ec) : file;
    const std::filesystem::path temp = target.parent_path() / (std::filesystem::path(".") += target.filename() += ".tmp");
    if (write(temp)) {
        std::filesystem::rename(temp, target, ec);
        if (!ec) return true;
    }
    std::filesystem::remove(temp, ec);
    // a folder that takes no new files, or a file another program has open: over the old one, if there is room for it
    const std::filesystem::space_info space = std::filesystem::space(target.parent_path(), ec);
    const bool full = !ec && space.available < text.size();
    if (!full && write(target)) return true;
    if (error) *error = "cannot write " + file.string() + (full ? " (disk full)" : "");
    return false;
}

namespace {
AssetLoaderSet& loaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions paint;
            paint.kind = AssetType::SoftBody;
            paint.label = "soft body";
            manager.registerLoader<SoftBodyPaint>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<SoftBodyPaint> {
                    auto asset = std::make_shared<SoftBodyPaint>();
                    return readSoftBodyPaint(file, *asset, error) ? asset : nullptr;
                },
                [](const SoftBodyPaint& p) { return sizeof(SoftBodyPaint) + p.points.capacity() * sizeof(SoftBodyPaint::Point); }, paint);
            AssetLoaderOptions collision;  // what a dedicated server has of a model
            collision.importedExtension = ".col";
            collision.optional = true;
            collision.label = "soft body mesh";
            manager.registerLoader<CollisionMesh>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<CollisionMesh> {
                    auto asset = std::make_shared<CollisionMesh>();
                    return readCollisionMesh(file, *asset, error) ? asset : nullptr;
                },
                [](const CollisionMesh& m) { return sizeof(CollisionMesh) + m.vertices.capacity() * sizeof(Vec3) + m.indices.capacity() * sizeof(uint32_t); },
                collision);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<SoftBodyPaint>();
            manager.unregisterLoader<CollisionMesh>();
        });
    return set;
}
}  // namespace

void registerSoftBodyAssetLoaders() { loaders().ensure(); }
void unregisterSoftBodyAssetLoaders() { loaders().remove(); }

std::shared_ptr<const SoftBodyPaint> softBodyPaint(uint64_t id) {
    if (id == 0) return nullptr;
    loaders().ensure();
    return AssetManager::instance().get<SoftBodyPaint>(id);
}

// ------------------------------------------------------------------ the shape

WeldedMesh weld(const std::vector<Vec3>& vertices) {
    WeldedMesh out;
    out.pointOf.resize(vertices.size());
    Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (const Vec3& v : vertices) {
        lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
        hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
    }
    const float size = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1e-6f}), cell = size * 1e-5f;
    // vertices nearer than a cell are one point; the neighbouring cells too, or a pair on an edge of the grid stays two
    struct Cell {
        int64_t x, y, z;
        bool operator==(const Cell&) const = default;
    };
    struct CellHash {
        size_t operator()(const Cell& c) const {
            return static_cast<size_t>(static_cast<uint64_t>(c.x) * 73856093u ^ static_cast<uint64_t>(c.y) * 19349663u ^ static_cast<uint64_t>(c.z) * 83492791u);
        }
    };
    std::unordered_map<Cell, uint32_t, CellHash> cells;
    cells.reserve(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        const Vec3 v = vertices[i];
        const Cell c{static_cast<int64_t>(std::floor((v.x - lo.x) / cell)), static_cast<int64_t>(std::floor((v.y - lo.y) / cell)),
                     static_cast<int64_t>(std::floor((v.z - lo.z) / cell))};
        uint32_t found = SoftBodyModel::kNone;
        for (int64_t dx = -1; dx <= 1 && found == SoftBodyModel::kNone; ++dx)
            for (int64_t dy = -1; dy <= 1 && found == SoftBodyModel::kNone; ++dy)
                for (int64_t dz = -1; dz <= 1; ++dz)
                    if (const auto it = cells.find({c.x + dx, c.y + dy, c.z + dz}); it != cells.end() && distanceSq(out.points[it->second], v) <= cell * cell) {
                        found = it->second;
                        break;
                    }
        if (found == SoftBodyModel::kNone) {
            found = static_cast<uint32_t>(out.points.size());
            out.points.push_back(v);
            cells.emplace(c, found);
        }
        out.pointOf[i] = found;
    }
    return out;
}

std::vector<float> softBodyReach(const SoftBodyPaint& paint, const std::vector<Vec3>& points) {
    std::vector<float> reach(points.size(), -1.0f);
    if (paint.points.empty()) return reach;
    const auto key = [](Vec3 v) { return fnv1a64(std::string_view(reinterpret_cast<const char*>(&v), sizeof(v))); };
    std::unordered_map<uint64_t, uint32_t> exact;  // the mesh it was painted on: no search
    for (size_t i = 0; i < paint.points.size(); ++i) exact.emplace(key(paint.points[i].position), static_cast<uint32_t>(i));
    for (size_t i = 0; i < points.size(); ++i) {
        if (const auto it = exact.find(key(points[i])); it != exact.end() && distanceSq(paint.points[it->second].position, points[i]) == 0.0f) {
            reach[i] = paint.points[it->second].reach;
            continue;
        }
        float best = FLT_MAX;
        for (const SoftBodyPaint::Point& p : paint.points)
            if (const float d = distanceSq(p.position, points[i]); d < best) {
                best = d;
                reach[i] = p.reach;
            }
    }
    return reach;
}

void gradeSoftBodyReach(const std::vector<Vec3>& points, float perMeter, std::vector<float>& reach) {
    std::vector<Vec3> held;
    for (size_t i = 0; i < points.size() && i < reach.size(); ++i)
        if (reach[i] == 0.0f) held.push_back(points[i]);
    if (held.empty()) return;
    for (size_t i = 0; i < points.size() && i < reach.size(); ++i) {
        if (reach[i] == 0.0f) continue;
        float best = FLT_MAX;
        for (const Vec3& h : held) best = std::min(best, distanceSq(points[i], h));
        reach[i] = std::max(perMeter * std::sqrt(best), 1e-4f);  // (0 would hold it)
    }
}

namespace {

constexpr uint32_t kNone = SoftBodyModel::kNone;

bool pinned(uint32_t pins, uint32_t column, uint32_t row, uint32_t columns, uint32_t rows) {
    const bool left = column == 0, right = column == columns, top = row == 0, bottom = row == rows;
    return ((pins & kPinTopLeft) && top && left) || ((pins & kPinTopRight) && top && right) || ((pins & kPinBottomLeft) && bottom && left) ||
           ((pins & kPinBottomRight) && bottom && right) || ((pins & kPinTop) && top) || ((pins & kPinBottom) && bottom) || ((pins & kPinLeft) && left) ||
           ((pins & kPinRight) && right);
}

}  // namespace

bool softBodyPinned(uint32_t pins, Vec3 point, float width, float height) {
    const float x = point.x / std::max(width, 1e-6f), y = point.y / std::max(height, 1e-6f);
    const auto side = [](float v) { return v < -0.4999f ? 0u : v > 0.4999f ? 2u : 1u; };
    return pinned(pins, side(x), 2 - side(y), 2, 2);
}

namespace {

uint64_t contentId(const SoftBodyShape& s) {
    const auto bytes = [](const auto& v) {
        return v.empty() ? uint64_t{0} : fnv1a64(std::string_view(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(v[0])));
    };
    uint64_t h = hashCombine(bytes(s.particles), bytes(s.triangles));
    h = hashCombine(h, bytes(s.lines));
    h = hashCombine(h, bytes(s.skin));
    h = hashCombine(h, bytes(s.reach));
    return hashCombine(h, s.boneCount);
}

SoftBodyModel makeRope(const SoftBody& b) {
    SoftBodyModel m;
    const uint32_t segments = std::max(b.segments, 1u);
    auto shape = std::make_shared<SoftBodyShape>();
    for (uint32_t i = 0; i <= segments; ++i) {
        shape->particles.push_back({0.0f, -b.length * static_cast<float>(i) / static_cast<float>(segments), 0.0f});
        if (i > 0) shape->lines.insert(shape->lines.end(), {i - 1, i});
    }
    m.held.assign(segments + 1, 0);
    if (b.pins & kPinStart) m.held.front() = 1;
    if (b.pins & kPinEnd) m.held.back() = 1;
    if (b.attached != kInvalidEntity) {
        if (b.attachedPins & kPinStart) m.held.front() = 2;
        if (b.attachedPins & kPinEnd) m.held.back() = 2;
    }
    shape->id = contentId(*shape);
    m.shape = std::move(shape);
    m.mesh = tubeMeshId(segments, std::max(b.sides, 3u));
    auto mesh = std::make_shared<MeshData>();
    if (builtinMesh(m.mesh, *mesh)) m.source = std::move(mesh);
    return m;
}

}  // namespace

uint64_t softBodyShapeKey(const SoftBody& b, uint64_t mesh, uint64_t meshVersion, uint64_t paintVersion) {
    uint64_t h = hashCombine(b.form, paintVersion);
    const auto add = [&](uint64_t v) { h = hashCombine(h, v); };
    const auto addFloat = [&](float v) { h = hashCombine(h, fnv1a64(std::string_view(reinterpret_cast<const char*>(&v), sizeof(v)))); };
    switch (static_cast<SoftBodyForm>(b.form)) {
        case SoftBodyForm::Cloth:
            addFloat(b.width), addFloat(b.height), add(b.columns), add(b.rows), add(b.flags & kSoftBodyOneSided);
            break;
        case SoftBodyForm::Rope: addFloat(b.length), add(b.segments), add(b.sides); break;
        default: add(mesh), add(meshVersion), add(b.simulate); return h;
    }
    add(b.pins);
    add(b.attached != kInvalidEntity ? b.attachedPins : 0);
    return h;
}

SoftBodyModel makeSoftBodyModel(const SoftBody& b, std::shared_ptr<const MeshData> mesh, const std::vector<Vec3>* collisionVertices,
                                const std::vector<uint32_t>* collisionTriangles, const SoftBodyPaint* paint, bool useSkin) {
    SoftBodyModel m;
    if (static_cast<SoftBodyForm>(b.form) == SoftBodyForm::Rope) {
        m = makeRope(b);
        m.followsEntity = std::find(m.held.begin(), m.held.end(), 1) != m.held.end();
        m.attached = std::find(m.held.begin(), m.held.end(), 2) != m.held.end();
        return m;
    }

    const bool cloth = static_cast<SoftBodyForm>(b.form) == SoftBodyForm::Cloth;
    const uint32_t columns = std::max(b.columns, 1u), rows = std::max(b.rows, 1u);
    if (cloth) {
        m.mesh = gridMeshId(columns, rows, (b.flags & kSoftBodyOneSided) != 0);
        auto grid = std::make_shared<MeshData>();
        if (!builtinMesh(m.mesh, *grid)) return m;
        for (MeshVertex& v : grid->vertices) v.position[0] *= b.width, v.position[1] *= b.height;
        computeBounds(*grid);
        mesh = std::move(grid);
    }

    // ---- points and triangles of the surface, each once (a sheet with two sides has them twice)
    std::vector<Vec3> vertices;
    const std::vector<uint32_t>* indices = collisionTriangles;
    if (mesh) {
        vertices.reserve(mesh->vertices.size());
        for (const MeshVertex& v : mesh->vertices) vertices.push_back({v.position[0], v.position[1], v.position[2]});
        indices = &mesh->indices;
    } else if (collisionVertices) {
        vertices = *collisionVertices;
    }
    if (vertices.empty() || !indices) return m;
    const WeldedMesh welded = weld(vertices);
    const size_t pointCount = welded.points.size();
    std::vector<uint32_t> triangles;
    triangles.reserve(indices->size());
    {
        struct Key {
            uint32_t a, b, c;
            auto operator<=>(const Key&) const = default;
        };
        std::set<Key> seen;
        for (size_t i = 0; i + 2 < indices->size(); i += 3) {
            uint32_t t[3];
            bool good = true;
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = (*indices)[i + static_cast<size_t>(k)];
                good = good && v < welded.pointOf.size();
                t[k] = good ? welded.pointOf[v] : 0;
            }
            if (!good || t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) continue;
            uint32_t s[3] = {t[0], t[1], t[2]};
            std::sort(s, s + 3);
            if (seen.insert({s[0], s[1], s[2]}).second) triangles.insert(triangles.end(), t, t + 3);
        }
    }

    // ---- how far each point may go
    const bool skinned = useSkin && mesh && mesh->skinned();
    std::vector<float> reach(pointCount, skinned ? 0.0f : -1.0f);  // a character without paint: all of it follows its bones
    if (paint) reach = softBodyReach(*paint, welded.points);
    std::vector<uint8_t> held(pointCount, 0);
    if (cloth) {
        for (size_t v = 0; v < (columns + size_t{1}) * (rows + size_t{1}); ++v) {
            const uint32_t column = static_cast<uint32_t>(v % (columns + 1)), row = static_cast<uint32_t>(v / (columns + 1)), p = welded.pointOf[v];
            if (pinned(b.pins, column, row, columns, rows)) held[p] = 1;
            if (b.attached != kInvalidEntity && pinned(b.attachedPins, column, row, columns, rows)) held[p] = 2;
        }
    }
    bool anyReach = false;
    for (size_t p = 0; p < pointCount; ++p) {
        if (paint && held[p] == 1) reach[p] = 0.0f, held[p] = 0;  // (one way to be held by the entity is enough)
        if (held[p]) reach[p] = -1.0f;
        anyReach |= reach[p] >= 0.0f;
    }

    // ---- what has to be simulated: every triangle with a point that moves on its own. The rest of a character goes with its
    // bones and costs nothing here.
    std::vector<uint32_t> particleOf(pointCount, kNone);
    std::vector<uint32_t> border(pointCount, 0);  // held points that are also corners of triangles that are not simulated
    const auto moves = [&](uint32_t p) { return reach[p] != 0.0f; };
    auto shape = std::make_shared<SoftBodyShape>();
    const auto simulated = [&](size_t i) { return moves(triangles[i]) || moves(triangles[i + 1]) || moves(triangles[i + 2]); };
    for (size_t i = 0; i < triangles.size(); i += 3)
        for (size_t k = 0; k < 3; ++k) (simulated(i) ? particleOf[triangles[i + k]] : border[triangles[i + k]]) = 1;
    for (size_t p = 0; p < pointCount; ++p) {  // in the order of the mesh: a cloth's row by row
        if (particleOf[p] == kNone) continue;
        particleOf[p] = static_cast<uint32_t>(shape->particles.size());
        shape->particles.push_back(welded.points[p]);
        m.held.push_back(held[p]);
        if (anyReach) shape->reach.push_back(reach[p]);
    }
    for (size_t i = 0; i < triangles.size(); i += 3)
        if (simulated(i))
            for (size_t k = 0; k < 3; ++k) shape->triangles.push_back(particleOf[triangles[i + k]]);
    if (shape->particles.empty()) return m;
    if (anyReach) {
        shape->boneCount = skinned ? mesh->boneCount : 1;
        shape->skin.resize(shape->particles.size());
        for (SoftBodyShape::Skin& s : shape->skin) s.weights[0] = 1.0f;  // (the entity itself is the one bone)
        if (skinned)
            for (size_t v = 0; v < welded.pointOf.size(); ++v)
                if (const uint32_t particle = particleOf[welded.pointOf[v]]; particle != kNone)
                    for (int k = 0; k < 4; ++k) {
                        shape->skin[particle].joints[k] = mesh->skin[v].joints[k];
                        shape->skin[particle].weights[k] = static_cast<float>(mesh->skin[v].weights[k]) / 65535.0f;
                    }
    }
    // closed: every edge has two triangles, one in each direction
    {
        std::map<std::pair<uint32_t, uint32_t>, int> edges;
        for (size_t i = 0; i < shape->triangles.size(); i += 3)
            for (size_t k = 0; k < 3; ++k) ++edges[{shape->triangles[i + k], shape->triangles[i + (k + 1) % 3]}];
        m.closed = !edges.empty() && std::all_of(edges.begin(), edges.end(), [&](const auto& e) {
            const auto back = edges.find({e.first.second, e.first.first});
            return e.second == 1 && back != edges.end() && back->second == 1;
        });
    }
    m.followsEntity = anyReach || std::find(m.held.begin(), m.held.end(), 1) != m.held.end();
    m.attached = std::find(m.held.begin(), m.held.end(), 2) != m.held.end();
    if (std::all_of(m.held.begin(), m.held.end(), [](uint8_t h) { return h == 0; })) m.held.clear();
    shape->id = contentId(*shape);
    m.shape = std::move(shape);

    // ---- drawing: vertices of one point with about the same normal at rest share one (hard edges and the two sides of a
    // sheet keep theirs)
    if (mesh) {
        m.particleOf.resize(vertices.size());
        m.normalOf.assign(vertices.size(), kNone);
        std::vector<std::vector<std::pair<Vec3, uint32_t>>> groups(m.shape->particles.size());
        for (size_t v = 0; v < vertices.size(); ++v) {
            const uint32_t point = welded.pointOf[v], particle = particleOf[point];
            m.particleOf[v] = particle;
            if (particle == kNone || (border[point] && reach[point] == 0.0f)) continue;  // its normal is that of its bones
            const Vec3 n{mesh->vertices[v].normal[0], mesh->vertices[v].normal[1], mesh->vertices[v].normal[2]};
            for (const auto& [normal, id] : groups[particle])
                if (dot(normal, n) > 0.9f) m.normalOf[v] = id;
            if (m.normalOf[v] != kNone) continue;
            m.normalOf[v] = m.normals++;
            groups[particle].push_back({n, m.normalOf[v]});
        }
        m.source = std::move(mesh);
    }
    return m;
}

SoftBodyTuning softBodyTuning(const SoftBody& b, bool closed) {
    SoftBodyTuning t;
    t.mass = b.mass;
    t.stretch = b.stretch;
    t.shear = b.shear;
    t.bend = b.bend;
    t.maxStretch = b.maxStretch;
    t.pressure = closed ? b.pressure : 0.0f;
    t.damping = b.damping;
    t.friction = b.friction;
    t.restitution = b.restitution;
    t.gravityScale = b.gravityScale;
    t.thickness = static_cast<SoftBodyForm>(b.form) == SoftBodyForm::Rope ? std::max(b.thickness, b.radius) : b.thickness;
    t.iterations = b.iterations;
    t.layer = b.layer;
    t.closed = closed;
    return t;
}

// ------------------------------------------------------------------ placement

WorldPosition fromEntitySpace(const Transform& t, Vec3 p) { return t.position + rotate(t.rotation, {p.x * t.scale.x, p.y * t.scale.y, p.z * t.scale.z}); }
Vec3 toEntitySpace(const Transform& t, const WorldPosition& world) {
    const Vec3 p = rotate(conjugate(normalize(t.rotation)), world - t.position);
    const auto by = [](float v, float scale) { return std::abs(scale) > 1e-6f ? v / scale : 0.0f; };
    return {by(p.x, t.scale.x), by(p.y, t.scale.y), by(p.z, t.scale.z)};
}

namespace {
// The middle of the particles held by the entity (1) or by the attached one (2), at rest.
bool middleOf(const SoftBodyModel& m, uint8_t holder, Vec3& out) {
    size_t count = 0;
    Vec3 sum{};
    for (size_t i = 0; i < m.shape->particles.size(); ++i) {
        const bool counts = (i < m.held.size() && m.held[i] == holder) || (holder == 1 && i < m.shape->reach.size() && m.shape->reach[i] == 0.0f);
        if (!counts) continue;
        sum = sum + m.shape->particles[i];
        ++count;
    }
    if (count) out = sum * (1.0f / static_cast<float>(count));
    return count != 0;
}
WorldPosition attachedTarget(const SoftBody& b, const Transform& at, const Transform& attached, Vec3 rest, Vec3 middle) {
    const Vec3 along = rest - middle;  // the held edge keeps its size
    return attached.position + rotate(attached.rotation, b.attachedOffset + Vec3{along.x * at.scale.x, along.y * at.scale.y, along.z * at.scale.z});
}
}  // namespace

std::vector<WorldPosition> softBodyStart(const SoftBody& b, const SoftBodyModel& m, const Transform& at, const Transform* attached) {
    std::vector<WorldPosition> out;
    if (!m.shape) return out;
    out.reserve(m.shape->particles.size());
    for (const Vec3& p : m.shape->particles) out.push_back(fromEntitySpace(at, p));
    if (static_cast<SoftBodyForm>(b.form) == SoftBodyForm::Cloth) {
        // a perfectly flat sheet held at its side stands on edge like a board: nothing tells it which way to fold
        const Vec3 fold = rotate(at.rotation, {0, 0, 1}) * (0.02f * std::abs(b.width * at.scale.x) / static_cast<float>(std::max(b.columns, 1u)));
        for (size_t i = 0; i < out.size(); ++i)
            if (i >= m.held.size() || m.held[i] == 0) out[i] = out[i] + fold * std::sin(static_cast<float>(i) * 1.7f);
    }
    Vec3 far{}, near{};
    if (!attached || !middleOf(m, 2, far)) return out;
    const WorldPosition farRest = fromEntitySpace(at, far), target = attachedTarget(b, at, *attached, far, far);
    const bool both = middleOf(m, 1, near);
    const WorldPosition nearRest = fromEntitySpace(at, near);
    const Vec3 way = farRest - nearRest, shift = target - farRest;
    const float rest = std::sqrt(lengthSq(way));
    const float distance = std::sqrt(distanceSq(target, nearRest));
    // a rope longer than the way between its ends hangs through (a flat parabola of its length)
    const bool rope = static_cast<SoftBodyForm>(b.form) == SoftBodyForm::Rope;
    const float sag = both && rope && rest > distance ? std::min(std::sqrt(0.375f * distance * (rest - distance)) + (rest - distance) * 0.25f, rest * 0.5f) : 0.0f;
    for (WorldPosition& p : out) {
        const float share = both && rest > 1e-6f ? std::clamp(dot(p - nearRest, way) / (rest * rest), 0.0f, 1.0f) : 1.0f;
        p += shift * share - Vec3{0.0f, 4.0f * sag * share * (1.0f - share), 0.0f};
    }
    softBodyTargets(b, m, at, attached, out);
    return out;
}

void softBodyTargets(const SoftBody& b, const SoftBodyModel& m, const Transform& at, const Transform* attached, std::vector<WorldPosition>& out) {
    if (!m.shape || m.held.empty()) return;
    out.resize(m.shape->particles.size());
    Vec3 middle{};
    const bool two = attached && middleOf(m, 2, middle);
    for (size_t i = 0; i < m.held.size(); ++i) {
        if (m.held[i] == 1) out[i] = fromEntitySpace(at, m.shape->particles[i]);
        else if (m.held[i] == 2 && two) out[i] = attachedTarget(b, at, *attached, m.shape->particles[i], middle);
    }
}

// ------------------------------------------------------------------ drawing

namespace {

void store(float out[3], Vec3 v) { out[0] = v.x, out[1] = v.y, out[2] = v.z; }

void ropeVertices(const SoftBody& b, const SoftBodyModel& m, const std::vector<Vec3>& p, std::vector<MeshVertex>& out) {
    const size_t rings = p.size(), sides = std::max(b.sides, 3u), row = sides + 1;
    if (out.size() != rings * row + 2 * (row + 1) || rings < 2) return;
    (void)m;
    Vec3 tangent = normalize(p[1] - p[0]);
    if (lengthSq(tangent) < 0.5f) tangent = {0, -1, 0};
    // around the rope: turned from ring to ring as little as the rope bends, so that it does not twist
    Vec3 side = normalize(cross(std::abs(tangent.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1}, tangent));
    const float pi2 = 6.28318530718f;
    const float around = std::max(pi2 * b.radius, 1e-5f);
    float along = 0.0f;
    for (size_t r = 0; r < rings; ++r) {
        Vec3 next = r + 1 < rings ? p[r + 1] - p[r] : p[r] - p[r - 1];
        if (r > 0 && r + 1 < rings) next = p[r + 1] - p[r - 1];
        next = normalize(next);
        if (lengthSq(next) > 0.5f) tangent = next;
        const Vec3 kept = side - tangent * dot(side, tangent);
        if (lengthSq(kept) > 1e-8f) side = normalize(kept);
        const Vec3 up = cross(tangent, side);
        if (r > 0) along += std::sqrt(distanceSq(p[r], p[r - 1]));
        for (size_t s = 0; s <= sides; ++s) {
            const float a = pi2 * static_cast<float>(s) / static_cast<float>(sides);
            const Vec3 n = side * std::cos(a) + up * std::sin(a);
            MeshVertex& v = out[r * row + s];
            store(v.position, p[r] + n * b.radius);
            store(v.normal, n);
            v.uv[1] = along / around;  // (a texture repeats along the rope as often as it is round)
        }
        if (r == 0 || r + 1 == rings) {
            const size_t center = rings * row + (r == 0 ? 0 : row + 1);
            const Vec3 n = r == 0 ? tangent * -1.0f : tangent;
            store(out[center].position, p[r]);
            store(out[center].normal, n);
            for (size_t s = 0; s <= sides; ++s) {
                MeshVertex& v = out[center + 1 + s];
                std::copy(out[r * row + s].position, out[r * row + s].position + 3, v.position);
                store(v.normal, n);
            }
        }
    }
}

// A vertex moved by its bones (the palette: model space x inverse bind, rows of 3x4 matrices).
void skinVertex(const MeshVertex& rest, const SkinVertex& skin, const float* palette, uint32_t boneCount, MeshVertex& out) {
    Vec3 position{}, normal{}, tangent{}, restTangent{};
    bool mirrored = false;
    const bool hasTangent = unpackTangent(rest.tangent, restTangent, mirrored);
    float total = 0.0f;
    for (int k = 0; k < 4; ++k) {
        if (skin.weights[k] == 0 || skin.joints[k] >= boneCount) continue;
        const float w = static_cast<float>(skin.weights[k]) / 65535.0f;
        const float* m = palette + size_t{skin.joints[k]} * 12;
        const float *p = rest.position, *n = rest.normal;
        position = position + Vec3{m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3], m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
                                   m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11]} * w;
        normal = normal + Vec3{m[0] * n[0] + m[1] * n[1] + m[2] * n[2], m[4] * n[0] + m[5] * n[1] + m[6] * n[2], m[8] * n[0] + m[9] * n[1] + m[10] * n[2]} * w;
        if (hasTangent) {
            const Vec3 t = restTangent;
            tangent = tangent + Vec3{m[0] * t.x + m[1] * t.y + m[2] * t.z, m[4] * t.x + m[5] * t.y + m[6] * t.z, m[8] * t.x + m[9] * t.y + m[10] * t.z} * w;
        }
        total += w;
    }
    if (total <= 0.0f) return;
    if (hasTangent && lengthSq(tangent) > 1e-12f) out.tangent = packTangent(normalize(tangent), mirrored);
    store(out.position, position * (1.0f / total));
    store(out.normal, normalize(normal));
}

}  // namespace

void softBodyVertices(const SoftBody& b, const SoftBodyModel& m, const std::vector<Vec3>& particles, const float* palette, uint32_t boneCount,
                      std::vector<MeshVertex>& out, Vec3& boundsMin, Vec3& boundsMax) {
    if (!m.source) {
        out.clear();
        return;
    }
    const std::vector<MeshVertex>& rest = m.source->vertices;
    if (out.size() != rest.size()) out = rest;  // (colors, UVs)
    if (static_cast<SoftBodyForm>(b.form) == SoftBodyForm::Rope) {
        ropeVertices(b, m, particles, out);
    } else if (m.particleOf.size() == rest.size()) {
        const bool posed = palette && m.source->skinned();
        for (size_t v = 0; v < rest.size(); ++v) {
            const uint32_t p = m.particleOf[v];
            if (m.normalOf[v] == kNone) {  // not simulated, or on the border of what is: where its bones are
                if (posed) skinVertex(rest[v], m.source->skin[v], palette, boneCount, out[v]);
                else out[v] = rest[v];
            }
            if (p != kNone && p < particles.size()) store(out[v].position, particles[p]);
        }
        static thread_local std::vector<Vec3> normals;
        normals.assign(m.normals, Vec3{});
        const std::vector<uint32_t>& indices = m.source->indices;
        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            const uint32_t *t = &indices[i];
            const uint32_t n[3] = {m.normalOf[t[0]], m.normalOf[t[1]], m.normalOf[t[2]]};
            if (n[0] == kNone && n[1] == kNone && n[2] == kNone) continue;
            const float *a = out[t[0]].position, *c = out[t[1]].position, *d = out[t[2]].position;
            const Vec3 u{c[0] - a[0], c[1] - a[1], c[2] - a[2]}, w{d[0] - a[0], d[1] - a[1], d[2] - a[2]};
            const Vec3 face = cross(u, w);  // (longer for larger triangles: they count more)
            for (uint32_t id : n)
                if (id != kNone) normals[id] = normals[id] + face;
        }
        for (size_t v = 0; v < rest.size(); ++v)
            if (const uint32_t id = m.normalOf[v]; id != kNone && lengthSq(normals[id]) > 1e-20f) {
                store(out[v].normal, normalize(normals[id]));
                out[v].tangent = 0;  // the surface moved away from the stored one: the shader works it out
            }
    }
    boundsMin = {FLT_MAX, FLT_MAX, FLT_MAX};
    boundsMax = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (const MeshVertex& v : out) {
        boundsMin = {std::min(boundsMin.x, v.position[0]), std::min(boundsMin.y, v.position[1]), std::min(boundsMin.z, v.position[2])};
        boundsMax = {std::max(boundsMax.x, v.position[0]), std::max(boundsMax.y, v.position[1]), std::max(boundsMax.z, v.position[2])};
    }
}

}  // namespace me
