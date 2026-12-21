#include "me/terrain/TerrainMaterial.h"

#include <algorithm>
#include <cmath>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/Json.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace {

using nlohmann::json;

uint32_t hash2(int32_t x, int32_t z, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float valueNoise(float x, float z, uint32_t seed) {
    const float fx = std::floor(x), fz = std::floor(z);
    const int32_t ix = static_cast<int32_t>(fx), iz = static_cast<int32_t>(fz);
    float tx = x - fx, tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    constexpr float inv = 1.0f / 4294967295.0f;
    const float a = static_cast<float>(hash2(ix, iz, seed)) * inv, b = static_cast<float>(hash2(ix + 1, iz, seed)) * inv;
    const float c = static_cast<float>(hash2(ix, iz + 1, seed)) * inv, d = static_cast<float>(hash2(ix + 1, iz + 1, seed)) * inv;
    const float top = a + (b - a) * tx, bottom = c + (d - c) * tx;
    return top + (bottom - top) * tz;
}

float smoothstep(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 1 between lo and hi, blending over `falloff` on both sides; a bound at the end of the value's
// domain (slopes 0 / 90, curvature -1 / 1, heights beyond +-10 km) is open: no fade there.
float band(float x, float lo, float hi, float falloff, float domainMin, float domainMax) {
    const float f = std::max(falloff, 1e-4f);
    const float lower = lo <= domainMin ? 1.0f : smoothstep(lo - f, lo + f, x);
    const float upper = hi >= domainMax ? 1.0f : 1.0f - smoothstep(hi - f, hi + f, x);
    return lower * upper;
}

json idJson(uint64_t id) { return id ? json(AssetDatabase::idToString(id)) : json(nullptr); }
uint64_t idFrom(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? AssetDatabase::idFromString(it->get<std::string>()) : 0;
}

uint32_t packColor(int r, int g, int b) { return 0xFF000000u | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(r); }

}  // namespace

float terrainNoise(float x, float z, uint32_t seed) {
    // three octaves, rotated a little each so the grid does not show
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    float px = x, pz = z;
    for (uint32_t o = 0; o < 3; ++o) {
        sum += valueNoise(px, pz, seed + o * 1013u) * amp;
        norm += amp;
        const float rx = px * 1.6f - pz * 1.2f, rz = px * 1.2f + pz * 1.6f;  // x2 with a rotation
        px = rx + 17.31f;
        pz = rz - 9.17f;
        amp *= 0.5f;
    }
    return sum / norm;
}

TerrainMaterial TerrainMaterial::defaultMaterial() {
    TerrainMaterial m;
    TerrainLayer grass;
    grass.name = "Grass";
    grass.color = packColor(92, 116, 56);
    grass.tiling = 3.0f;
    grass.smoothness = 0.12f;
    TerrainLayer dirt;
    dirt.name = "Dirt";
    dirt.color = packColor(118, 94, 68);
    dirt.tiling = 3.0f;
    dirt.smoothness = 0.18f;
    dirt.rule.enabled = true;
    dirt.rule.slopeMin = 22.0f;
    dirt.rule.slopeFalloff = 7.0f;
    dirt.rule.noiseAmount = 0.6f;
    dirt.rule.noiseThreshold = 0.52f;
    dirt.rule.noiseScale = 28.0f;
    TerrainLayer rock;
    rock.name = "Rock";
    rock.color = packColor(112, 108, 102);
    rock.tiling = 6.0f;
    rock.smoothness = 0.3f;
    rock.triplanar = true;
    rock.heightOffset = 0.2f;
    rock.rule.enabled = true;
    rock.rule.slopeMin = 34.0f;
    rock.rule.slopeFalloff = 4.0f;
    TerrainLayer snow;
    snow.name = "Snow";
    snow.color = packColor(236, 240, 246);
    snow.tiling = 5.0f;
    snow.smoothness = 0.55f;
    snow.rule.enabled = true;
    snow.rule.heightMin = 140.0f;
    snow.rule.heightFalloff = 12.0f;
    snow.rule.heightJitter = 14.0f;
    snow.rule.slopeMax = 40.0f;
    snow.rule.slopeFalloff = 6.0f;
    m.layers = {grass, dirt, rock, snow};
    return m;
}

json TerrainMaterial::toJson() const {
    json layersJson = json::array();
    for (const TerrainLayer& l : layers) {
        const TerrainLayerRule& r = l.rule;
        layersJson.push_back({
            {"name", l.name},
            {"albedo", idJson(l.albedo)},
            {"normal", idJson(l.normal)},
            {"mask", idJson(l.mask)},
            {"color", l.color},
            {"tiling", l.tiling},
            {"metallic", l.metallic},
            {"smoothness", l.smoothness},
            {"normalStrength", l.normalStrength},
            {"heightOffset", l.heightOffset},
            {"triplanar", l.triplanar},
            {"rule",
             {{"enabled", r.enabled},
              {"heightMin", r.heightMin},
              {"heightMax", r.heightMax},
              {"heightFalloff", r.heightFalloff},
              {"heightJitter", r.heightJitter},
              {"slopeMin", r.slopeMin},
              {"slopeMax", r.slopeMax},
              {"slopeFalloff", r.slopeFalloff},
              {"curvatureMin", r.curvatureMin},
              {"curvatureMax", r.curvatureMax},
              {"curvatureFalloff", r.curvatureFalloff},
              {"noiseScale", r.noiseScale},
              {"noiseAmount", r.noiseAmount},
              {"noiseThreshold", r.noiseThreshold},
              {"opacity", r.opacity},
              {"mask", r.mask},
              {"maskMin", r.maskMin},
              {"maskMax", r.maskMax},
              {"maskFalloff", r.maskFalloff},
              {"maskStrength", r.maskStrength}}},
        });
    }
    return {{"version", 1},
            {"textureSize", textureSize},
            {"heightBlend", heightBlend},
            {"triplanarSlope", triplanarSlope},
            {"distanceTiling", distanceTiling},
            {"distanceStart", distanceStart},
            {"macroVariation", macroVariation},
            {"macroScale", macroScale},
            {"layers", layersJson}};
}

bool TerrainMaterial::fromJson(const json& j, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a terrain material";
        return false;
    }
    TerrainMaterial m;
    m.layers.clear();
    jsonRead(j, "textureSize", m.textureSize);
    jsonRead(j, "heightBlend", m.heightBlend);
    jsonRead(j, "triplanarSlope", m.triplanarSlope);
    jsonRead(j, "distanceTiling", m.distanceTiling);
    jsonRead(j, "distanceStart", m.distanceStart);
    jsonRead(j, "macroVariation", m.macroVariation);
    jsonRead(j, "macroScale", m.macroScale);
    if (auto it = j.find("layers"); it != j.end() && it->is_array())
        for (const json& lj : *it) {
            if (m.layers.size() >= kMaxLayers) break;
            TerrainLayer l;
            jsonRead(lj, "name", l.name);
            l.albedo = idFrom(lj, "albedo");
            l.normal = idFrom(lj, "normal");
            l.mask = idFrom(lj, "mask");
            jsonRead(lj, "color", l.color);
            jsonRead(lj, "tiling", l.tiling);
            jsonRead(lj, "metallic", l.metallic);
            jsonRead(lj, "smoothness", l.smoothness);
            jsonRead(lj, "normalStrength", l.normalStrength);
            jsonRead(lj, "heightOffset", l.heightOffset);
            jsonRead(lj, "triplanar", l.triplanar);
            if (auto rj = lj.find("rule"); rj != lj.end()) {
                TerrainLayerRule& r = l.rule;
                jsonRead(*rj, "enabled", r.enabled);
                jsonRead(*rj, "heightMin", r.heightMin);
                jsonRead(*rj, "heightMax", r.heightMax);
                jsonRead(*rj, "heightFalloff", r.heightFalloff);
                jsonRead(*rj, "heightJitter", r.heightJitter);
                jsonRead(*rj, "slopeMin", r.slopeMin);
                jsonRead(*rj, "slopeMax", r.slopeMax);
                jsonRead(*rj, "slopeFalloff", r.slopeFalloff);
                jsonRead(*rj, "curvatureMin", r.curvatureMin);
                jsonRead(*rj, "curvatureMax", r.curvatureMax);
                jsonRead(*rj, "curvatureFalloff", r.curvatureFalloff);
                jsonRead(*rj, "noiseScale", r.noiseScale);
                jsonRead(*rj, "noiseAmount", r.noiseAmount);
                jsonRead(*rj, "noiseThreshold", r.noiseThreshold);
                jsonRead(*rj, "opacity", r.opacity);
                jsonRead(*rj, "mask", r.mask);
                jsonRead(*rj, "maskMin", r.maskMin);
                jsonRead(*rj, "maskMax", r.maskMax);
                jsonRead(*rj, "maskFalloff", r.maskFalloff);
                jsonRead(*rj, "maskStrength", r.maskStrength);
            }
            l.tiling = std::max(l.tiling, 0.05f);
            m.layers.push_back(std::move(l));
        }
    if (m.layers.empty()) m.layers.push_back(TerrainLayer{});
    m.textureSize = std::clamp(m.textureSize, 64u, 4096u);
    m.version = version + 1;
    *this = std::move(m);
    return true;
}

