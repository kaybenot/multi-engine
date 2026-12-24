#include "me/audio/AcousticGround.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>

#include "me/audio/AcousticTiles.h"

namespace me::audio {

namespace {

// A probe is used up to `spacing` meters from it. The ground is covered a little closer than that, but not closer than the
// middle of four probes of the grid (0.71): open ground needs no more than the grid.
constexpr float kCovered = 0.8f;
constexpr float kLinked = 2.0f;  // spacings: probes farther apart are not counted as leading to each other

class Placer {
public:
    Placer(const AcousticProbeVolume& volume, const std::function<bool()>& cancelled)
        : volume_(volume), spacing_(std::max(0.25f, volume.spacing)), cancelled_(cancelled) {
        // the grid's axes: the volume's, seen from above
        const Vec3 x{volume.axes[0].x, 0.0f, volume.axes[0].z};
        const float length = std::sqrt(lengthSq(x));
        u_ = length > 1e-4f ? x * (1.0f / length) : Vec3{1, 0, 0};
        w_ = {-u_.z, 0.0f, u_.x};
    }

    void add(const WalkableGround& ground) {
        ground_ = &ground;
        above_ = std::min(std::max(0.1f, volume_.height), std::max(0.1f, ground.height() - 0.1f));
        Vec3 reach;
        for (const Vec3& a : volume_.axes) reach = reach + Vec3{std::fabs(a.x), std::fabs(a.y), std::fabs(a.z)};
        std::vector<WalkableGround::Polygon> polygons;
        ground.polygons(volume_.center - reach - Vec3{0, above_, 0}, volume_.center + reach, polygons);
        for (const WalkableGround::Polygon& p : polygons) {
            if (stopped()) return;
            grid(p);
        }
        for (const WalkableGround::Polygon& p : polygons) {
            if (stopped()) return;
            waysOf(p);
        }
    }

    bool stopped() const { return cancelled_ && cancelled_(); }

    std::vector<AcousticProbePoint> take() {
        std::vector<AcousticProbePoint> out;
        out.reserve(probes_.size());
        for (const Probe& p : probes_) out.push_back({p.ground + Vec3{0, p.above, 0}, spacing_});
        return out;
    }

private:
    struct Place {  // on the ground
        uint64_t polygon = 0;
        Vec3 at;
    };
    struct Probe {
        Vec3 ground;
        float above = 0.0f;
        int parent = 0;  // union-find: probes that lead to each other
    };

    static Vec3 centerOf(const WalkableGround::Polygon& p) {
        Vec3 c;
        for (const Vec3& v : p.corners) c = c + v;
        return c * (1.0f / static_cast<float>(p.corners.size()));
    }

    // On the ground of the polygon and inside the volume (with the probe above it).
    bool place(uint64_t polygon, Vec3 at, Place& out) const {
        ground_->heightAt(polygon, at, at.y);  // (a hair outside of the polygon: the height it came with)
        out = {polygon, at};
        return insideVolume(volume_, at + Vec3{0, above_, 0});
    }

    // Probes at the points of a grid over the whole volume.
    void grid(const WalkableGround::Polygon& p) {
        if (p.corners.size() < 3) return;
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        for (const Vec3& v : p.corners) {
            const Vec3 d = v - volume_.center;
            const float at[2] = {(d.x * u_.x + d.z * u_.z) / spacing_, (d.x * w_.x + d.z * w_.z) / spacing_};
            for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], at[a]), hi[a] = std::max(hi[a], at[a]);
        }
        // (no farther than the volume: a polygon may be much larger)
        const float reach = (std::sqrt(lengthSq(volume_.axes[0])) + std::sqrt(lengthSq(volume_.axes[1])) + std::sqrt(lengthSq(volume_.axes[2]))) / spacing_;
        for (int a = 0; a < 2; ++a) lo[a] = std::ceil(std::max(lo[a], -reach)), hi[a] = std::floor(std::min(hi[a], reach));
        for (float z = lo[1]; z <= hi[1]; z += 1.0f)
            for (float x = lo[0]; x <= hi[0]; x += 1.0f) {
                const Vec3 at = volume_.center + u_ * (x * spacing_) + w_ * (z * spacing_);
                Place spot;
                if (!contains(p, at) || !place(p.id, {at.x, p.corners[0].y, at.z}, spot)) continue;
                // (not twice on the edge of two polygons, nor beside one of a taller character's ground)
                if (reached(spot, 0.5f * spacing_).empty()) addProbe(spot);
            }
    }

    static bool contains(const WalkableGround::Polygon& p, Vec3 at) {
        bool left = false, right = false;
        for (size_t i = 0; i < p.corners.size(); ++i) {
            const Vec3 a = p.corners[i], b = p.corners[(i + 1) % p.corners.size()];
            const float side = (b.x - a.x) * (at.z - a.z) - (b.z - a.z) * (at.x - a.x);
            left = left || side > 1e-4f;
            right = right || side < -1e-4f;
        }
        return !(left && right);
    }

