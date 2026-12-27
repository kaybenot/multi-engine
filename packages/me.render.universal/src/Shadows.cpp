#include "Shadows.h"

#include <algorithm>
#include <cmath>

namespace me::render {
namespace {

Vec3 transformPoint(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0],
            m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1],
            m.m[0][2] * p.x + m.m[1][2] * p.y + m.m[2][2] * p.z + m.m[3][2]};
}

Vec3 unproject(const Mat4& invProj, float x, float y, float z) {
    float v[4];
    for (int r = 0; r < 4; ++r) v[r] = invProj.m[0][r] * x + invProj.m[1][r] * y + invProj.m[2][r] * z + invProj.m[3][r];
    const float w = std::abs(v[3]) > 1e-12f ? v[3] : 1e-12f;
    return {v[0] / w, v[1] / w, v[2] / w};
}

float length(Vec3 v) { return std::sqrt(dot(v, v)); }

uint32_t ceilPowerOfTwo(float v) {
    uint32_t p = 1;
    while (static_cast<float>(p) < v && p < (1u << 30)) p *= 2;
    return p;
}

}  // namespace

// ================================================================================== math

Frustum Frustum::fromViewProj(const Mat4& m, bool reversed) {
    auto row = [&](int r, float out[4]) {
        for (int c = 0; c < 4; ++c) out[c] = m.m[c][r];
    };
    float r0[4], r1[4], r2[4], r3[4];
    row(0, r0);
    row(1, r1);
    row(2, r2);
    row(3, r3);
    Frustum f;
    for (int i = 0; i < 4; ++i) {
        f.planes[Left][i] = r3[i] + r0[i];
        f.planes[Right][i] = r3[i] - r0[i];
        f.planes[Bottom][i] = r3[i] + r1[i];
        f.planes[Top][i] = r3[i] - r1[i];
        f.planes[reversed ? Far : Near][i] = r2[i];  // Vulkan: 0 <= z
        f.planes[reversed ? Near : Far][i] = r3[i] - r2[i];
    }
    for (auto& p : f.planes) {
        const float len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (len > 1e-12f)
            for (float& v : p) v /= len;
    }
    return f;
}

bool Frustum::intersects(const Sphere& s, bool skipNear) const {
    for (int i = 0; i < 6; ++i) {
        if (skipNear && i == Near) continue;
        const float* p = planes[i];
        if (p[0] * s.center.x + p[1] * s.center.y + p[2] * s.center.z + p[3] < -s.radius) return false;
    }
    return true;
}

bool Frustum::intersectsBox(Vec3 boxMin, Vec3 boxMax, bool skipNear) const {
    for (int i = 0; i < 6; ++i) {
        if (skipNear && i == Near) continue;
        const float* p = planes[i];  // the corner farthest along the plane's normal
        const float x = p[0] >= 0.0f ? boxMax.x : boxMin.x, y = p[1] >= 0.0f ? boxMax.y : boxMin.y, z = p[2] >= 0.0f ? boxMax.z : boxMin.z;
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f) return false;
    }
    return true;
}