bool TerrainMaterial::save(const std::filesystem::path& file, std::string* error) const {
    std::ofstream out(file, std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << toJson().dump(2) << '\n';
    return static_cast<bool>(out);
}

bool TerrainMaterial::load(const std::filesystem::path& file, std::string* error) {
    vfs::IStream in(file);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = file.string() + ": invalid JSON";
        return false;
    }
    return fromJson(j, error);
}

bool TerrainMaterial::usesMasks() const {
    return std::any_of(layers.begin(), layers.end(), [](const TerrainLayer& l) { return l.rule.usesMask(); });
}

float TerrainMaterial::ruleMask(uint32_t index, float height, float slope, float curvature, float x, float z, const float* mask) const {
    if (index >= layers.size()) return 0.0f;
    const TerrainLayerRule& r = layers[index].rule;
    if (!r.enabled || r.opacity <= 0.0f) return 0.0f;
    if (r.usesMask() && !mask) return 0.0f;  // baked into the paint (renderer, game)
    const uint32_t seed = index * 7919u + 1u;
    const float invScale = 1.0f / std::max(r.noiseScale, 0.1f);
    float h = height;
    if (r.heightJitter > 0.0f) h += (terrainNoise(x * invScale * 0.7f + 3.1f, z * invScale * 0.7f - 7.7f, seed + 77u) - 0.5f) * 2.0f * r.heightJitter;
    float m = r.opacity;
    m *= band(h, r.heightMin, r.heightMax, r.heightFalloff, -10000.0f, 10000.0f);
    m *= band(slope, r.slopeMin, r.slopeMax, r.slopeFalloff, 0.0f, 90.0f);
    m *= band(curvature, r.curvatureMin, r.curvatureMax, r.curvatureFalloff, -1.0f, 1.0f);
    if (r.noiseAmount > 0.0f && m > 0.0f) {
        const float n = terrainNoise(x * invScale, z * invScale, seed);
        const float patch = smoothstep(r.noiseThreshold - 0.08f, r.noiseThreshold + 0.08f, n);
        m *= 1.0f + (patch - 1.0f) * std::clamp(r.noiseAmount, 0.0f, 1.0f);
    }
    if (r.usesMask() && *mask >= 0.0f && m > 0.0f)
        m *= 1.0f + (band(*mask, r.maskMin, r.maskMax, r.maskFalloff, 0.0f, 1.0f) - 1.0f) * std::clamp(r.maskStrength, 0.0f, 1.0f);
    return std::clamp(m, 0.0f, 1.0f);
}

