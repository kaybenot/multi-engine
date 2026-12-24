// The built-in panner (3D sound without a spatializer package) and the spatializer registry.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>

#include "me/audio/AudioEngine.h"
#include "me/audio/Spatializer.h"
#include "me/core/Math.h"

namespace me::audio {

namespace {

Spatializer*& activeSpatializer() {
    static Spatializer* s = nullptr;
    return s;
}

// Linear pan law with a unity center: hard left = (1, 0), center = (1, 1).
void panGains(float pan, float& left, float& right) {
    pan = std::clamp(pan, -1.0f, 1.0f);
    left = std::min(1.0f, 1.0f - pan);
    right = std::min(1.0f, 1.0f + pan);
}

class PannerVoice final : public SpatialVoice {
public:
    explicit PannerVoice(uint32_t channels) : channels_(channels == 2 ? 2u : 1u) {}

    void process(const SpatialParams& p, const float* in, float* out, uint32_t frames) override {
        const float blend = std::clamp(p.spatialBlend, 0.0f, 1.0f);
        const Vec3 dir = directionInListenerSpace(p);
        float l = 1.0f, r = 1.0f;
        panGains(dir.x * blend, l, r);
        const float gain = 1.0f + (p.distanceGain - 1.0f) * blend;
        const float targetL = l * gain, targetR = r * gain;
        if (first_) {
            gainL_ = targetL;
            gainR_ = targetR;
            first_ = false;
        }
        // ramp across the block: no clicks when the source moves
        const float stepL = frames ? (targetL - gainL_) / static_cast<float>(frames) : 0.0f;
        const float stepR = frames ? (targetR - gainR_) / static_cast<float>(frames) : 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            gainL_ += stepL;
            gainR_ += stepR;
            const float inL = in[i * channels_];
            const float inR = in[i * channels_ + channels_ - 1];
            out[i * 2] = inL * gainL_;
            out[i * 2 + 1] = inR * gainR_;
        }
        gainL_ = targetL;
        gainR_ = targetR;
    }

private:
    uint32_t channels_;
    float gainL_ = 1.0f, gainR_ = 1.0f;
    bool first_ = true;
};

}  // namespace

namespace {
// Steam Audio's material presets (absorption / scattering / transmission at 400 Hz, 2.5 kHz, 15 kHz).
const AcousticMaterial kMaterials[] = {
    {"Generic", {0.10f, 0.20f, 0.30f}, 0.05f, {0.100f, 0.050f, 0.030f}},
    {"Brick", {0.03f, 0.04f, 0.07f}, 0.05f, {0.015f, 0.015f, 0.015f}},
    {"Concrete", {0.05f, 0.07f, 0.08f}, 0.05f, {0.015f, 0.002f, 0.001f}},
    {"Ceramic", {0.01f, 0.02f, 0.02f}, 0.05f, {0.060f, 0.044f, 0.011f}},
    {"Gravel", {0.60f, 0.70f, 0.80f}, 0.05f, {0.031f, 0.012f, 0.008f}},
    {"Carpet", {0.24f, 0.69f, 0.73f}, 0.05f, {0.020f, 0.005f, 0.003f}},
    {"Glass", {0.06f, 0.03f, 0.02f}, 0.05f, {0.060f, 0.044f, 0.011f}},
    {"Plaster", {0.12f, 0.06f, 0.04f}, 0.05f, {0.056f, 0.056f, 0.004f}},
    {"Wood", {0.11f, 0.07f, 0.06f}, 0.05f, {0.070f, 0.014f, 0.005f}},
    {"Metal", {0.20f, 0.07f, 0.06f}, 0.05f, {0.200f, 0.025f, 0.010f}},
    {"Rock", {0.13f, 0.20f, 0.24f}, 0.05f, {0.015f, 0.002f, 0.001f}},
};
}  // namespace

uint32_t acousticMaterialCount() { return static_cast<uint32_t>(sizeof(kMaterials) / sizeof(kMaterials[0])); }

const AcousticMaterial& acousticMaterial(uint32_t index) { return kMaterials[index < acousticMaterialCount() ? index : 0]; }

