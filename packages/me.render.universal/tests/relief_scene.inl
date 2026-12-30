// Stones and bricks for the tests and the benchmark of reliefs from height maps (docs/design/parallax-relief.md): their maps, and
// meshes that are flat or really have the bumps. Included by relief_test.inl and RenderBench.cpp, inside an anonymous namespace.

namespace relief {
constexpr uint64_t kStones = 0x7265'0001ull, kBricks = 0x7265'0002ull, kRampU = 0x7265'0003ull, kRampV = 0x7265'0004ull, kStonesColor = 0x7265'0005ull,
                   kBricksColor = 0x7265'0006ull, kStonesNormal = 0x7265'0007ull, kBricksNormal = 0x7265'0008ull;
constexpr float kTurn = 6.2831853f;
constexpr int kSize = 512;
constexpr float kDepth = 0.06f;

float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Round stones (gentle slopes), 5 x 5 on a tile.
float stones(float u, float v) {
    float nearest = 1e9f, second = 1e9f;
    const float x = u * 5.0f, y = v * 5.0f;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            const int cx = static_cast<int>(std::floor(x)) + i, cy = static_cast<int>(std::floor(y)) + j;
            const int wx = ((cx % 5) + 5) % 5, wy = ((cy % 5) + 5) % 5;
            const float ox = 0.5f + 0.3f * std::sin(static_cast<float>(wx * 13 + wy * 7)), oy = 0.5f + 0.3f * std::sin(static_cast<float>(wx * 5 + wy * 17 + 2));
            const float d = std::hypot(static_cast<float>(cx) + ox - x, static_cast<float>(cy) + oy - y);
            if (d < nearest) second = nearest, nearest = d;
            else second = std::min(second, d);
        }
    const float edge = second - nearest;  // 0 between two stones
    return smooth(0.02f, 0.55f, edge);
}

// Bricks with steep sides, 4 x 8 on a tile.
float bricks(float u, float v) {
    const float y = v * 8.0f, row = std::floor(y);
    const float x = u * 4.0f + (static_cast<int>(row) % 2 ? 0.5f : 0.0f);
    const float fx = x - std::floor(x), fy = y - row;
    const float side = std::min(std::min(fx, 1.0f - fx) * 0.25f, std::min(fy, 1.0f - fy) * 0.125f);  // tiles from the edge
    return smooth(0.006f, 0.014f, side);
}

float heightOf(uint64_t map, float u, float v) {
    u -= std::floor(u), v -= std::floor(v);
    return map == kStones ? stones(u, v) : bricks(u, v);
}
float ramp(float t) {  // up and down over a tile: no jump
    t -= std::floor(t);
    return t < 0.5f ? t * 2.0f : 2.0f - t * 2.0f;
}

