#include "me/rendering/QualityOptions.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>

#include "me/rendering/TextureStreaming.h"

namespace me {

namespace {

template <typename T>
T fromNumber(float value) {
    if constexpr (std::is_same_v<T, bool>) return value > 0.5f;
    else if constexpr (std::is_same_v<T, float>) return value;
    else {
        constexpr double kMost = static_cast<double>(std::numeric_limits<uint32_t>::max());
        return static_cast<uint32_t>(std::clamp(std::round(static_cast<double>(value)), 0.0, kMost));
    }
}

template <auto Member>
QualityOption option(const char* name, int* (*choice)() = nullptr, float* (*choiceReal)() = nullptr) {
    using T = std::remove_cvref_t<decltype(std::declval<QualityLevel&>().*Member)>;
    return {name, [](const QualityLevel& q) { return static_cast<float>(q.*Member); }, [](QualityLevel& q, float v) { q.*Member = fromNumber<T>(v); }, choice, choiceReal};
}

// a value that is an enum: numbers that are none change nothing
template <auto Member, auto Last>
QualityOption enumOption(const char* name, int* (*choice)()) {
    using T = decltype(Last);
    return {name, [](const QualityLevel& q) { return static_cast<float>(q.*Member); },
            [](QualityLevel& q, float v) {
                if (v >= 0.0f && v <= static_cast<float>(Last)) q.*Member = static_cast<T>(static_cast<int>(v + 0.5f));
            },
            choice};
}

template <int ShadowOverrides::*Member>
int* player() {
    return &(shadowOverrides().*Member);
}

std::vector<QualityOption> makeOptions() {
    using Q = QualityLevel;
    using P = ShadowOverrides;
    return {
        option<&Q::postProcessing>("postProcessing"),
        option<&Q::highQualityBloom>("highQualityBloom"),
        option<&Q::lutSize>("lutSize"),
        enumOption<&Q::antiAliasing, AntiAliasing::MSAA8>("antiAliasing", player<&P::antiAliasing>),
        option<&Q::renderScale>("renderScale"),
        option<&Q::taaSharpness>("taaSharpness"),
        enumOption<&Q::upscaleQuality, UpscaleQuality::Custom>("upscaleQuality", [] { return &upscalingOverrides().quality; }),
        option<&Q::upscaleSharpness>("upscaleSharpness", nullptr, [] { return &upscalingOverrides().sharpness; }),
        option<&Q::generatedFrames>("generatedFrames", [] { return &upscalingOverrides().generatedFrames; }),
        option<&Q::volumetricFog>("volumetricFog"),
        option<&Q::fogTileSize>("fogTileSize"),
        option<&Q::fogSlices>("fogSlices"),
        option<&Q::cloudsQuality>("cloudsQuality"),
        option<&Q::waterQuality>("waterQuality"),
        option<&Q::ambientOcclusion>("ambientOcclusion", player<&P::ambientOcclusion>),
        {"ssrQuality", [](const Q& q) { return q.screenSpaceReflections ? static_cast<float>(q.ssrQuality) : 0.0f; },
         [](Q& q, float v) {
             q.screenSpaceReflections = v > 0.5f;
             if (q.screenSpaceReflections) q.ssrQuality = fromNumber<uint32_t>(v);
         },
         player<&P::ssrQuality>},
        option<&Q::depthOfField>("depthOfField", player<&P::depthOfField>),
        option<&Q::motionBlur>("motionBlur", player<&P::motionBlur>),
        option<&Q::skyUpdateFrames>("skyUpdateFrames"),
        option<&Q::contactShadowSteps>("contactShadowSteps"),
        option<&Q::ssgiQuality>("ssgiQuality", player<&P::ssgiQuality>),
        option<&Q::liveLightQuality>("liveLightQuality", player<&P::liveLightQuality>),
        option<&Q::surfaceCacheQuality>("surfaceCacheLevel", player<&P::surfaceCacheQuality>),
        option<&Q::surfaceCachePatchPixels>("surfaceCachePatchPixels", player<&P::surfaceCachePatchPixels>),
        option<&Q::surfaceCacheRays>("surfaceCacheRays", player<&P::surfaceCacheRays>),
        option<&Q::surfaceCacheFrameRays>("surfaceCacheFrameRays", player<&P::surfaceCacheFrameRays>),
        option<&Q::surfaceCacheFrames>("surfaceCacheFrames", player<&P::surfaceCacheFrames>),
        option<&Q::surfaceCacheResolution>("surfaceCacheResolution", player<&P::surfaceCacheResolution>),
        option<&Q::giMethod>("giMethod", player<&P::giMethod>),
        option<&Q::liveLightPlaces>("liveLightPlaces"),
        option<&Q::liveLightUpdates>("liveLightUpdates"),
        option<&Q::liveLightCharacters>("liveLightCharacters"),
        option<&Q::liveLightGroupTriangles>("liveLightGroupTriangles"),
        option<&Q::reflectionProbeResolution>("reflectionProbeResolution"),
        option<&Q::reflectionProbeFaces>("reflectionProbeFaces"),
        option<&Q::refractionLayers>("refractionLayers"),
        option<&Q::reliefSteps>("reliefSteps", player<&P::reliefSteps>),
        option<&Q::reliefSilhouettes>("reliefSilhouettes", player<&P::reliefSilhouettes>),
        option<&Q::reliefShadows>("reliefShadows", player<&P::reliefShadows>),
        option<&Q::maxDecals>("maxDecals"),
        option<&Q::decalResolution>("decalResolution"),
        option<&Q::lodPixelError>("lodPixelError"),
        option<&Q::textureMemoryMB>("textureMemoryMB", [] { return &textureStreamingOverride().memoryMB; }),
        option<&Q::vfxSpawnScale>("vfxSpawnScale"),
        option<&Q::vfxDistanceScale>("vfxDistanceScale"),
        option<&Q::vfxParticleBudget>("vfxParticleBudget"),
        option<&Q::vfxMaxLights>("vfxMaxLights"),
    };
}

// The choices without a place of their own (QualityOption::choice), few at a time.
std::vector<std::pair<const QualityOption*, float>>& kept() {
    static std::vector<std::pair<const QualityOption*, float>> choices;
    return choices;
}

struct ProjectQuality {
    std::vector<QualityLevel> levels = RenderingSettings::defaultQualityLevels();
    uint32_t defaultLevel = RenderingSettings{}.defaultQuality;
};
ProjectQuality& projectQuality() {
    static ProjectQuality quality;
    return quality;
}

}  // namespace

const std::vector<QualityOption>& qualityOptions() {
    static const std::vector<QualityOption> options = makeOptions();
    return options;
}

const QualityOption* findQualityOption(std::string_view name) {
    for (const QualityOption& o : qualityOptions())
        if (name == o.name) return &o;
    return nullptr;
}

std::optional<float> qualityChoice(const QualityOption& option) {
    if (option.choice) return *option.choice() < 0 ? std::nullopt : std::optional(static_cast<float>(*option.choice()));
    if (option.choiceReal) return *option.choiceReal() < 0.0f ? std::nullopt : std::optional(*option.choiceReal());
    for (const auto& [chosen, value] : kept())
        if (chosen == &option) return value;
    return std::nullopt;
}

void setQualityChoice(const QualityOption& option, std::optional<float> value) {
    if (value && !std::isfinite(*value)) return;
    if (value) value = std::max(*value, 0.0f);  // (below 0 stands for none)
    if (option.choice) {
        *option.choice() = value ? static_cast<int>(std::min(std::round(static_cast<double>(*value)), static_cast<double>(std::numeric_limits<int>::max()))) : -1;
        return;
    }
    if (option.choiceReal) {
        *option.choiceReal() = value.value_or(-1.0f);
        return;
    }
    std::erase_if(kept(), [&](const auto& c) { return c.first == &option; });
    if (value) kept().emplace_back(&option, *value);
}

void resetQualityChoices() {
    for (const QualityOption& o : qualityOptions()) setQualityChoice(o, std::nullopt);
    upscalingOverrides() = {};
}

void applyQualityChoices(QualityLevel& level) {
    if (kept().empty()) return;
    for (const auto& [option, value] : kept()) option->set(level, value);
    level.limit();
}

void setProjectQuality(std::vector<QualityLevel> levels, uint32_t defaultLevel) {
    if (levels.empty()) return;
    projectQuality() = {std::move(levels), defaultLevel};
}

const std::vector<QualityLevel>& projectQualityLevels() { return projectQuality().levels; }

uint32_t currentQualityLevel() {
    const ProjectQuality& p = projectQuality();
    const uint32_t level = activeQualityLevel() >= 0 ? static_cast<uint32_t>(activeQualityLevel()) : p.defaultLevel;
    return std::min(level, static_cast<uint32_t>(p.levels.size() - 1));
}

}  // namespace me