uint32_t acousticMaterialFromName(std::string_view name) {
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // the first word found wins: the more specific ones first ("stone tiles" are tiles, "glass door" is glass)
    static const std::pair<const char*, uint32_t> kWords[] = {
        {"carpet", 5}, {"rug", 5},       {"fabric", 5},   {"cloth", 5},     {"curtain", 5},  {"glass", 6},   {"window", 6},
        {"tile", 3},   {"ceramic", 3},   {"porcelain", 3}, {"marble", 3},   {"brick", 1},    {"concrete", 2}, {"cement", 2},
        {"asphalt", 2}, {"plaster", 7},  {"drywall", 7},  {"stucco", 7},    {"wallpaper", 7}, {"wood", 8},   {"plank", 8},
        {"timber", 8}, {"oak", 8},       {"pine", 8},     {"parquet", 8},   {"plywood", 8},  {"metal", 9},   {"steel", 9},
        {"iron", 9},   {"alumin", 9},    {"copper", 9},   {"brass", 9},     {"gravel", 4},   {"sand", 4},    {"dirt", 4},
        {"soil", 4},   {"grass", 4},     {"rock", 10},    {"stone", 10},    {"cliff", 10},   {"cave", 10},   {"boulder", 10},
    };
    for (const auto& [word, material] : kWords)
        if (lower.find(word) != std::string::npos) return material;
    return 0;
}

bool readAcousticProbeInfo(const std::vector<uint8_t>& data, AcousticProbeInfo& out) {
    // "MEAC", version, flags (1 reverb, 2 pathing, from bit 8 on the number of baked sounds), order, probes, the volume (14 floats), then the spatializer's data
    constexpr size_t kHeader = 4 + 4 * 4 + 14 * 4;
    if (data.size() < kHeader || std::memcmp(data.data(), "MEAC", 4) != 0) return false;
    auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, data.data() + at, 4);
        return v;
    };
    auto f32 = [&](size_t at) {
        float v;
        std::memcpy(&v, data.data() + at, 4);
        return v;
    };
    out.version = u32(4);
    const uint32_t flags = u32(8);
    out.reverb = (flags & 1) != 0;
    out.pathing = (flags & 2) != 0;
    out.sounds = static_cast<int>(flags >> 8);
    out.order = static_cast<int>(u32(12));
    out.probes = static_cast<int>(u32(16));
    size_t at = 20;
    float v[14];
    for (float& x : v) x = f32(at), at += 4;
    out.volume.center = {v[0], v[1], v[2]};
    for (int i = 0; i < 3; ++i) out.volume.axes[i] = {v[3 + i * 3], v[4 + i * 3], v[5 + i * 3]};
    out.volume.spacing = v[12];
    out.volume.height = v[13];
    return out.version >= 1;
}

Vec3 directionInListenerSpace(const SpatialParams& p) {
    const Vec3 d = p.source - p.listener;
    const float len = std::sqrt(lengthSq(d));
    if (len < 1e-4f) return {0, 0, -1};
    const Vec3 f = normalize(lengthSq(p.listenerForward) > 1e-8f ? p.listenerForward : Vec3{0, 0, -1});
    Vec3 r = cross(f, lengthSq(p.listenerUp) > 1e-8f ? p.listenerUp : Vec3{0, 1, 0});
    if (lengthSq(r) < 1e-8f) r = cross(f, Vec3{0, 0, 1});  // looking straight up / down
    r = normalize(r);
    const Vec3 u = cross(r, f);
    const Vec3 n = d * (1.0f / len);
    return {dot(n, r), dot(n, u), -dot(n, f)};
}

std::unique_ptr<SpatialVoice> createPannerVoice(uint32_t inputChannels) { return std::make_unique<PannerVoice>(inputChannels); }

void setSpatializer(Spatializer* spatializer) {
    if (activeSpatializer() == spatializer) return;
    activeSpatializer() = spatializer;
    // The engine stops its sounds and the spatializer it started, then starts this one.
    AudioEngine::instance().spatializerChanged();
}

Spatializer* spatializer() { return activeSpatializer(); }

}  // namespace me::audio
