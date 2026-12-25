#include "LiveGround.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <unordered_map>

#include "me/rendering/BakeGeometry.h"

namespace me::render {
namespace {
Vec3 turned(const Mat4& m, Vec3 v) {
    return {m.m[0][0] * v.x + m.m[1][0] * v.y + m.m[2][0] * v.z, m.m[0][1] * v.x + m.m[1][1] * v.y + m.m[2][1] * v.z, m.m[0][2] * v.x + m.m[1][2] * v.y + m.m[2][2] * v.z};
}
}  // namespace

std::shared_ptr<LiveGround> LiveGround::of(const World& world) {
    static std::unordered_map<const World*, std::weak_ptr<LiveGround>> grounds;
    std::erase_if(grounds, [](const auto& g) { return g.second.expired(); });
    std::weak_ptr<LiveGround>& known = grounds[&world];
    std::shared_ptr<LiveGround> ground = known.lock();
    if (!ground) known = ground = std::make_shared<LiveGround>();
    return ground;
}

void LiveGround::collect(const World& world, std::pair<int64_t, int64_t> key, Tile& tile) {
    static std::atomic<uint64_t> ids{1};
    BakeRegion region;
    region.origin = WorldPosition::at((static_cast<double>(key.first) + 0.5) * kTile, 0.0, (static_cast<double>(key.second) + 0.5) * kTile);
    region.range = kTile * 0.5f;
    region.groundCell = 0.0f;  // as fine as it is drawn: rays start on what the camera sees
    region.colorSize = 64;
    std::vector<BakeGeometry> found;
    collectBakeGeometry(world, region, found);
    tile.pieces.clear();
    for (const BakeGeometry& g : found) {
        // (what has a model or a material: things along curves are among the drawn items already, plants are not in the scene)
        if (!g.mesh || g.mesh->indices.empty() || g.model || g.material) continue;
        auto piece = std::make_shared<LiveGroundPiece>();
        piece->id = ids++;
        piece->origin = region.origin;
        piece->vertices = g.mesh->vertices;
        piece->indices = g.mesh->indices;
        for (MeshVertex& v : piece->vertices) {
            const Vec3 p = turned(g.transform, {v.position[0], v.position[1], v.position[2]}) + Vec3{g.transform.m[3][0], g.transform.m[3][1], g.transform.m[3][2]};
            const Vec3 n = normalize(turned(g.transform, {v.normal[0], v.normal[1], v.normal[2]}));
            v.position[0] = p.x, v.position[1] = p.y, v.position[2] = p.z;
            v.normal[0] = n.x, v.normal[1] = n.y, v.normal[2] = n.z;
            if (g.colorWidth && g.colorHeight) {
                const auto texel = [](float t, uint32_t size) { return std::min(static_cast<uint32_t>(std::clamp(t, 0.0f, 1.0f) * static_cast<float>(size)), size - 1); };
                const size_t at = (size_t{texel(v.uv[1], g.colorHeight)} * g.colorWidth + texel(v.uv[0], g.colorWidth)) * 4;
                v.color = g.color[at] | (uint32_t{g.color[at + 1]} << 8) | (uint32_t{g.color[at + 2]} << 16) | 0xFF000000u;
            }
        }
        tile.pieces.push_back(std::move(piece));
    }
    tile.updated = tick_;
}

void LiveGround::update(const World& world) {
    if (!wanted_) return;
    wanted_ = false;
    ++tick_;
    const auto cell = [](double v) { return static_cast<int64_t>(std::floor(v / kTile)); };
    const auto distance2 = [&](std::pair<int64_t, int64_t> k) {
        const double x = (static_cast<double>(k.first) + 0.5) * kTile - camera_.exactX(), z = (static_cast<double>(k.second) + 0.5) * kTile - camera_.exactZ();
        return x * x + z * z;
    };
    const double reach = static_cast<double>(range_) + kTile;
    std::erase_if(tiles_, [&](const auto& t) { return distance2(t.first) > reach * reach * 1.5; });
    std::vector<std::pair<int64_t, int64_t>> missing;
    const int64_t steps = static_cast<int64_t>(std::ceil(range_ / kTile)), cx = cell(camera_.exactX()), cz = cell(camera_.exactZ());
    for (int64_t z = cz - steps; z <= cz + steps; ++z)
        for (int64_t x = cx - steps; x <= cx + steps; ++x)
            if (!tiles_.contains({x, z}) && distance2({x, z}) < reach * reach) missing.push_back({x, z});
    // many at first (the picture has nothing yet), then as few as a walk needs
    const size_t most = tiles_.empty() ? 16 : 2;
    std::sort(missing.begin(), missing.end(), [&](const auto& a, const auto& b) { return distance2(a) < distance2(b); });
    for (size_t i = 0; i < missing.size() && i < most; ++i) collect(world, missing[i], tiles_[missing[i]]);
    if (missing.empty() && tick_ % 8 == 0) {
        const auto oldest = std::min_element(tiles_.begin(), tiles_.end(), [](const auto& a, const auto& b) { return a.second.updated < b.second.updated; });
        if (oldest != tiles_.end()) collect(world, oldest->first, oldest->second);
    }
}

}  // namespace me::render
