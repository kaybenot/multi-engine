#pragma once
// What a lens makes of a bright light (docs/design/lens-flares.md): the parts of a flare, drawn along the line from the
// light through the middle of the picture. A .lensflare asset (JSON) holds one look; the Lens Flare effect of volumes and
// the LensFlare component point at it. The engine's own looks are worked out from how real lenses are built.
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me {

enum class LensFlareShape : int32_t {
    Ghost = 0,      // a picture of the aperture: a polygon with as many sides as the look has blades
    Ring = 1,       // a thin circle (a halo)
    Glow = 2,       // light that falls off from the middle
    Starburst = 3,  // rays from the edges of the blades
    Streak = 4,     // a line across, as anamorphic lenses draw it
    Texture = 5,
};

struct LensFlareElement {
    std::string name;
    int32_t shape = 0;                 // LensFlareShape
    bool enabled = true;
    float position = 0.0f;             // 0: on the light, 1: the middle of the picture, 2: as far on the other side; negative: behind the light
    float size = 0.1f;                 // radius, in heights of the picture
    float stretch = 1.0f;              // times the width (anamorphic lenses: below 1 for ghosts)
    float rotation = 0.0f;             // degrees
    bool turnsWithLine = false;        // turned along the line from the light to the middle
    float intensity = 0.001f;          // luminance (nits) per lux of the light that reaches the lens
    std::array<float, 4> color{1, 1, 1, 1};  // linear, multiplied with the light's color
    float softness = 0.1f;             // 0..1: how much of the size its edge takes (Ring, Starburst, Streak: how wide the line is; Glow: how wide the core)
    float hollow = 0.0f;               // 0..1 (Ghost): 0 filled evenly, 1 only the rim
    float colorPosition = 0.0f;        // how much farther along the line red lies than blue
    float colorSize = 0.0f;            // how much bigger red is than blue, as a part of the size
    float clipPosition = 0.0f;         // (Ghost) the front lens cuts it with a circle: where that lies on the line ...
    float clipSize = 0.0f;             // ... and its radius in heights of the picture. 0: not cut
    uint64_t texture = 0;              // Texture: an asset, black where it shows nothing
};

struct LensFlareLook {
    int32_t blades = 7;                // of the aperture; below 3: a circle
    float bladeRoundness = 0.2f;       // 0 straight edges .. 1 a circle
    float bladeRotation = 10.0f;       // degrees
    std::vector<LensFlareElement> elements;

    void read(const nlohmann::json& j, std::vector<std::string>* warnings = nullptr);
    nlohmann::json write() const;
};

const char* lensFlareShapeName(int32_t shape);

bool readLensFlare(const std::filesystem::path& path, LensFlareLook& out, std::string* error = nullptr);
bool writeLensFlare(const std::filesystem::path& path, const LensFlareLook& look, std::string* error = nullptr);

// ---- looks from real lenses
// One surface of a lens, front to back.
struct LensSurface {
    float radius = 0.0f;     // mm, positive: its middle of curvature is behind it; 0: flat
    float thickness = 0.0f;  // mm to the next surface
    float index = 1.0f;      // refractive index behind it (587.6 nm); 1: air
    float abbe = 0.0f;       // how little the index depends on the color
    float coating = 0.0f;    // the wavelength (micrometers) its coating reflects least; 0: none
};
struct LensDesign {
    std::vector<LensSurface> surfaces;  // the aperture is one of them (radius 0, index 1); the last one's thickness is worked out (focus on far away)
    uint32_t aperture = 0;              // which one
    float frontRadius = 10.0f;          // mm: the front lens, which cuts ghosts
    float fNumber = 5.6f;
    float pictureHeight = 24.0f;        // mm on the film or sensor
};
/// The ghosts of a lens, brightest first: light reflected by two of its surfaces, followed with the matrices of paraxial
/// optics (Lee and Eisemann 2013, "Practical Real-Time Lens-Flare Rendering"), for red, green and blue apart.
std::vector<LensFlareElement> lensGhosts(const LensDesign& design, size_t most = 16);
/// Its focal length in mm (0: it does not gather light).
float lensFocalLength(const LensDesign& design);

struct LensFlarePreset {
    const char* id;     // "photo"
    const char* label;  // "Photo Lens"
    LensFlareLook look;
};
/// The engine's looks; the first is what the Lens Flare effect shows without an asset.
const std::vector<LensFlarePreset>& lensFlarePresets();

/// A look by asset id, 0 or an asset that cannot be read: the engine's own. Null while the asset is being loaded.
std::shared_ptr<const LensFlareLook> lensFlareLook(uint64_t asset);

}  // namespace me