Mat4 lookAlong(Vec3 eye, Vec3 direction) {
    const Vec3 d = normalize(direction);
    const Vec3 up = std::abs(d.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
    return lookAt(eye, eye + d, up);
}

Sphere instanceBounds(const SceneInstance& in, Vec3 boundsMin, Vec3 boundsMax, Vec3* halfExtent) {
    const Vec3 scale{in.scale[0], in.scale[1], in.scale[2]};
    const Vec3 c = (boundsMin + boundsMax) * 0.5f;
    const Vec3 h = (boundsMax - boundsMin) * 0.5f;
    const Vec3 sc{c.x * scale.x, c.y * scale.y, c.z * scale.z};
    float r[3][3];
    rotationMatrix(in.yaw, in.pitch, in.roll, r);
    Sphere s;
    s.center = {in.position[0] + r[0][0] * sc.x + r[0][1] * sc.y + r[0][2] * sc.z,
                in.position[1] + r[1][0] * sc.x + r[1][1] * sc.y + r[1][2] * sc.z,
                in.position[2] + r[2][0] * sc.x + r[2][1] * sc.y + r[2][2] * sc.z};
    const Vec3 hs{h.x * std::abs(scale.x), h.y * std::abs(scale.y), h.z * std::abs(scale.z)};
    s.radius = length(hs);
    const float sway = in.wind > 0.0f ? 0.1f * std::min(in.wind, 2.0f) * hs.y : 0.0f;  // (what a strong wind does to it)
    s.radius += sway;
    if (halfExtent)
        *halfExtent = {std::abs(r[0][0]) * hs.x + std::abs(r[0][1]) * hs.y + std::abs(r[0][2]) * hs.z,
                       std::abs(r[1][0]) * hs.x + std::abs(r[1][1]) * hs.y + std::abs(r[1][2]) * hs.z,
                       std::abs(r[2][0]) * hs.x + std::abs(r[2][1]) * hs.y + std::abs(r[2][2]) * hs.z};
    if (halfExtent) *halfExtent = *halfExtent + Vec3{sway, 0.0f, sway};
    return s;
}

// ================================================================================== cascades

void ShadowPlanner::planCascades(const SceneView& view, const ShadowSettings& s, Vec3 towardsLight, CascadeFitState* fit, const DepthFit& measured,
                                 float deltaTime, float around) {
    cascades_.clear();
    if (!s.enabled || dot(towardsLight, towardsLight) < 1e-12f) return;
    const uint32_t count = std::clamp<uint32_t>(s.cascadeCount, 1, kMaxCascades);
    float n = std::max(view.nearPlane, 0.01f);
    float f = std::min(view.farPlane, s.distance);
    if (f <= n * 1.001f) return;

    // Fitted to the visible depth: the measured range with a margin (it is a couple of frames old),
    // widened at once (nothing may fall out of the shadows) and narrowed smoothly (the cascade
    // borders do not jump with every small camera move).
    const bool fitted = s.fitToDepth && fit && !view.orthographic;
    if (fitted) {
        if (measured.valid && measured.farZ > measured.nearZ) {
            const float wantNear = std::clamp(measured.nearZ * 0.85f, n, f);
            const float wantFar = std::clamp(measured.farZ * 1.15f + 2.0f, wantNear * 1.5f + 0.5f, f);
            // (a paused game or a test may pass 0: then as at 60 frames per second, so the fit never freezes)
            const float dt = deltaTime > 0.0f ? deltaTime : 1.0f / 60.0f;
            const float ease = 1.0f - std::exp(-dt / 0.25f);
            // the pixel distribution, smoothed the same way (shares of the pixels per bin)
            uint64_t total = 0;
            for (uint32_t b : measured.bins) total += b;
            const bool sameBins = fit->binNear == measured.binNear && fit->binFar == measured.binFar;
            if (fit->farZ <= 0.0f || !sameBins) {
                for (uint32_t k = 0; k < DepthFit::kBins; ++k)
                    fit->bins[k] = total ? static_cast<float>(measured.bins[k]) / static_cast<float>(total) : 0.0f;
                fit->binNear = measured.binNear;
                fit->binFar = measured.binFar;
            } else if (total) {
                const float binEase = 1.0f - std::exp(-dt / 0.15f);
                for (uint32_t k = 0; k < DepthFit::kBins; ++k)
                    fit->bins[k] += (static_cast<float>(measured.bins[k]) / static_cast<float>(total) - fit->bins[k]) * binEase;
            }
            if (fit->farZ <= 0.0f) {
                fit->nearZ = wantNear;
                fit->farZ = wantFar;
            } else {
                fit->farZ = wantFar > fit->farZ ? wantFar : fit->farZ + (wantFar - fit->farZ) * ease;
                fit->nearZ = wantNear < fit->nearZ ? wantNear : fit->nearZ + (wantNear - fit->nearZ) * ease;
            }
        }
        if (fit->farZ > 0.0f) {
            n = std::clamp(fit->nearZ, n, f);
            f = std::clamp(fit->farZ, n * 1.001f, f);
        }
    }

    // split depths: a blend of even and logarithmic splits
    float splits[kMaxCascades + 1];
    splits[0] = n;
    for (uint32_t i = 1; i <= count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(count);
        const float even = n + (f - n) * t;
        const float logarithmic = n * std::pow(f / n, t);
        splits[i] = even + (logarithmic - even) * s.cascadeSplit;
    }
    splits[count] = f;
    // Fitted: the splits go where the pixels are. A cascade covering [a, b] has a texel of about
    // R(a, b) / resolution (R: the radius of its slice's bounding sphere), and a pixel at depth z covers
    // about z x (2 tan(fov / 2) / height) of the world, so its shadow is blurred by about R / z. The splits
    // minimize the sum of R / z over the measured pixels (dynamic programming over the histogram's bin
    // edges): indoors with a window, three cascades end up in the room and the last one takes the
    // view outside, instead of the first one alone spanning the whole room.
    if (fitted && fit->farZ > 0.0f && count > 1 && fit->binFar > fit->binNear && fit->binNear > 0.0f) {
        constexpr int B = static_cast<int>(DepthFit::kBins);
        const float logNear = std::log(fit->binNear), logRange = std::log(fit->binFar / fit->binNear);
        auto edge = [&](int e) { return std::exp(logNear + logRange * static_cast<float>(e) / static_cast<float>(B)); };
        const int lo = std::clamp(static_cast<int>((std::log(n) - logNear) / logRange * static_cast<float>(B)), 0, B - 1);
        const int hi = std::clamp(static_cast<int>(std::ceil((std::log(f) - logNear) / logRange * static_cast<float>(B))), lo + 1, B);
        if (hi - lo >= static_cast<int>(count)) {
            const float tanY = view.fovY > 0.0f ? std::tan(view.fovY * 0.5f) : 0.5f;
            const float aspect = std::abs(view.projection.m[1][1]) > 1e-6f ? std::abs(view.projection.m[1][1] / view.projection.m[0][0]) : 1.0f;
            const float k = tanY * tanY * (1.0f + aspect * aspect);
            auto radius = [&](float a, float b) { return std::sqrt(b * b * k + 0.25f * (b - a) * (b - a)); };
            // prefix sums of pixel share / depth (bin centers)
            float prefix[B + 1];
            prefix[0] = 0.0f;
            // the bin edges (depths) once: the search below reads them often
            float edges[B + 1];
            for (int e = 0; e <= B; ++e) edges[e] = edge(e);
            for (int e = 0; e < B; ++e) prefix[e + 1] = prefix[e] + fit->bins[e] / std::sqrt(edges[e] * edges[e + 1]);
            auto depthAt = [&](int e) { return e <= lo ? n : e >= hi ? f : edges[e]; };
            auto cost = [&](int s0, int s1) { return radius(depthAt(s0), depthAt(s1)) * (prefix[s1] - prefix[s0]); };
            float best[kMaxCascades + 1][B + 1];
            int from[kMaxCascades + 1][B + 1];
            for (auto& row : best)
                for (float& v : row) v = 1e30f;
            best[0][lo] = 0.0f;
            for (uint32_t c = 1; c <= count; ++c)
                for (int e = lo + static_cast<int>(c); e <= hi; ++e)
                    for (int s0 = lo + static_cast<int>(c) - 1; s0 < e; ++s0) {
                        if (best[c - 1][s0] >= 1e29f) continue;
                        // (a split never lands in a pixel-free gap later than needed: that would only grow the cascade before it)
                        const float v = best[c - 1][s0] + cost(s0, e);
                        if (v <= best[c][e]) {
                            best[c][e] = v;
                            from[c][e] = s0;
                        }
                    }
            if (best[count][hi] < 1e29f) {
                int e = hi;
                for (uint32_t c = count; c > 0; --c) {
                    splits[c] = depthAt(e);
                    e = from[c][e];
                }
                splits[0] = n;
                splits[count] = f;
            }
        }
    }

    // the camera's four corner rays (view space), cut at each split depth
    const Mat4 invProj = inverse(view.depthProjection());  // (reversed: a far plane kilometers away is still exact)
    const Mat4 invView = inverse(view.view);
    Vec3 nearCorner[4], farCorner[4];
    for (int c = 0; c < 4; ++c) {
        const float x = (c & 1) ? 1.0f : -1.0f, y = (c & 2) ? 1.0f : -1.0f;
        nearCorner[c] = unproject(invProj, x, y, 1.0f);
        farCorner[c] = unproject(invProj, x, y, 0.0f);
    }
    auto at = [&](int c, float depth) {
        const Vec3 a = nearCorner[c], b = farCorner[c];
        const float da = -a.z, db = -b.z;
        const float t = std::abs(db - da) > 1e-9f ? (depth - da) / (db - da) : 0.0f;
        return transformPoint(invView, a + (b - a) * t);
    };

    const Vec3 dir = normalize(towardsLight) * -1.0f;  // where the light travels
    const Mat4 rotation = lookAlong({0, 0, 0}, dir);    // world -> light space (no translation)
    const Mat4 unrotation = inverse(rotation);
    const float resolution = static_cast<float>(std::max<uint32_t>(s.cascadeResolution, 16));
    for (uint32_t i = 0; i < count; ++i) {
        Vec3 corners[8];
        Vec3 center{0, 0, 0};
        for (int c = 0; c < 4; ++c) {
            corners[c] = at(c, splits[i]);
            corners[c + 4] = at(c, splits[i + 1]);
        }
        for (const Vec3& p : corners) center = center + p * 0.125f;
        float radius = 0.0f;
        for (const Vec3& p : corners) radius = std::max(radius, length(p - center));
        if (around > 0.0f && i + 1 == count) {  // the smallest sphere around both
            const Vec3 apart = view.cameraPosition - center;
            const float distance = length(apart);
            if (around >= distance + radius) {
                center = view.cameraPosition;
                radius = around;
            } else if (radius < distance + around) {
                const float both = 0.5f * (radius + distance + around);
                center = center + apart * ((both - radius) / std::max(distance, 1e-4f));
                radius = both;
            }
        }
        if (fitted && fit->farZ > 0.0f) {
            // The fitted slices change with the visible depth: the radius goes in steps of 2^(1/4)
            // (+19%) and only steps down once it fits well inside the step below (hysteresis), so the
            // texel size - and with it every shadow edge - stays put between steps.
            const int need = static_cast<int>(std::ceil(4.0f * std::log2(std::max(radius, 1e-3f))));
            int& step = fit->radiusStep[i];
            if (step == INT32_MIN || need > step || radius < 0.8f * std::exp2(static_cast<float>(step - 1) * 0.25f)) step = need;
            radius = std::exp2(static_cast<float>(step) * 0.25f);
        } else {
            radius = std::ceil(radius * 16.0f) / 16.0f;  // the same every frame: the cascade's size never changes
        }
        // 2 texels of margin on each side: snapping moves the map by up to one texel
        const float half = radius * resolution / std::max(resolution - 4.0f, 1.0f);
        const float texel = 2.0f * half / resolution;
        // snap the center to whole texels (in light space), so edges stay put while the camera moves
        Vec3 ls = transformPoint(rotation, center);
        ls.x = std::floor(ls.x / texel) * texel;
        ls.y = std::floor(ls.y / texel) * texel;
        center = transformPoint(unrotation, ls);

        ShadowCascade cascade;
        cascade.direction = dir;
        cascade.eye = center - dir * half;
        cascade.view = lookAlong(cascade.eye, dir);
        cascade.projection = orthographic(-half, half, -half, half, 0.0f, 2.0f * half);
        cascade.viewProj = cascade.projection * cascade.view;
        cascade.splitFar = splits[i + 1];
        cascade.texelWorld = texel;
        cascade.depthRange = 2.0f * half;
        cascade.frustum = Frustum::fromViewProj(cascade.viewProj);
        cascades_.push_back(cascade);
    }
}

void ShadowPlanner::scheduleCascades(CascadeUpdate policy, uint32_t target, Vec3 renderOrigin, bool cut) {
    const uint32_t count = static_cast<uint32_t>(cascades_.size());
    // a camera without sun shadows (Camera::effects) draws nothing into the maps: they are still what the other one drew
    if (count == 0 && drawnValid_ && drawnTarget_ != target) return;
    bool everything = policy == CascadeUpdate::EveryFrame || cut || !drawnValid_ || drawnCount_ != count || drawnTarget_ != target ||
                      renderOrigin.x != drawnOrigin_.x || renderOrigin.y != drawnOrigin_.y || renderOrigin.z != drawnOrigin_.z;
    // the sun jumped (a script set the time of day): kept cascades would show the old sun's shadows.
    // A day cycle moves it far less than 2 degrees between two draws of a cascade.
    for (uint32_t i = 1; i < count && !everything; ++i)
        if (dot(drawn_[i].direction, cascades_[i].direction) < 0.99939f) everything = true;  // cos(2 degrees)
    if (!everything && count > 1) {
        // the nearest cascade every frame, one of the farther ones in turn; with a single farther one,
        // every other frame (a cycle of at least 2: slot `count` draws none of them)
        const uint32_t cycle = std::max(count - 1, 2u);
        nextFar_ = nextFar_ % cycle + 1;
        for (uint32_t i = 1; i < count; ++i) {
            if (i == nextFar_) continue;
            ShadowCascade& c = cascades_[i];
            const float splitFar = c.splitFar;
            c = drawn_[i];
            c.splitFar = splitFar;
            c.render = false;
        }
    }
    for (uint32_t i = 0; i < count; ++i)
        if (cascades_[i].render) drawn_[i] = cascades_[i];
    drawnValid_ = count > 0;
    drawnCount_ = count;
    drawnTarget_ = target;
    drawnOrigin_ = renderOrigin;
}

// ================================================================================== local lights

bool ShadowPlanner::allocate(uint32_t size, Block& out) {
    // the smallest free block that fits (top-left first among equals), split down to `size`
    size_t best = free_.size();
    for (size_t i = 0; i < free_.size(); ++i) {
        const Block& b = free_[i];
        if (b.size < size) continue;
        if (best == free_.size()) {
            best = i;
            continue;
        }
        const Block& c = free_[best];
        if (b.size < c.size || (b.size == c.size && (b.y < c.y || (b.y == c.y && b.x < c.x)))) best = i;
    }
    if (best == free_.size()) return false;
    Block b = free_[best];
    free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(best));
    while (b.size > size) {
        const uint32_t h = b.size / 2;
        free_.push_back({b.x + h, b.y, h});
        free_.push_back({b.x, b.y + h, h});
        free_.push_back({b.x + h, b.y + h, h});
        b.size = h;
    }
    out = b;
    return true;
}