void TerrainMaterial::ruleWeights(float height, Vec3 normal, float curvature, float x, float z, float out[kMaxLayers], const float* masks) const {
    for (uint32_t i = 0; i < kMaxLayers; ++i) out[i] = 0.0f;
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(layers.size(), kMaxLayers));
    if (n == 0) return;
    const float slope = std::acos(std::clamp(normal.y, -1.0f, 1.0f)) * (180.0f / 3.14159265f);
    float remaining = 1.0f;
    for (uint32_t i = n - 1; i >= 1; --i) {
        const float w = remaining * ruleMask(i, height, slope, curvature, x, z, masks ? masks + i : nullptr);
        out[i] = w;
        remaining -= w;
    }
    out[0] = std::max(remaining, 0.0f);
}

void TerrainMaterial::layerWeights(float height, Vec3 normal, float curvature, float x, float z, const float painted[kMaxLayers],
                                   float out[kMaxLayers]) const {
    ruleWeights(height, normal, curvature, x, z, out);
    float paintedSum = 0.0f;
    for (uint32_t i = 0; i < kMaxLayers; ++i) paintedSum += i < layers.size() ? painted[i] : 0.0f;
    const float free = std::clamp(1.0f - paintedSum, 0.0f, 1.0f);
    const float scale = paintedSum > 1.0f ? 1.0f / paintedSum : 1.0f;
    for (uint32_t i = 0; i < kMaxLayers; ++i) out[i] = (i < layers.size() ? painted[i] * scale : 0.0f) + free * out[i];
}

}  // namespace me
