#include "me/rendering/Environment.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <mutex>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/rendering/RenderingAssets.h"
#include "me/core/VirtualFiles.h"

namespace me {
using nlohmann::json;

float ev100FromCamera(float aperture, float shutterSpeed, float iso) {
    // EV100 = log2(N^2 / t * 100 / S)
    aperture = std::max(aperture, 0.1f);
    shutterSpeed = std::max(shutterSpeed, 1e-6f);
    iso = std::max(iso, 1.0f);
    return std::log2(aperture * aperture / shutterSpeed * 100.0f / iso);
}

// ============================================================================ the table

namespace {

enum EffectIndex : uint16_t {
    kExposure, kTonemapping, kBloom, kColorAdjustments, kWhiteBalance, kLiftGammaGain, kShadowsMidtonesHighlights,
    kSplitToning, kVignette, kChromaticAberration, kLensDistortion, kFilmGrain,
    kSky, kGradientSky, kCubemapSky, kPhysicalSky, kFog, kClouds, kCloudLayer,
    kDepthOfField, kMotionBlur, kAmbientOcclusion, kSsr, kGi, kSsgi, kSurfaceCache, kLiveLight, kLightShafts, kLensFlare, kWind,
};

#define ME_ENV_OFFSET(path) static_cast<uint32_t>(offsetof(EnvironmentSettings, path))

const std::vector<EnvironmentEffect> kEffects = {
    {"exposure", "Exposure", "Camera", "How bright the scene is shown: a fixed EV100, automatic (adapts like an eye) or from a physical camera."},
    {"tonemapping", "Tonemapping", "Color", "Maps the HDR image to the screen's range. Neutral keeps hues, ACES is filmic, AgX handles bright saturated colors gracefully."},
    {"bloom", "Bloom", "Camera", "Light bleeding around bright parts of the image (and lens dirt lit by it)."},
    {"colorAdjustments", "Color Adjustments", "Color", "Post exposure, contrast, color filter, hue shift and saturation."},
    {"whiteBalance", "White Balance", "Color", "Removes color casts: temperature (blue - orange) and tint (green - magenta)."},
    {"liftGammaGain", "Lift Gamma Gain", "Color", "Color and brightness of the dark (lift), middle (gamma) and bright (gain) tones."},
    {"shadowsMidtonesHighlights", "Shadows Midtones Highlights", "Color", "Like Lift Gamma Gain, with adjustable ranges of the three tone zones."},
    {"splitToning", "Split Toning", "Color", "Tints the shadows and the highlights with two colors."},
    {"vignette", "Vignette", "Camera", "Darkens (or colors) the edges of the image."},
    {"chromaticAberration", "Chromatic Aberration", "Camera", "Color fringes towards the edges, like a cheap lens."},
    {"lensDistortion", "Lens Distortion", "Camera", "Barrel or pincushion distortion of the image."},
    {"filmGrain", "Film Grain", "Camera", "Animated grain, stronger in the dark parts."},
    {"sky", "Visual Environment", "Sky", "Which sky the camera sees and whether ambient light and reflections come from it."},
    {"gradientSky", "Gradient Sky", "Sky", "A sky of three colors (top, horizon, bottom). Cheapest."},
    {"cubemapSky", "Cubemap Sky", "Sky", "A sky from a panorama texture (equirectangular, HDR or LDR)."},
    {"physicalSky", "Physically Based Sky", "Sky", "An atmosphere simulated from the sun's position: blue days, red sunsets, haze over distance (aerial perspective)."},
    {"fog", "Fog", "Fog", "Height fog with an optional volumetric part lit by the sun (god rays) and local lights."},
    {"clouds", "Volumetric Clouds", "Clouds", "Ray-marched 3D clouds lit by the sun and the sky, moving with the wind, casting shadows on the ground. Needs the Physically Based Sky."},
    {"cloudLayer", "Cloud Layer", "Clouds", "A flat, cheap layer of clouds high in the sky (any sky type)."},
    {"depthOfField", "Depth Of Field", "Lens", "Blur in front of and behind the focus."},
    {"motionBlur", "Motion Blur", "Lens", "Blur along the movement of the camera and of objects, as a film camera's shutter makes it. Looks the same at every frame rate."},
    {"ambientOcclusion", "Ambient Occlusion", "Lighting", "Screen-space ambient occlusion (GTAO): contact darkening in corners and creases."},
    {"ssr", "Screen Space Reflections", "Lighting",
     "Reflections of what is on screen, sharp on smooth surfaces (water, wet floors, metal), blurred on rougher ones. "
     "Where the screen does not show the reflected thing: the sky, or with Screen Space GI the light of the surroundings."},
    {"gi", "Global Illumination", "Lighting",
     "Which way finds the light from the surroundings on this map. Every one has its own effect with its settings; where the graphics card or "
     "the quality level cannot do the chosen one, the next simpler one runs. Players can choose another (C#: GraphicsSettings.GlobalIllumination)."},
    {"ssgi", "Screen Space GI", "Lighting",
     "Light bounced off what is on screen (a red wall tints the floor, rooms darker than the yard), every frame, no baking: follows a "
     "moving sun and lamps. Directions nothing on screen covers get the sky / AmbientLight. Replaces Ambient Occlusion while on. "
     "Quality per level (Quality > Screen space GI)."},
    {"surfaceCache", "Surface Cache GI", "Lighting",
     "The light from the surroundings kept on patches of the surfaces in view, a few rays per patch and frame: calm and cheap, also from what is "
     "not on screen, without a bake. Runs without ray tracing hardware too, faster with it. Quality per level (Quality > Surface cache)."},
    {"liveLight", "Live Light (Ray Tracing, Experimental)", "Lighting",
     "Experimental: dark halls can come out too dark, and their light can shift slowly. Light from the surroundings and reflections found with rays every frame, also of what is not on screen: follows doors, lamps and the sun "
     "everywhere, without a bake. Needs a graphics card with ray tracing; others show the map's bake, light probes, Screen Space GI and "
     "Screen Space Reflections. Quality per level (Quality > Live light)."},
    {"lightShafts", "Light Shafts", "Fog",
     "Rays of light around the sun behind trees, buildings and clouds, found in the picture alone: cheap, without volumetric fog. Only while the sun is "
     "in view or near the edge of the picture. Where Fog is volumetric its own rays show instead, never both."},
    {"lensFlare", "Lens Flare", "Lens",
     "Reflections in the lens, glow and rays around the sun and lamps, gone as far as something covers the light. The look is a Lens Flare asset; "
     "without one, the ghosts of a real 50 mm lens. A Lens Flare component on a light changes it for that light."},
    {"wind", "Wind", "Wind", "The wind near the ground: grass and trees move with it, gusts cross the land. Clouds and water have a wind of their own."},
};

using K = EnvParamKind;

std::vector<EnvironmentParam> makeParams() {
    std::vector<EnvironmentParam> p;
    auto add = [&](uint16_t effect, const char* id, const char* label, K kind, uint32_t offset, float mn = 0, float mx = 0,
                   const char* tooltip = "", std::vector<const char*> options = {}, bool log = false) {
        EnvironmentParam e;
        e.effect = effect;
        e.id = id;
        e.label = label;
        e.kind = kind;
        e.offset = offset;
        e.min = mn;
        e.max = mx;
        e.options = std::move(options);
        e.tooltip = tooltip;
        e.logarithmic = log;
        p.push_back(std::move(e));
    };
    // ---- exposure
    add(kExposure, "mode", "Mode", K::Enum, ME_ENV_OFFSET(exposure.mode), 0, 0,
        "Fixed: one EV100. Automatic: adapts to the scene's brightness. Physical Camera: aperture, shutter and ISO.",
        {"Fixed", "Automatic", "Physical Camera"});
    add(kExposure, "fixedEV", "Fixed EV100", K::Float, ME_ENV_OFFSET(exposure.fixedEV), -6, 20,
        "Higher = darker image. Sunny day ~15, overcast ~12, indoors ~7, night ~0.");
    add(kExposure, "compensation", "Compensation", K::Float, ME_ENV_OFFSET(exposure.compensation), -5, 5, "EV added to every mode (+1 = twice as bright).");
    add(kExposure, "minEV", "Limit Min", K::Float, ME_ENV_OFFSET(exposure.minEV), -10, 20, "Automatic: the darkest scene it fully adapts to (EV100).");
    add(kExposure, "maxEV", "Limit Max", K::Float, ME_ENV_OFFSET(exposure.maxEV), -10, 20, "Automatic: the brightest scene it fully adapts to (EV100).");
    add(kExposure, "speedUp", "Adaptation Dark", K::Float, ME_ENV_OFFSET(exposure.speedUp), 0.05f, 20, "EV per second when the scene gets darker.");
    add(kExposure, "speedDown", "Adaptation Light", K::Float, ME_ENV_OFFSET(exposure.speedDown), 0.05f, 20, "EV per second when the scene gets brighter.");
    add(kExposure, "metering", "Metering", K::Enum, ME_ENV_OFFSET(exposure.metering), 0, 0, "Which pixels count most.", {"Average", "Center Weighted"});
    add(kExposure, "histogramLow", "Histogram Low %", K::Float, ME_ENV_OFFSET(exposure.histogramLow), 0, 99, "Darkest pixels ignored (%).");
    add(kExposure, "histogramHigh", "Histogram High %", K::Float, ME_ENV_OFFSET(exposure.histogramHigh), 1, 100, "Brightest pixels above this % are ignored.");
    add(kExposure, "aperture", "Aperture (f/)", K::Float, ME_ENV_OFFSET(exposure.aperture), 0.7f, 32, "Physical Camera: f-number.");
    add(kExposure, "shutterSpeed", "Shutter Speed (s)", K::Float, ME_ENV_OFFSET(exposure.shutterSpeed), 0.0001f, 1, "Physical Camera: seconds.", {}, true);
    add(kExposure, "iso", "ISO", K::Float, ME_ENV_OFFSET(exposure.iso), 25, 12800, "Physical Camera: sensor sensitivity.", {}, true);
    // ---- tonemapping
    add(kTonemapping, "mode", "Mode", K::Enum, ME_ENV_OFFSET(tonemapping.mode), 0, 0,
        "None clips at 1. Neutral (Khronos PBR Neutral) keeps colors as authored, ACES is filmic and contrasty, AgX desaturates highlights naturally.",
        {"None", "Neutral", "ACES", "AgX", "Reinhard"});
    add(kTonemapping, "agxLook", "AgX Look", K::Enum, ME_ENV_OFFSET(tonemapping.agxLook), 0, 0, "", {"Base", "Punchy"});
    // ---- bloom
    add(kBloom, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(bloom.intensity), 0, 2, "0 = off.");
    add(kBloom, "threshold", "Threshold", K::Float, ME_ENV_OFFSET(bloom.threshold), 0, 10, "Brightness (after exposure, 1 = white) where bloom starts.");
    add(kBloom, "knee", "Soft Knee", K::Float, ME_ENV_OFFSET(bloom.knee), 0, 1, "Softens the threshold.");
    add(kBloom, "scatter", "Scatter", K::Float, ME_ENV_OFFSET(bloom.scatter), 0, 1, "How far the glow spreads.");
    add(kBloom, "tint", "Tint", K::Color, ME_ENV_OFFSET(bloom.tint));
    add(kBloom, "clamp", "Clamp", K::Float, ME_ENV_OFFSET(bloom.clamp), 1, 65000, "Brightest value that may bloom (removes fireflies).", {}, true);
    add(kBloom, "dirtTexture", "Lens Dirt", K::Texture, ME_ENV_OFFSET(bloom.dirtTexture), 0, 0, "A texture of smudges lit by the bloom.");
    add(kBloom, "dirtIntensity", "Lens Dirt Intensity", K::Float, ME_ENV_OFFSET(bloom.dirtIntensity), 0, 10);
    // ---- color
    add(kColorAdjustments, "postExposure", "Post Exposure (EV)", K::Float, ME_ENV_OFFSET(colorAdjustments.postExposure), -5, 5,
        "Brightens or darkens after automatic exposure (does not change what it measures).");
    add(kColorAdjustments, "contrast", "Contrast", K::Float, ME_ENV_OFFSET(colorAdjustments.contrast), -100, 100);
    add(kColorAdjustments, "colorFilter", "Color Filter", K::HdrColor, ME_ENV_OFFSET(colorAdjustments.colorFilter), 0, 0, "Multiplies the image.");
    add(kColorAdjustments, "hueShift", "Hue Shift", K::Float, ME_ENV_OFFSET(colorAdjustments.hueShift), -180, 180);
    add(kColorAdjustments, "saturation", "Saturation", K::Float, ME_ENV_OFFSET(colorAdjustments.saturation), -100, 100);
    add(kWhiteBalance, "temperature", "Temperature", K::Float, ME_ENV_OFFSET(whiteBalance.temperature), -100, 100, "Negative = cooler (bluer), positive = warmer.");
    add(kWhiteBalance, "tint", "Tint", K::Float, ME_ENV_OFFSET(whiteBalance.tint), -100, 100, "Negative = greener, positive = more magenta.");
    add(kLiftGammaGain, "lift", "Lift", K::Trackball, ME_ENV_OFFSET(liftGammaGain.lift), -1, 1, "Dark tones: color and offset.");
    add(kLiftGammaGain, "gamma", "Gamma", K::Trackball, ME_ENV_OFFSET(liftGammaGain.gamma), -1, 1, "Middle tones: color and offset.");
    add(kLiftGammaGain, "gain", "Gain", K::Trackball, ME_ENV_OFFSET(liftGammaGain.gain), -1, 1, "Bright tones: color and offset.");
    add(kShadowsMidtonesHighlights, "shadows", "Shadows", K::Trackball, ME_ENV_OFFSET(shadowsMidtonesHighlights.shadows), -1, 1);
    add(kShadowsMidtonesHighlights, "midtones", "Midtones", K::Trackball, ME_ENV_OFFSET(shadowsMidtonesHighlights.midtones), -1, 1);
    add(kShadowsMidtonesHighlights, "highlights", "Highlights", K::Trackball, ME_ENV_OFFSET(shadowsMidtonesHighlights.highlights), -1, 1);
    add(kShadowsMidtonesHighlights, "shadowsStart", "Shadows Start", K::Float, ME_ENV_OFFSET(shadowsMidtonesHighlights.shadowsStart), 0, 1);
    add(kShadowsMidtonesHighlights, "shadowsEnd", "Shadows End", K::Float, ME_ENV_OFFSET(shadowsMidtonesHighlights.shadowsEnd), 0, 1);
    add(kShadowsMidtonesHighlights, "highlightsStart", "Highlights Start", K::Float, ME_ENV_OFFSET(shadowsMidtonesHighlights.highlightsStart), 0, 1);
    add(kShadowsMidtonesHighlights, "highlightsEnd", "Highlights End", K::Float, ME_ENV_OFFSET(shadowsMidtonesHighlights.highlightsEnd), 0, 1);
    add(kSplitToning, "shadows", "Shadows", K::Color, ME_ENV_OFFSET(splitToning.shadows), 0, 0, "Gray = no tint.");
    add(kSplitToning, "highlights", "Highlights", K::Color, ME_ENV_OFFSET(splitToning.highlights), 0, 0, "Gray = no tint.");
    add(kSplitToning, "balance", "Balance", K::Float, ME_ENV_OFFSET(splitToning.balance), -100, 100);
    // ---- camera / lens
    add(kVignette, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(vignette.intensity), 0, 1);
    add(kVignette, "color", "Color", K::Color, ME_ENV_OFFSET(vignette.color));
    add(kVignette, "center", "Center", K::Vec2, ME_ENV_OFFSET(vignette.center), 0, 1);
    add(kVignette, "smoothness", "Smoothness", K::Float, ME_ENV_OFFSET(vignette.smoothness), 0.01f, 1);
    add(kVignette, "rounded", "Rounded", K::Bool, ME_ENV_OFFSET(vignette.rounded), 0, 0, "A circle whatever the screen's aspect.");
    add(kChromaticAberration, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(chromaticAberration.intensity), 0, 1);
    add(kLensDistortion, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(lensDistortion.intensity), -1, 1);
    add(kLensDistortion, "scale", "Scale", K::Float, ME_ENV_OFFSET(lensDistortion.scale), 0.5f, 2);
    add(kFilmGrain, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(filmGrain.intensity), 0, 1);
    add(kFilmGrain, "response", "Response", K::Float, ME_ENV_OFFSET(filmGrain.response), 0, 1, "Less grain on bright pixels.");
    add(kFilmGrain, "size", "Size", K::Float, ME_ENV_OFFSET(filmGrain.size), 0.5f, 4);
    // ---- sky
    add(kSky, "type", "Sky Type", K::Enum, ME_ENV_OFFSET(sky.type), 0, 0, "None shows the camera's background color.",
        {"None", "Gradient", "Cubemap", "Physically Based"});
    add(kSky, "exposure", "Sky Exposure (EV)", K::Float, ME_ENV_OFFSET(sky.exposure), -10, 10, "Brightens or darkens the sky itself.");
    add(kSky, "ambientFromSky", "Ambient From Sky", K::Bool, ME_ENV_OFFSET(sky.ambientFromSky), 0, 0,
        "Ambient light and reflections come from the sky (else from the AmbientLight component).");
    add(kSky, "ambientIntensity", "Ambient Intensity", K::Float, ME_ENV_OFFSET(sky.ambientIntensity), 0, 4);
    add(kSky, "reflectionIntensity", "Reflection Intensity", K::Float, ME_ENV_OFFSET(sky.reflectionIntensity), 0, 4);
    add(kGradientSky, "top", "Top", K::Color, ME_ENV_OFFSET(gradientSky.top));
    add(kGradientSky, "middle", "Horizon", K::Color, ME_ENV_OFFSET(gradientSky.middle));
    add(kGradientSky, "bottom", "Bottom", K::Color, ME_ENV_OFFSET(gradientSky.bottom));
    add(kGradientSky, "diffusion", "Horizon Sharpness", K::Float, ME_ENV_OFFSET(gradientSky.diffusion), 0.1f, 10);
    add(kGradientSky, "intensity", "Intensity (nits)", K::Float, ME_ENV_OFFSET(gradientSky.intensity), 1, 100000, "Luminance of a color value of 1.", {}, true);
    add(kCubemapSky, "texture", "Panorama", K::Texture, ME_ENV_OFFSET(cubemapSky.texture), 0, 0, "An equirectangular (2:1) picture: .hdr keeps its real brightness, .png and .jpg end at white.");
    add(kCubemapSky, "rotation", "Rotation", K::Float, ME_ENV_OFFSET(cubemapSky.rotation), 0, 360);
    add(kCubemapSky, "intensity", "Intensity (nits)", K::Float, ME_ENV_OFFSET(cubemapSky.intensity), 1, 100000, "Luminance of a texel value of 1.", {}, true);
    add(kCubemapSky, "tint", "Tint", K::Color, ME_ENV_OFFSET(cubemapSky.tint));
    add(kPhysicalSky, "planetRadius", "Planet Radius (km)", K::Float, ME_ENV_OFFSET(physicalSky.planetRadius), 10, 20000, "", {}, true);
    add(kPhysicalSky, "atmosphereHeight", "Atmosphere Height (km)", K::Float, ME_ENV_OFFSET(physicalSky.atmosphereHeight), 1, 400);
    add(kPhysicalSky, "rayleighScattering", "Air Scattering (1/Mm)", K::Vec3, ME_ENV_OFFSET(physicalSky.rayleighScattering), 0, 100,
        "Rayleigh scattering of R, G, B: what makes the sky blue and sunsets red.");
    add(kPhysicalSky, "rayleighHeight", "Air Scale Height (km)", K::Float, ME_ENV_OFFSET(physicalSky.rayleighHeight), 0.5f, 30);
    add(kPhysicalSky, "mieScattering", "Aerosol Scattering (1/Mm)", K::Float, ME_ENV_OFFSET(physicalSky.mieScattering), 0, 100,
        "Mie scattering of dust and droplets: haze and the glow around the sun.", {}, true);
    add(kPhysicalSky, "mieAbsorption", "Aerosol Absorption (1/Mm)", K::Float, ME_ENV_OFFSET(physicalSky.mieAbsorption), 0, 100, "", {}, true);
    add(kPhysicalSky, "mieHeight", "Aerosol Scale Height (km)", K::Float, ME_ENV_OFFSET(physicalSky.mieHeight), 0.1f, 10);
    add(kPhysicalSky, "mieAnisotropy", "Aerosol Anisotropy", K::Float, ME_ENV_OFFSET(physicalSky.mieAnisotropy), 0, 0.99f, "Size of the glow around the sun (higher = tighter).");
    add(kPhysicalSky, "ozoneAbsorption", "Ozone Absorption (1/Mm)", K::Vec3, ME_ENV_OFFSET(physicalSky.ozoneAbsorption), 0, 10, "Gives twilight its blue.");
    add(kPhysicalSky, "groundAlbedo", "Ground Albedo", K::Color, ME_ENV_OFFSET(physicalSky.groundAlbedo), 0, 0, "Light the ground bounces back into the sky.");
    add(kPhysicalSky, "sunDiskSize", "Sun Disk Size (deg)", K::Float, ME_ENV_OFFSET(physicalSky.sunDiskSize), 0, 10);
    add(kPhysicalSky, "sunDiskIntensity", "Sun Disk Intensity", K::Float, ME_ENV_OFFSET(physicalSky.sunDiskIntensity), 0, 10);
    add(kPhysicalSky, "multiScattering", "Multiple Scattering", K::Float, ME_ENV_OFFSET(physicalSky.multiScattering), 0, 1);
    add(kPhysicalSky, "aerialPerspective", "Aerial Perspective", K::Float, ME_ENV_OFFSET(physicalSky.aerialPerspective), 0, 10,
        "How strongly the air hazes distant objects (1 = physical, 0 = off).");
    add(kPhysicalSky, "nightSky", "Night Sky", K::Color, ME_ENV_OFFSET(physicalSky.nightSky));
    add(kPhysicalSky, "nightSkyIntensity", "Night Sky Intensity", K::Float, ME_ENV_OFFSET(physicalSky.nightSkyIntensity), 0, 100);
    // ---- fog
    add(kFog, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(fog.enabled));
    add(kFog, "meanFreePath", "Attenuation Distance (m)", K::Float, ME_ENV_OFFSET(fog.meanFreePath), 1, 100000,
        "At base height, fog hides about 63% of what is this far away. Smaller = thicker.", {}, true);
    add(kFog, "baseHeight", "Base Height (m)", K::Float, ME_ENV_OFFSET(fog.baseHeight), -1000, 5000, "Full density below this height.");
    add(kFog, "maxHeight", "Maximum Height (m)", K::Float, ME_ENV_OFFSET(fog.maxHeight), -1000, 10000, "The density falls off above the base height and is about 37% at this height.");
    add(kFog, "maxDistance", "Max Fog Distance (m)", K::Float, ME_ENV_OFFSET(fog.maxDistance), 10, 100000, "", {}, true);
    add(kFog, "colorMode", "Color Mode", K::Enum, ME_ENV_OFFSET(fog.colorMode), 0, 0, "Sky Color: fog takes the sky's color (blends into the horizon).",
        {"Sky Color", "Constant"});
    add(kFog, "color", "Color", K::Color, ME_ENV_OFFSET(fog.color));
    add(kFog, "colorIntensity", "Color Intensity (nits)", K::Float, ME_ENV_OFFSET(fog.colorIntensity), 1, 100000, "", {}, true);
    add(kFog, "tint", "Tint", K::Color, ME_ENV_OFFSET(fog.tint));
    add(kFog, "volumetric", "Volumetric", K::Bool, ME_ENV_OFFSET(fog.volumetric), 0, 0,
        "Fog lit by the sun (with shadows: god rays) and by local lights, near the camera. Costs GPU time (Project Settings > Quality).");
    add(kFog, "albedo", "Albedo", K::Color, ME_ENV_OFFSET(fog.albedo), 0, 0, "Color of the light the fog scatters.");
    add(kFog, "anisotropy", "Anisotropy", K::Float, ME_ENV_OFFSET(fog.anisotropy), -1, 1, "Positive: brighter looking towards lights (halos, god rays).");
    add(kFog, "volumetricDistance", "Volumetric Distance (m)", K::Float, ME_ENV_OFFSET(fog.volumetricDistance), 10, 2000, "", {}, true);
    add(kFog, "sliceDistribution", "Slice Distribution", K::Float, ME_ENV_OFFSET(fog.sliceDistribution), 0, 1, "Higher = more detail near the camera.");
    add(kFog, "sunIntensity", "Sun Intensity", K::Float, ME_ENV_OFFSET(fog.sunIntensity), 0, 16);
    add(kFog, "lightsIntensity", "Local Lights Intensity", K::Float, ME_ENV_OFFSET(fog.lightsIntensity), 0, 16);
    add(kFog, "ambientIntensity", "Ambient Intensity", K::Float, ME_ENV_OFFSET(fog.ambientIntensity), 0, 16);
    add(kFog, "temporalBlend", "Temporal Blend", K::Float, ME_ENV_OFFSET(fog.temporalBlend), 0, 0.98f, "Reuses previous frames: smoother, may smear fast lights.");
    add(kFog, "noiseIntensity", "Noise", K::Float, ME_ENV_OFFSET(fog.noiseIntensity), 0, 1, "Patchy fog (volumetric only).");
    add(kFog, "noiseScale", "Noise Size (m)", K::Float, ME_ENV_OFFSET(fog.noiseScale), 1, 1000, "", {}, true);
    add(kFog, "wind", "Noise Wind (m/s)", K::Vec3, ME_ENV_OFFSET(fog.wind), -50, 50);
    // ---- clouds
    add(kClouds, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(clouds.enabled));
    add(kClouds, "coverage", "Coverage", K::Float, ME_ENV_OFFSET(clouds.coverage), 0, 1, "How much of the sky is cloudy (0.2-0.7 usual; 1 = nearly all of it).");
    add(kClouds, "density", "Density", K::Float, ME_ENV_OFFSET(clouds.density), 0, 2, "How opaque the clouds are (0.3-1 usual).");
    add(kClouds, "bottomAltitude", "Bottom Altitude (m)", K::Float, ME_ENV_OFFSET(clouds.bottomAltitude), 0, 10000,
        "Height of the clouds' flat bases above the ground (fair-weather cumulus ~600-2000 m).");
    add(kClouds, "thickness", "Thickness (m)", K::Float, ME_ENV_OFFSET(clouds.thickness), 100, 10000,
        "From the base to the highest tops (800-3000 m usual; more = towering storm clouds).");
    add(kClouds, "shapeScale", "Shape Scale", K::Float, ME_ENV_OFFSET(clouds.shapeScale), 0.1f, 5, "Bigger = smaller billows (0.5-2 usual).");
    add(kClouds, "erosion", "Erosion", K::Float, ME_ENV_OFFSET(clouds.erosion), 0, 1, "Detail eaten away at the edges (ragged, wispy rims).");
    add(kClouds, "erosionScale", "Erosion Scale", K::Float, ME_ENV_OFFSET(clouds.erosionScale), 0.1f, 5, "Size of that detail: bigger = finer.");
    add(kClouds, "windSpeed", "Wind Speed (km/h)", K::Float, ME_ENV_OFFSET(clouds.windSpeed), 0, 300);
    add(kClouds, "windDirection", "Wind Direction", K::Float, ME_ENV_OFFSET(clouds.windDirection), 0, 360);
    add(kClouds, "ambientDimmer", "Ambient Dimmer", K::Float, ME_ENV_OFFSET(clouds.ambientDimmer), 0, 2);
    add(kClouds, "sunDimmer", "Sun Dimmer", K::Float, ME_ENV_OFFSET(clouds.sunDimmer), 0, 2);
    add(kClouds, "powderEffect", "Powder Effect", K::Float, ME_ENV_OFFSET(clouds.powderEffect), 0, 1, "Darker edges on the side facing the sun.");
    add(kClouds, "shadows", "Shadows", K::Bool, ME_ENV_OFFSET(clouds.shadows), 0, 0, "Clouds darken the ground below them.");
    add(kClouds, "shadowOpacity", "Shadow Opacity", K::Float, ME_ENV_OFFSET(clouds.shadowOpacity), 0, 1);
    add(kClouds, "weatherMap", "Weather Map", K::Texture, ME_ENV_OFFSET(clouds.weatherMap), 0, 0,
        "Optional. Red = coverage, green = cloud type (0 flat .. 1 towering). Without one, coverage comes from noise.");
    add(kClouds, "weatherMapSize", "Weather Map Size (km)", K::Float, ME_ENV_OFFSET(clouds.weatherMapSize), 1, 500);
    add(kCloudLayer, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(cloudLayer.enabled));
    add(kCloudLayer, "opacity", "Opacity", K::Float, ME_ENV_OFFSET(cloudLayer.opacity), 0, 1);
    add(kCloudLayer, "altitude", "Altitude (m)", K::Float, ME_ENV_OFFSET(cloudLayer.altitude), 500, 20000);
    add(kCloudLayer, "scale", "Scale", K::Float, ME_ENV_OFFSET(cloudLayer.scale), 0.1f, 10);
    add(kCloudLayer, "coverage", "Coverage", K::Float, ME_ENV_OFFSET(cloudLayer.coverage), 0, 1);
    add(kCloudLayer, "windSpeed", "Wind Speed (km/h)", K::Float, ME_ENV_OFFSET(cloudLayer.windSpeed), 0, 300);
    add(kCloudLayer, "windDirection", "Wind Direction", K::Float, ME_ENV_OFFSET(cloudLayer.windDirection), 0, 360);
    add(kCloudLayer, "tint", "Tint", K::Color, ME_ENV_OFFSET(cloudLayer.tint));
    add(kCloudLayer, "texture", "Texture", K::Texture, ME_ENV_OFFSET(cloudLayer.texture), 0, 0, "Optional (red = density). Procedural when empty.");
    // ---- lens extras
    add(kDepthOfField, "mode", "Mode", K::Enum, ME_ENV_OFFSET(depthOfField.mode), 0, 0, "", {"Off", "Gaussian", "Bokeh"});
    add(kDepthOfField, "focus", "Focus", K::Enum, ME_ENV_OFFSET(depthOfField.focus), 0, 0,
        "At A Distance: Focus Distance, or the four ranges of Gaussian. Middle Of The Picture: on what is there, like a camera's autofocus; both modes then "
        "blur by Aperture and Focal Length.", {"At A Distance", "Middle Of The Picture"});
    add(kDepthOfField, "focusSpeed", "Focus Speed", K::Float, ME_ENV_OFFSET(depthOfField.focusSpeed), 0.5f, 30, "Middle Of The Picture: how fast the focus follows. 6: most of the way in a third of a second.");
    add(kDepthOfField, "focusDistance", "Focus Distance (m)", K::Float, ME_ENV_OFFSET(depthOfField.focusDistance), 0.1f, 1000, "", {}, true);
    add(kDepthOfField, "aperture", "Aperture (f/)", K::Float, ME_ENV_OFFSET(depthOfField.aperture), 1, 32, "A lens (Bokeh, or the focus in the middle): smaller = blurrier.");
    add(kDepthOfField, "focalLength", "Focal Length (mm)", K::Float, ME_ENV_OFFSET(depthOfField.focalLength), 10, 300);
    add(kDepthOfField, "nearStart", "Near Start (m)", K::Float, ME_ENV_OFFSET(depthOfField.nearStart), 0, 100);
    add(kDepthOfField, "nearEnd", "Near End (m)", K::Float, ME_ENV_OFFSET(depthOfField.nearEnd), 0, 100);
    add(kDepthOfField, "farStart", "Far Start (m)", K::Float, ME_ENV_OFFSET(depthOfField.farStart), 0, 1000);
    add(kDepthOfField, "farEnd", "Far End (m)", K::Float, ME_ENV_OFFSET(depthOfField.farEnd), 0, 2000);
    add(kDepthOfField, "maxRadius", "Max Blur (px)", K::Float, ME_ENV_OFFSET(depthOfField.maxRadius), 1, 32);
    add(kMotionBlur, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(motionBlur.intensity), 0, 1, "How much of a frame the shutter is open. A film camera: 0.5.");
    add(kMotionBlur, "frameRate", "Made For (FPS)", K::Float, ME_ENV_OFFSET(motionBlur.frameRate), 0, 120,
        "The blur of a film with this many frames a second, whatever the game's frame rate is. Lower = more blur. 0: the game's own (little is left at high rates).");
    add(kMotionBlur, "maxVelocity", "Max Blur (px)", K::Float, ME_ENV_OFFSET(motionBlur.maxVelocity), 1, 128);
    add(kAmbientOcclusion, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(ambientOcclusion.intensity), 0, 4, "0 = off.");
    add(kAmbientOcclusion, "radius", "Radius (m)", K::Float, ME_ENV_OFFSET(ambientOcclusion.radius), 0.05f, 10);
    add(kAmbientOcclusion, "directLightingStrength", "Direct Lighting Strength", K::Float, ME_ENV_OFFSET(ambientOcclusion.directLightingStrength), 0, 1);
    add(kAmbientOcclusion, "thickness", "Thickness", K::Float, ME_ENV_OFFSET(ambientOcclusion.thickness), 0, 1, "Higher = thin objects occlude less.");
    add(kSsr, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(ssr.enabled));
    add(kSsr, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(ssr.intensity), 0, 1);
    add(kSsr, "maxDistance", "Max Distance (m)", K::Float, ME_ENV_OFFSET(ssr.maxDistance), 1, 500);
    add(kSsr, "thickness", "Thickness (m)", K::Float, ME_ENV_OFFSET(ssr.thickness), 0.01f, 5);
    add(kSsr, "minSmoothness", "Min Smoothness", K::Float, ME_ENV_OFFSET(ssr.minSmoothness), 0, 1,
        "Surfaces at least this smooth get screen-space reflections (faded in over 0.15). Rougher surfaces get blurrier ones.");
    add(kGi, "method", "Method", K::Enum, ME_ENV_OFFSET(gi.method), 0, 0,
        "From the effects: the best one turned on of Live Light, Surface Cache GI and Screen Space GI. Baked: lightmaps, light probes and the sky "
        "alone. Screen Space: cheap, only light from what is on screen. Surface Cache: light from everywhere, calm, small shapes come from the "
        "screen. Ray Traced: experimental, follows small shapes and characters best, needs a graphics card with ray tracing.",
        {"From The Effects", "Baked Only", "Screen Space", "Surface Cache", "Ray Traced (Experimental)"});
    add(kSsgi, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(ssgi.enabled));
    add(kSsgi, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(ssgi.intensity), 0, 4);
    add(kSsgi, "radius", "Radius (m)", K::Float, ME_ENV_OFFSET(ssgi.radius), 0.25f, 20,
        "How far a pixel looks for surfaces that light or shade it. Larger: more distant bounces, more noise.");
    add(kSsgi, "thickness", "Thickness (m)", K::Float, ME_ENV_OFFSET(ssgi.thickness), 0.05f, 5,
        "How thick surfaces are assumed to be: light passes behind thinner objects (posts, trunks, characters).");
    add(kSsgi, "bounce", "Bounce", K::Float, ME_ENV_OFFSET(ssgi.bounce), 0, 1,
        "Light from the screen (and every further bounce through it). Below 1: less light piling up in closed bright rooms.");
    add(kSsgi, "fallbackIntensity", "Sky Intensity", K::Float, ME_ENV_OFFSET(ssgi.fallbackIntensity), 0, 2,
        "The sky / AmbientLight in the directions nothing on screen covers.");
    add(kSurfaceCache, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(surfaceCache.enabled));
    add(kSurfaceCache, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(surfaceCache.intensity), 0, 4);
    add(kSurfaceCache, "range", "Range (m)", K::Float, ME_ENV_OFFSET(surfaceCache.range), 5, 1000,
        "How far rays reach, and how far around the camera objects count. Smaller: less work in big maps.");
    add(kSurfaceCache, "bounce", "Bounce", K::Float, ME_ENV_OFFSET(surfaceCache.bounce), 0, 1,
        "Light surfaces give back, every bounce again. Below 1: less light piling up in closed bright rooms.");
    add(kSurfaceCache, "patchSize", "Patch Size (m)", K::Float, ME_ENV_OFFSET(surfaceCache.patchSize), 0.05f, 2,
        "The smallest patches, near the camera (larger ones farther away). Smaller: finer light, more to compute.");
    add(kSurfaceCache, "settleFrames", "Settle Frames", K::Float, ME_ENV_OFFSET(surfaceCache.settleFrames), 2, 256,
        "Frames a patch's light is averaged over. Fewer: follows changes faster; more: calmer.");
    add(kSurfaceCache, "smallDetail", "Small Detail", K::Float, ME_ENV_OFFSET(surfaceCache.smallDetail), 0, 1,
        "How much things smaller than a patch shade and color what is next to them, looked up on the screen.");
    add(kLiveLight, "enabled", "Enabled", K::Bool, ME_ENV_OFFSET(liveLight.enabled));
    add(kLiveLight, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(liveLight.intensity), 0, 4);
    add(kLiveLight, "range", "Range (m)", K::Float, ME_ENV_OFFSET(liveLight.range), 5, 1000,
        "How far rays reach, and how far around the camera objects count. Smaller: less work in big maps.");
    add(kLiveLight, "bounce", "Bounce", K::Float, ME_ENV_OFFSET(liveLight.bounce), 0, 1,
        "Light surfaces give back, every bounce again. Below 1: less light piling up in closed bright rooms.");
    add(kLiveLight, "placeSize", "Detail (m)", K::Float, ME_ENV_OFFSET(liveLight.placeSize), 0.05f, 2,
        "How fine the light of surfaces off the screen is kept near the camera (coarser farther away). Smaller: more to compute and to remember.");
    add(kLiveLight, "settleFrames", "Settle Frames", K::Float, ME_ENV_OFFSET(liveLight.settleFrames), 2, 256,
        "Frames the light off the screen is averaged over. Fewer: follows changes faster; more: calmer.");
    add(kLiveLight, "reflections", "Reflections", K::Bool, ME_ENV_OFFSET(liveLight.reflections), 0, 0,
        "Smooth surfaces reflect what is not on screen too.");
    add(kLiveLight, "minSmoothness", "Min Smoothness", K::Float, ME_ENV_OFFSET(liveLight.minSmoothness), 0, 1,
        "Surfaces at least this smooth get traced reflections (faded in over 0.15).");
    add(kLiveLight, "sunShadows", "Sun Shadows", K::Bool, ME_ENV_OFFSET(liveLight.sunShadows), 0, 0,
        "The sun's shadows with a ray per pixel: exact, softer with the distance. Grainy without TAA or an upscaler.");
    add(kLightShafts, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(lightShafts.intensity), 0, 4, "0 = off. 1: as strong as the haze below makes them.");
    add(kLightShafts, "tint", "Tint", K::Color, ME_ENV_OFFSET(lightShafts.tint), 0, 0, "Multiplied with the sun's color.");
    add(kLightShafts, "hazeDistance", "Haze Distance (m)", K::Float, ME_ENV_OFFSET(lightShafts.hazeDistance), 50, 20000,
        "How far one sees in the haze that makes the rays visible. Smaller: stronger rays.", {}, true);
    add(kLightShafts, "range", "Range (m)", K::Float, ME_ENV_OFFSET(lightShafts.range), 5, 2000,
        "How much of the air in front of things counts. Smaller: near objects and far ones get the same rays.", {}, true);
    add(kLightShafts, "anisotropy", "Anisotropy", K::Float, ME_ENV_OFFSET(lightShafts.anisotropy), 0, 0.95f, "Higher: stronger close to the sun, weaker away from it.");
    add(kLightShafts, "length", "Length", K::Float, ME_ENV_OFFSET(lightShafts.length), 0.05f, 1, "How far shadows reach, as a part of the way to the sun.");
    add(kLensFlare, "intensity", "Intensity", K::Float, ME_ENV_OFFSET(lensFlare.intensity), 0, 10, "0 = off. 1: as bright as the lens makes them.");
    add(kLensFlare, "look", "Look", K::LensFlare, ME_ENV_OFFSET(lensFlare.look), 0, 0, "A Lens Flare asset (Create > Lens Flare). None: a real 50 mm photo lens.");
    add(kLensFlare, "sun", "Sun", K::Float, ME_ENV_OFFSET(lensFlare.sun), 0, 4, "Multiplies the flares of directional lights.");
    add(kLensFlare, "lamps", "Lamps", K::Float, ME_ENV_OFFSET(lensFlare.lamps), 0, 100, "Multiplies the flares of point, spot and area lights.", {}, true);
    add(kLensFlare, "lights", "Lights", K::Enum, ME_ENV_OFFSET(lensFlare.lights), 0, 0,
        "Which lights show a flare. A Lens Flare component on a light decides for that light, and a light whose own Lens Flare is off never shows one.", {"All", "With Component"});
    add(kLensFlare, "scale", "Scale", K::Float, ME_ENV_OFFSET(lensFlare.scale), 0.1f, 4, "Size of the elements.");
    add(kLensFlare, "maxLights", "Max Lights", K::Int, ME_ENV_OFFSET(lensFlare.maxLights), 0, 0, "The brightest lights in view get one; the last ones fade.");
    add(kLensFlare, "reach", "Reach", K::Float, ME_ENV_OFFSET(lensFlare.reach), 0, 1, "Lights outside the picture up to this far (in heights of the picture) still count, fading out.");
    add(kWind, "speed", "Speed (km/h)", K::Float, ME_ENV_OFFSET(wind.speed), 0, 100);
    add(kWind, "direction", "Direction", K::Float, ME_ENV_OFFSET(wind.direction), 0, 360, "Where it blows to: 0 = +X, 90 = +Z.");
    add(kWind, "gusts", "Gusts", K::Float, ME_ENV_OFFSET(wind.gusts), 0, 1, "How much stronger and weaker it gets.");
    add(kWind, "gustSize", "Gust Size (m)", K::Float, ME_ENV_OFFSET(wind.gustSize), 5, 300);
    return p;
}

}  // namespace

const std::vector<EnvironmentEffect>& environmentEffects() { return kEffects; }

const std::vector<EnvironmentParam>& environmentParams() {
    static const std::vector<EnvironmentParam> params = makeParams();
    return params;
}

int findEnvironmentEffect(std::string_view id) {
    for (size_t i = 0; i < kEffects.size(); ++i)
        if (id == kEffects[i].id) return static_cast<int>(i);
    return -1;
}

bool isRetiredEnvironmentEffect(std::string_view id) {
    // "globalIllumination": the probe-based global illumination (removed; docs/design/shadows-gi.md §9)
    return id == "globalIllumination";
}

int findEnvironmentParam(std::string_view effect, std::string_view param) {
    const int e = findEnvironmentEffect(effect);
    if (e < 0) return -1;
    const auto& params = environmentParams();
    for (size_t i = 0; i < params.size(); ++i)
        if (params[i].effect == e && param == params[i].id) return static_cast<int>(i);
    return -1;
}

int findEnvironmentParam(std::string_view dotted) {
    const size_t dot = dotted.find('.');
    if (dot == std::string_view::npos) return -1;
    return findEnvironmentParam(dotted.substr(0, dot), dotted.substr(dot + 1));
}

size_t environmentParamSize(EnvParamKind kind) {
    switch (kind) {
        case K::Float:
        case K::Int:
        case K::Bool:
        case K::Enum: return 4;
        case K::Vec2: return 8;
        case K::Texture:
        case K::LensFlare: return 8;
        default: return 16;
    }
}

// ============================================================================ values

EnvValue getEnvironmentValue(const EnvironmentSettings& s, const EnvironmentParam& p) {
    EnvValue v;
    const auto* base = reinterpret_cast<const uint8_t*>(&s) + p.offset;
    switch (p.kind) {
        case K::Float: std::memcpy(v.f.data(), base, 4); break;
        case K::Int:
        case K::Bool:
        case K::Enum: std::memcpy(&v.i, base, 4); break;
        case K::Vec2: std::memcpy(v.f.data(), base, 8); break;
        case K::Texture:
        case K::LensFlare: std::memcpy(&v.asset, base, 8); break;
        default: std::memcpy(v.f.data(), base, 16); break;
    }
    return v;
}

void setEnvironmentValue(EnvironmentSettings& s, const EnvironmentParam& p, const EnvValue& v) {
    auto* base = reinterpret_cast<uint8_t*>(&s) + p.offset;
    switch (p.kind) {
        case K::Float: std::memcpy(base, v.f.data(), 4); break;
        case K::Int:
        case K::Bool:
        case K::Enum: std::memcpy(base, &v.i, 4); break;
        case K::Vec2: std::memcpy(base, v.f.data(), 8); break;
        case K::Texture:
        case K::LensFlare: std::memcpy(base, &v.asset, 8); break;
        default: std::memcpy(base, v.f.data(), 16); break;
    }
}

json environmentValueToJson(const EnvironmentParam& p, const EnvValue& v) {
    switch (p.kind) {
        case K::Float: return v.f[0];
        case K::Int: return v.i;
        case K::Bool: return v.i != 0;
        case K::Enum: return v.i >= 0 && static_cast<size_t>(v.i) < p.options.size() ? json(p.options[static_cast<size_t>(v.i)]) : json(v.i);
        case K::Vec2: return json::array({v.f[0], v.f[1]});
        case K::Color:
        case K::HdrColor:
        case K::Vec3: return json::array({v.f[0], v.f[1], v.f[2]});
        case K::Trackball: return json::array({v.f[0], v.f[1], v.f[2], v.f[3]});
        case K::Texture:
        case K::LensFlare: return AssetDatabase::idToString(v.asset);
    }
    return nullptr;
}

bool environmentValueFromJson(const EnvironmentParam& p, const json& j, EnvValue& out) {
    auto floats = [&](size_t n) {
        if (!j.is_array() || j.size() < n) return false;
        for (size_t i = 0; i < n; ++i) {
            if (!j[i].is_number()) return false;
            out.f[i] = j[i].get<float>();
        }
        if (j.size() >= 4 && j[3].is_number()) out.f[3] = j[3].get<float>();
        return true;
    };
    switch (p.kind) {
        case K::Float:
            if (!j.is_number()) return false;
            out.f[0] = j.get<float>();
            return true;
        case K::Int:
            if (!j.is_number()) return false;
            out.i = j.get<int32_t>();
            return true;
        case K::Bool:
            if (j.is_boolean()) out.i = j.get<bool>() ? 1 : 0;
            else if (j.is_number()) out.i = j.get<int32_t>() != 0 ? 1 : 0;
            else return false;
            return true;
        case K::Enum:
            if (j.is_number()) {
                out.i = j.get<int32_t>();
                return true;
            }
            if (j.is_string()) {
                const std::string name = j.get<std::string>();
                for (size_t i = 0; i < p.options.size(); ++i)
                    if (name == p.options[i]) {
                        out.i = static_cast<int32_t>(i);
                        return true;
                    }
            }
            return false;
        case K::Vec2: return floats(2);
        case K::Color:
        case K::HdrColor:
        case K::Vec3:
            out.f[3] = 1.0f;
            return floats(3);
        case K::Trackball: return floats(4);
        case K::Texture:
        case K::LensFlare:
            if (j.is_string()) {
                out.asset = AssetDatabase::idFromString(j.get<std::string>());
                return true;
            }
            if (j.is_number_unsigned()) {
                out.asset = j.get<uint64_t>();
                return true;
            }
            return false;
    }
    return false;
}

// ============================================================================ profiles

bool VolumeProfile::has(uint16_t param) const { return find(param) != nullptr; }

const VolumeProfile::Override* VolumeProfile::find(uint16_t param) const {
    auto it = std::lower_bound(overrides.begin(), overrides.end(), param, [](const Override& o, uint16_t p) { return o.param < p; });
    return it != overrides.end() && it->param == param ? &*it : nullptr;
}

void VolumeProfile::set(uint16_t param, const EnvValue& value) {
    auto it = std::lower_bound(overrides.begin(), overrides.end(), param, [](const Override& o, uint16_t p) { return o.param < p; });
    if (it != overrides.end() && it->param == param) it->value = value;
    else overrides.insert(it, Override{param, value});
}

void VolumeProfile::clear(uint16_t param) {
    std::erase_if(overrides, [&](const Override& o) { return o.param == param; });
}

bool VolumeProfile::effectActive(uint16_t effect) const {
    return std::find(inactiveEffects.begin(), inactiveEffects.end(), effect) == inactiveEffects.end();
}

void VolumeProfile::setEffectActive(uint16_t effect, bool active) {
    std::erase(inactiveEffects, effect);
    if (!active) inactiveEffects.push_back(effect);
}

bool VolumeProfile::hasEffect(uint16_t effect) const {
    const auto& params = environmentParams();
    for (const Override& o : overrides)
        if (params[o.param].effect == effect) return true;
    return false;
}

void VolumeProfile::removeEffect(uint16_t effect) {
    const auto& params = environmentParams();
    std::erase_if(overrides, [&](const Override& o) { return params[o.param].effect == effect; });
    std::erase(inactiveEffects, effect);
}

void VolumeProfile::read(const json& j, std::vector<std::string>* warnings) {
    overrides.clear();
    inactiveEffects.clear();
    if (!j.is_object()) return;
    auto it = j.find("effects");
    if (it == j.end() || !it->is_object()) return;
    for (const auto& [effectId, values] : it->items()) {
        const int effect = findEnvironmentEffect(effectId);
        if (effect < 0) {
            // effects the engine no longer has are dropped silently (gone from the file when it is saved)
            if (warnings && !isRetiredEnvironmentEffect(effectId)) warnings->push_back("unknown effect " + effectId);
            continue;
        }
        if (!values.is_object()) continue;
        for (const auto& [paramId, value] : values.items()) {
            if (paramId == "active") {
                if (value.is_boolean() && !value.get<bool>()) inactiveEffects.push_back(static_cast<uint16_t>(effect));
                continue;
            }
            const int param = findEnvironmentParam(effectId, paramId);
            if (param < 0) {
                if (warnings) warnings->push_back("unknown parameter " + effectId + "." + paramId);
                continue;
            }
            EnvValue v = getEnvironmentValue(EnvironmentSettings{}, environmentParams()[static_cast<size_t>(param)]);
            if (!environmentValueFromJson(environmentParams()[static_cast<size_t>(param)], value, v)) {
                if (warnings) warnings->push_back("bad value for " + effectId + "." + paramId);
                continue;
            }
            set(static_cast<uint16_t>(param), v);
        }
    }
}

json VolumeProfile::write() const {
    json effects = json::object();
    const auto& params = environmentParams();
    for (const Override& o : overrides) {
        const EnvironmentParam& p = params[o.param];
        effects[kEffects[p.effect].id][p.id] = environmentValueToJson(p, o.value);
    }
    for (uint16_t e : inactiveEffects) effects[kEffects[e].id]["active"] = false;
    return json{{"version", 1}, {"effects", std::move(effects)}};
}

bool readVolumeProfile(const std::filesystem::path& path, VolumeProfile& out, std::string* error) {
    vfs::IStream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    try {
        const json j = json::parse(in);
        std::vector<std::string> warnings;
        out.read(j, &warnings);
        for (const std::string& w : warnings) logWarn("{}: {}", path.filename().string(), w);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = path.string() + ": " + e.what();
        return false;
    }
}

bool writeVolumeProfile(const std::filesystem::path& path, const VolumeProfile& profile, std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    out << profile.write().dump(2) << "\n";
    return static_cast<bool>(out);
}

// ============================================================================ blending

void applyVolumeProfile(EnvironmentSettings& s, const VolumeProfile& profile, float t) {
    if (t <= 0.0f) return;
    t = std::min(t, 1.0f);
    const auto& params = environmentParams();
    for (const VolumeProfile::Override& o : profile.overrides) {
        const EnvironmentParam& p = params[o.param];
        if (!profile.effectActive(p.effect)) continue;
        if (t >= 1.0f) {
            setEnvironmentValue(s, p, o.value);
            continue;
        }
        EnvValue v = getEnvironmentValue(s, p);
        switch (p.kind) {
            case K::Float: v.f[0] += (o.value.f[0] - v.f[0]) * t; break;
            case K::Vec2:
                for (int i = 0; i < 2; ++i) v.f[i] += (o.value.f[i] - v.f[i]) * t;
                break;
            case K::Color:
            case K::HdrColor:
            case K::Trackball:
            case K::Vec3:
                for (int i = 0; i < 4; ++i) v.f[i] += (o.value.f[i] - v.f[i]) * t;
                break;
            default: v = o.value; break;  // switches, enums, textures: as soon as the volume counts at all
        }
        setEnvironmentValue(s, p, v);
    }
}

// ============================================================================ cache

struct VolumeProfileCache::Entry {
    uint64_t id = 0;
    VolumeProfile profile;  // the asset + runtime overrides
    std::vector<VolumeProfile::Override> runtime;
    uint64_t seen = 0;      // AssetRef::version() `profile` was made from
    bool valid = false;
};

VolumeProfileCache& VolumeProfileCache::instance() {
    static VolumeProfileCache cache;
    return cache;
}

namespace {
std::mutex g_profileMutex;
}

VolumeProfileCache::Entry* VolumeProfileCache::entry(uint64_t assetId, bool load) {
    for (auto& e : entries_)
        if (e->id == assetId) return e.get();
    if (!load) return nullptr;
    entries_.push_back(std::make_unique<Entry>());
    entries_.back()->id = assetId;
    return entries_.back().get();
}

// The file is the AssetManager's (read at first use, again when it changes: pollChanges()); what is kept here
// is the profile with the runtime overrides on top, made again when the asset has a new version.
const VolumeProfile* VolumeProfileCache::get(uint64_t assetId) {
    if (assetId == 0) return nullptr;
    registerRenderingAssetLoaders();
    const AssetRef<VolumeProfile> ref = AssetManager::instance().loadNow<VolumeProfile>(assetId);
    std::lock_guard lock(g_profileMutex);
    Entry* e = entry(assetId, true);
    const uint64_t version = ref.version();
    if (e->valid && e->seen == version) return &e->profile;
    const bool changed = e->seen != version;
    e->seen = version;
    const std::shared_ptr<const VolumeProfile> file = ref.get();
    if (!file) {
        e->valid = false;
        return nullptr;
    }
    e->profile = *file;
    for (const auto& o : e->runtime) e->profile.set(o.param, o.value);
    e->valid = true;
    if (changed) ++version_;
    return &e->profile;
}

void VolumeProfileCache::invalidate(uint64_t assetId) {
    registerRenderingAssetLoaders();
    AssetManager::instance().invalidate<VolumeProfile>(assetId);
}

void VolumeProfileCache::put(uint64_t assetId, const VolumeProfile& profile) {
    registerRenderingAssetLoaders();
    AssetManager::instance().put<VolumeProfile>(assetId, std::make_shared<VolumeProfile>(profile));
    std::lock_guard lock(g_profileMutex);
    ++version_;
}

void VolumeProfileCache::clear() {
    AssetManager::instance().invalidateAll<VolumeProfile>(true);
    std::lock_guard lock(g_profileMutex);
    entries_.clear();
    ++version_;
}

bool VolumeProfileCache::setRuntime(uint64_t assetId, int param, const EnvValue& value) {
    if (param < 0 || static_cast<size_t>(param) >= environmentParams().size()) return false;
    std::lock_guard lock(g_profileMutex);
    Entry* e = entry(assetId, true);
    const auto p = static_cast<uint16_t>(param);
    std::erase_if(e->runtime, [&](const VolumeProfile::Override& o) { return o.param == p; });
    e->runtime.push_back({p, value});
    if (e->valid) e->profile.set(p, value);
    ++version_;
    return true;
}

void VolumeProfileCache::clearRuntime(uint64_t assetId) {
    std::lock_guard lock(g_profileMutex);
    if (Entry* e = entry(assetId, false)) {
        e->runtime.clear();
        e->seen = 0;  // made again from the asset at the next get()
        e->valid = false;
        ++version_;
    }
}

}  // namespace me