    // From the polygon's middle to its corners and to the polygons around it: probes where none is reached, and where those
    // that are reached do not lead to each other yet. A polygon is convex, so all of these ways are on it; the ends of the
    // ways to its neighbours are theirs as well, so what is connected on the ground is connected by probes.
    void waysOf(const WalkableGround::Polygon& p) {
        if (p.corners.size() < 3) return;
        const Vec3 center = centerOf(p);
        for (const Vec3& corner : p.corners) way(p.id, center, corner + (center - corner) * 0.02f);  // (a corner itself is in the wall)
        for (const WalkableGround::Portal& portal : p.portals) way(p.id, center, portal.middle);
    }

    void way(uint64_t polygon, Vec3 from, Vec3 to) {
        const Vec3 d = to - from;
        const int steps = std::max(1, static_cast<int>(std::ceil(std::sqrt(d.x * d.x + d.z * d.z) / (0.5f * spacing_))));
        Place last;
        int lastProbe = -1;  // one the last place reaches
        for (int i = 0; i <= steps; ++i) {
            Place spot;
            if (!place(polygon, from + d * (static_cast<float>(i) / static_cast<float>(steps)), spot)) {
                lastProbe = -1;
                continue;
            }
            const std::vector<int> near = reached(spot, kCovered * spacing_);
            int probe = near.empty() ? addProbe(spot) : near.front();
            if (near.size() > 1) addProbe(spot);  // (it leads to all of them)
            if (lastProbe >= 0 && root(lastProbe) != root(probe)) {
                addProbe(last);
                if (root(lastProbe) != root(probe)) addProbe(spot);
            }
            last = spot;
            lastProbe = probe;
        }
    }

    // ---- the probes so far
    static uint64_t cellKey(int x, int z) { return static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32 | static_cast<uint32_t>(z); }
    int cellOf(float v) const { return static_cast<int>(std::floor(v / spacing_)); }

    int root(int i) {
        while (probes_[static_cast<size_t>(i)].parent != i) {
            int& parent = probes_[static_cast<size_t>(i)].parent;
            parent = probes_[static_cast<size_t>(parent)].parent;
            i = parent;
        }
        return i;
    }

    // Probes reached from there in a straight line, no farther than that: the nearest of each group that leads to each other.
    std::vector<int> reached(const Place& from, float distance) {
        nearby_.clear();
        const int r = static_cast<int>(std::ceil(distance / spacing_));
        for (int z = cellOf(from.at.z) - r; z <= cellOf(from.at.z) + r; ++z)
            for (int x = cellOf(from.at.x) - r; x <= cellOf(from.at.x) + r; ++x)
                if (const auto it = cells_.find(cellKey(x, z)); it != cells_.end())
                    for (const int i : it->second)
                        if (const float sq = lengthSq(probes_[static_cast<size_t>(i)].ground - from.at); sq <= distance * distance) nearby_.push_back({sq, i});
        std::sort(nearby_.begin(), nearby_.end());
        std::vector<int> out;
        for (const auto& [sq, i] : nearby_)
            if (std::none_of(out.begin(), out.end(), [&, i = i](int other) { return root(other) == root(i); }) &&
                ground_->straight(from.polygon, from.at, probes_[static_cast<size_t>(i)].ground))
                out.push_back(i);
        return out;
    }

    int addProbe(const Place& spot) {
        const std::vector<int> others = reached(spot, kLinked * spacing_);
        const int index = static_cast<int>(probes_.size());
        probes_.push_back({spot.at, above_, index});
        cells_[cellKey(cellOf(spot.at.x), cellOf(spot.at.z))].push_back(index);
        for (const int i : others) probes_[static_cast<size_t>(root(i))].parent = root(index);
        return index;
    }

    const AcousticProbeVolume& volume_;
    const float spacing_;
    const std::function<bool()>& cancelled_;
    const WalkableGround* ground_ = nullptr;
    float above_ = 1.5f;
    Vec3 u_, w_;
    std::vector<Probe> probes_;
    std::unordered_map<uint64_t, std::vector<int>> cells_;  // of `spacing` meters, seen from above
    std::vector<std::pair<float, int>> nearby_;
};

}  // namespace

std::vector<AcousticProbePoint> acousticProbesOnGround(const std::vector<std::shared_ptr<const WalkableGround>>& grounds, const AcousticProbeVolume& volume,
                                                       const std::function<bool()>& cancelled) {
    Placer placer(volume, cancelled);
    for (const std::shared_ptr<const WalkableGround>& ground : grounds)
        if (ground) placer.add(*ground);
    if (placer.stopped()) return {};
    return placer.take();
}

}  // namespace me::audio