bool texture(uint64_t id, TextureData& out, int kSize = relief::kSize) {
    if (id < kStones || id > kBricksNormal) return false;
    std::vector<float> level(kSize * kSize * 3);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kSize, v = (static_cast<float>(y) + 0.5f) / kSize;
            std::array<float, 3> c{};
            const uint64_t map = id == kStonesColor || id == kStonesNormal ? kStones : kBricks;
            switch (id) {
                case kStones:
                case kBricks: c.fill(heightOf(id, u, v)); break;
                case kRampU: c.fill(ramp(u)); break;
                case kRampV: c.fill(ramp(v)); break;
                case kStonesColor:
                case kBricksColor: {
                    const float h = heightOf(map, u, v), grain = 0.9f + 0.1f * std::sin(u * 190.0f) * std::sin(v * 170.0f);
                    const std::array<float, 3> low{0.32f, 0.3f, 0.28f}, high = map == kStones ? std::array<float, 3>{0.6f, 0.58f, 0.54f} : std::array<float, 3>{0.62f, 0.3f, 0.2f};
                    for (size_t k = 0; k < 3; ++k) c[k] = (low[k] + (high[k] - low[k]) * smooth(0.2f, 0.6f, h)) * grain;
                    break;
                }
                default: {
                    const float e = 1.0f / kSize;  // (a tile is 1 m; green up, against V)
                    const float dx = (heightOf(map, u + e, v) - heightOf(map, u - e, v)) * kDepth / (2.0f * e), dy = (heightOf(map, u, v + e) - heightOf(map, u, v - e)) * kDepth / (2.0f * e);
                    const Vec3 n = normalize(Vec3{-dx, dy, 1.0f});
                    c = {n.x * 0.5f + 0.5f, n.y * 0.5f + 0.5f, n.z * 0.5f + 0.5f};
                }
            }
            for (int k = 0; k < 3; ++k) level[static_cast<size_t>((y * kSize + x) * 3 + k)] = c[static_cast<size_t>(k)];
        }
    out.width = out.height = kSize;
    out.srgb = id == kStonesColor || id == kBricksColor;
    out.mips.clear();
    for (int size = kSize;; size /= 2) {
        std::vector<uint8_t>& bytes = out.mips.emplace_back();
        for (int i = 0; i < size * size; ++i) {
            for (int k = 0; k < 3; ++k) bytes.push_back(static_cast<uint8_t>(std::lround(std::clamp(level[static_cast<size_t>(i * 3 + k)], 0.0f, 1.0f) * 255.0f)));
            bytes.push_back(255);
        }
        if (size == 1) break;
        std::vector<float> next(static_cast<size_t>(size / 2 * (size / 2) * 3));
        for (int y = 0; y < size / 2; ++y)
            for (int x = 0; x < size / 2; ++x)
                for (int k = 0; k < 3; ++k) {
                    const auto at = [&](int a, int b) { return level[static_cast<size_t>((b * size + a) * 3 + k)]; };
                    next[static_cast<size_t>((y * (size / 2) + x) * 3 + k)] = (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) * 0.25f;
                }
        level = std::move(next);
    }
    return true;
}

// A wall of 2 x 2 m (z = 0, seen from +z) or a pillar of radius 0.5 m (y up), 1 m a tile. `real`: with the bumps of this map.
MeshData surface(bool pillar, uint64_t real, int across, int up) {
    MeshData m;
    constexpr float kRadius = 0.5f;
    const float tilesU = pillar ? 3.0f : 2.0f;  // (the pillar is 3.14 m around: 3 tiles)
    for (int y = 0; y <= up; ++y)
        for (int x = 0; x <= across; ++x) {
            const float a = static_cast<float>(x) / static_cast<float>(across), b = static_cast<float>(y) / static_cast<float>(up);
            const float u = a * tilesU, v = (1.0f - b) * 2.0f, angle = a * kTurn;
            const Vec3 n = pillar ? Vec3{std::sin(angle), 0, std::cos(angle)} : Vec3{0, 0, 1};
            Vec3 p = pillar ? n * kRadius : Vec3{a * 2.0f - 1.0f, 0, 0};
            p.y = b * 2.0f - 1.0f;
            if (real) p = p - n * ((1.0f - heightOf(real, u, v)) * kDepth);
            MeshVertex vertex{};
            vertex.position[0] = p.x, vertex.position[1] = p.y, vertex.position[2] = p.z;
            vertex.normal[0] = n.x, vertex.normal[1] = n.y, vertex.normal[2] = n.z;
            vertex.color = 0xffffffffu;
            vertex.uv[0] = u, vertex.uv[1] = v;
            m.vertices.push_back(vertex);
        }
    for (int y = 0; y < up; ++y)
        for (int x = 0; x < across; ++x) {
            const uint32_t i = static_cast<uint32_t>(y * (across + 1) + x), j = i + static_cast<uint32_t>(across) + 1;
            for (const uint32_t k : {i, i + 1, j, i + 1, j + 1, j}) m.indices.push_back(k);
        }
    buildMeshTangents(m);
    computeBounds(m);
    return m;
}

// A wall laid down: up becomes away.
void layDown(MeshData& ground) {
    for (MeshVertex& v : ground.vertices)
        for (float* p : {v.position, v.normal}) {
            const float y = p[1], z = p[2];
            p[1] = z, p[2] = -y;
        }
    buildMeshTangents(ground);
    computeBounds(ground);
}
}  // namespace relief