void ShadowPlanner::planLocal(const SceneView& view, const ShadowSettings& s, std::span<const Candidate> candidates) {
    views_.clear();
    lights_.clear();
    const bool eye = std::any_of(candidates.begin(), candidates.end(), [](const Candidate& c) { return c.eye; });
    if (!s.enabled || (s.maxLocalShadows == 0 && !eye) || candidates.empty()) return;
    const uint32_t atlas = std::max<uint32_t>(s.atlasSize, 64);

    struct Request {
        Candidate c;
        float coverage;   // how much of the screen the light's range covers (0..1)
        uint32_t faces;
        uint32_t size;
        uint64_t id;
    };
    std::vector<Request> requests;
    requests.reserve(candidates.size());
    const float tanHalf = std::tan(std::max(view.fovY, 0.01f) * 0.5f);
    for (const Candidate& c : candidates) {
        const SceneLight& l = *c.light;
        if (l.type == LightType::Directional || l.range <= 0.0f) continue;
        Request r;
        r.c = c;
        r.faces = l.type == LightType::Spot ? 1 : 6;
        const float d = length(l.position - view.cameraPosition);
        if (view.orthographic || d <= l.range) r.coverage = 1.0f;
        else r.coverage = std::min(1.0f, l.range / (std::sqrt(d * d - l.range * l.range) * tanHalf));
        if (c.eye) r.coverage = 2.0f;  // (first, and beside the lights' limit)
        r.id = l.id ? l.id : (uint64_t{1} << 40) + c.gpuLight;
        r.size = 0;
        requests.push_back(r);
    }
    // the most visible lights get shadows
    std::sort(requests.begin(), requests.end(), [](const Request& a, const Request& b) {
        if (a.coverage != b.coverage) return a.coverage > b.coverage;
        return a.id < b.id;
    });
    if (const size_t most = size_t{s.maxLocalShadows} + (eye ? 1 : 0); requests.size() > most) requests.resize(most);

    const uint32_t minTile = std::min(std::max<uint32_t>(64, atlas / 64), atlas / 8);
    for (Request& r : requests) {
        const uint32_t maxTile = r.faces == 1 ? atlas / 4 : atlas / 8;
        r.size = std::clamp(ceilPowerOfTwo(static_cast<float>(maxTile) * r.coverage), std::min(minTile, maxTile), maxTile);
        if (r.c.eye) r.size = std::min(kEyeTile, maxTile);
    }
    // big tiles first (a buddy allocator packs best that way); stable order keeps the layout - and
    // with it the cached tiles - the same from frame to frame
    std::sort(requests.begin(), requests.end(), [](const Request& a, const Request& b) {
        if (a.size * a.size * a.faces != b.size * b.size * b.faces) return a.size * a.size * a.faces > b.size * b.size * b.faces;
        return a.id < b.id;
    });

    free_.assign(1, Block{0, 0, atlas});
    const float margin = static_cast<float>(s.pcfKernel / 2 + 1);  // texels kept inside the tile for filtering
    for (const Request& r : requests) {
        const SceneLight& l = *r.c.light;
        Block blocks[6];
        uint32_t size = r.size;
        bool placed = false;
        while (!placed && size >= std::min(minTile, r.size)) {
            uint32_t got = 0;
            while (got < r.faces && allocate(size, blocks[got])) ++got;
            if (got == r.faces) {
                placed = true;
                break;
            }
            for (uint32_t i = 0; i < got; ++i) free_.push_back(blocks[i]);  // give back, try smaller
            size /= 2;
        }
        if (!placed) continue;

        ShadowedLight shadowed;
        shadowed.gpuLight = r.c.gpuLight;
        shadowed.firstView = static_cast<uint32_t>(views_.size());
        shadowed.viewCount = r.faces;
        shadowed.strength = std::clamp(l.shadowStrength, 0.0f, 1.0f);
        shadowed.eye = r.c.eye;
        lights_.push_back(shadowed);

        // A receiver is looked up moved along its normal (normalBias texels), in the cube face its unmoved position is in: at
        // the face's edges it lands outside the 90 degrees by up to sqrt(6) times that, in a corner. Outside the tile it would
        // count as lit: thin bright lines along the faces' edges in what the light does not reach.
        const float moved = r.faces == 6 ? std::max(s.normalBias, 0.0f) * 2.45f : 0.0f;
        const float kept = std::min(margin + moved, static_cast<float>(size) * 0.25f);
        const float stretch = static_cast<float>(size) / std::max(1.0f, static_cast<float>(size) - 2.0f * kept);
        const float nearPlane = nearPlaneOf(l.range);
        static const Vec3 kFaces[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (uint32_t face = 0; face < r.faces; ++face) {
            ShadowView v;
            v.gpuLight = r.c.gpuLight;
            v.face = face;
            v.key = (r.id << 3) | face;
            v.position = l.position;
            float tanHalfFov;
            Vec3 dir;
            if (r.faces == 1) {
                dir = normalize(l.direction);
                tanHalfFov = std::tan(std::clamp(l.outerAngle, 0.01f, 1.4f)) * stretch;
            } else {
                dir = kFaces[face];
                tanHalfFov = stretch;  // 90 degrees + the filtering margin
            }
            v.view = lookAlong(l.position, dir);
            v.projection = perspective(2.0f * std::atan(tanHalfFov), 1.0f, nearPlane, std::max(l.range, nearPlane * 2.0f));
            v.viewProj = v.projection * v.view;
            v.texelPerMeter = 2.0f * tanHalfFov / static_cast<float>(size);
            v.x = blocks[face].x;
            v.y = blocks[face].y;
            v.size = size;
            v.frustum = Frustum::fromViewProj(v.viewProj);
            v.reach = {l.position, l.range};
            views_.push_back(v);
        }
    }
}

void ShadowPlanner::resolveCache(bool enabled) {
    // no tiles in this view (a camera that leaves shadows out): nothing is drawn over the others', they stay valid
    if (views_.empty()) return;
    std::unordered_map<uint64_t, CacheEntry> next;
    next.reserve(views_.size());
    for (ShadowView& v : views_) {
        auto it = cache_.find(v.key);
        const bool same = it != cache_.end() && it->second.x == v.x && it->second.y == v.y && it->second.size == v.size;
        v.render = !(enabled && !v.changed && same && it->second.hash == v.hash);
        v.hasPyramid = same && it->second.hasPyramid;
        if (v.hasPyramid) v.pyramidViewProj = it->second.pyramidViewProj;
        next[v.key] = {v.x, v.y, v.size, v.hash, v.hasPyramid, v.pyramidViewProj};
    }
    // Lights without tiles this frame are forgotten: another light may draw over their old tiles.
    cache_.swap(next);
}

void ShadowPlanner::pyramidDrawn(const ShadowView& v) {
    if (auto it = cache_.find(v.key); it != cache_.end()) {
        it->second.hasPyramid = true;
        it->second.pyramidViewProj = v.viewProj;
    }
}

void ShadowPlanner::forgetPyramids() {
    for (ShadowView& v : views_) v.hasPyramid = false;
    for (auto& [key, entry] : cache_) entry.hasPyramid = false;
}

}  // namespace me::render
