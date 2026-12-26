#include "me/rendering/LensFlare.h"

#include <algorithm>
#include <cmath>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/rendering/RenderingAssets.h"

namespace me {
using nlohmann::json;

namespace {

constexpr const char* kShapes[] = {"Ghost", "Ring", "Glow", "Starburst", "Streak", "Texture"};
constexpr int32_t kShapeCount = 6;

void get(const json& j, const char* key, float& out) {
    if (const auto it = j.find(key); it != j.end() && it->is_number()) out = it->get<float>();
}
void get(const json& j, const char* key, bool& out) {
    if (const auto it = j.find(key); it != j.end() && it->is_boolean()) out = it->get<bool>();
}

}  // namespace

const char* lensFlareShapeName(int32_t shape) { return kShapes[std::clamp(shape, 0, kShapeCount - 1)]; }

// ================================================================================== the file

void LensFlareLook::read(const json& j, std::vector<std::string>* warnings) {
    *this = LensFlareLook{};
    if (!j.is_object()) return;
    if (const auto it = j.find("blades"); it != j.end() && it->is_number()) blades = it->get<int32_t>();
    get(j, "bladeRoundness", bladeRoundness);
    get(j, "bladeRotation", bladeRotation);
    const auto list = j.find("elements");
    if (list == j.end() || !list->is_array()) return;
    for (const json& entry : *list) {
        if (!entry.is_object()) continue;
        LensFlareElement e;
        if (const auto it = entry.find("name"); it != entry.end() && it->is_string()) e.name = it->get<std::string>();
        if (const auto it = entry.find("shape"); it != entry.end() && it->is_string()) {
            const std::string shape = it->get<std::string>();
            const auto known = std::find(std::begin(kShapes), std::end(kShapes), shape);
            if (known == std::end(kShapes)) {
                if (warnings) warnings->push_back("unknown shape " + shape);
                continue;
            }
            e.shape = static_cast<int32_t>(known - std::begin(kShapes));
        }
        get(entry, "enabled", e.enabled);
        get(entry, "position", e.position);
        get(entry, "size", e.size);
        get(entry, "stretch", e.stretch);
        get(entry, "rotation", e.rotation);
        get(entry, "turnsWithLine", e.turnsWithLine);
        get(entry, "intensity", e.intensity);
        if (const auto it = entry.find("color"); it != entry.end() && it->is_array())
            for (size_t i = 0; i < 3 && i < it->size(); ++i)
                if ((*it)[i].is_number()) e.color[i] = (*it)[i].get<float>();
        get(entry, "softness", e.softness);
        get(entry, "hollow", e.hollow);
        get(entry, "colorPosition", e.colorPosition);
        get(entry, "colorSize", e.colorSize);
        get(entry, "clipPosition", e.clipPosition);
        get(entry, "clipSize", e.clipSize);
        if (const auto it = entry.find("texture"); it != entry.end() && it->is_string()) e.texture = AssetDatabase::idFromString(it->get<std::string>());
        elements.push_back(std::move(e));
    }
}

json LensFlareLook::write() const {
    json list = json::array();
    const LensFlareElement plain;
    for (const LensFlareElement& e : elements) {
        json entry = {{"shape", lensFlareShapeName(e.shape)}, {"position", e.position}, {"size", e.size}, {"intensity", e.intensity},
                      {"color", {e.color[0], e.color[1], e.color[2]}}, {"softness", e.softness}};
        if (!e.name.empty()) entry["name"] = e.name;
        if (!e.enabled) entry["enabled"] = false;
        if (e.turnsWithLine) entry["turnsWithLine"] = true;
        if (e.stretch != plain.stretch) entry["stretch"] = e.stretch;
        if (e.rotation != plain.rotation) entry["rotation"] = e.rotation;
        if (e.hollow != plain.hollow) entry["hollow"] = e.hollow;
        if (e.colorPosition != plain.colorPosition) entry["colorPosition"] = e.colorPosition;
        if (e.colorSize != plain.colorSize) entry["colorSize"] = e.colorSize;
        if (e.clipPosition != plain.clipPosition) entry["clipPosition"] = e.clipPosition;
        if (e.clipSize != plain.clipSize) entry["clipSize"] = e.clipSize;
        if (e.texture) entry["texture"] = AssetDatabase::idToString(e.texture);
        list.push_back(std::move(entry));
    }
    return json{{"version", 1}, {"blades", blades}, {"bladeRoundness", bladeRoundness}, {"bladeRotation", bladeRotation}, {"elements", std::move(list)}};
}

bool readLensFlare(const std::filesystem::path& path, LensFlareLook& out, std::string* error) {
    vfs::IStream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    try {
        std::vector<std::string> warnings;
        out.read(json::parse(in), &warnings);
        for (const std::string& w : warnings) logWarn("{}: {}", path.filename().string(), w);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = path.string() + ": " + e.what();
        return false;
    }
}

bool writeLensFlare(const std::filesystem::path& path, const LensFlareLook& look, std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (out) out << look.write().dump(2) << "\n";
    if (out) return true;
    if (error) *error = "cannot write " + path.string();
    return false;
}

// ================================================================================== lenses

namespace {

constexpr double kPi = 3.14159265358979323846;

// A ray as (height, angle), moved by 2 x 2 matrices.
struct Matrix {
    double a = 1, b = 0, c = 0, d = 1;  // height = a h + b angle, angle = c h + d angle
};
Matrix after(const Matrix& second, const Matrix& first) {
    return {second.a * first.a + second.b * first.c, second.a * first.b + second.b * first.d, second.c * first.a + second.d * first.c,
            second.c * first.b + second.d * first.d};
}

// The refractive index at a wavelength (micrometers): Cauchy's formula through the index and the Abbe number.
double indexAt(const LensSurface& s, double wavelength) {
    if (s.index <= 1.0f || s.abbe <= 0.0f) return std::max(s.index, 1.0f);
    const double b = (s.index - 1.0) / s.abbe / (1.0 / (0.4861 * 0.4861) - 1.0 / (0.6563 * 0.6563));
    return s.index - b / (0.5876 * 0.5876) + b / (wavelength * wavelength);
}

// A lens seen by light of one color.
struct Lens {
    const LensDesign& design;
    std::vector<double> index;      // in front of surface i
    std::vector<double> thickness;  // behind surface i
    double wavelength;

    Lens(const LensDesign& d, double w) : design(d), wavelength(w) {
        index.push_back(1.0);
        for (const LensSurface& s : d.surfaces) {
            index.push_back(indexAt(s, w));
            thickness.push_back(s.thickness);
        }
    }
    static Matrix move(double distance) { return {1, distance, 0, 1}; }
    Matrix refract(size_t i, bool forward = true) const {
        const double from = index[forward ? i : i + 1], to = index[forward ? i + 1 : i];
        const double r = forward ? design.surfaces[i].radius : -design.surfaces[i].radius;
        return {1, 0, r == 0.0 ? 0.0 : (from - to) / (to * r), from / to};
    }
    Matrix reflect(size_t i, bool forward) const {
        const double r = forward ? design.surfaces[i].radius : -design.surfaces[i].radius;
        return {1, 0, r == 0.0 ? 0.0 : 2.0 / r, 1};
    }
    // From in front of surface `from` to in front of surface `to` (to = how many there are: onto the film).
    Matrix through(size_t from, size_t to) const {
        Matrix m;
        for (size_t i = from; i < to; ++i) m = after(move(thickness[i]), after(refract(i), m));
        return m;
    }
    // The part of the light surface i reflects: Fresnel's, less what a coating of a quarter of its wavelength takes away.
    double reflectance(size_t i) const {
        const double from = index[i], to = index[i + 1];
        const double bare = (from - to) / (from + to);
        if (design.surfaces[i].coating <= 0.0f || (from > 1.0 && to > 1.0)) return bare * bare;
        const double film = std::max(std::sqrt(from * to), 1.38);  // (magnesium fluoride: no usual coating has less)
        const double r1 = (from - film) / (from + film), r2 = (film - to) / (film + to);
        const double both = 2.0 * r1 * r2 * std::cos(kPi * design.surfaces[i].coating / wavelength);
        return (r1 * r1 + r2 * r2 + both) / (1.0 + r1 * r1 * r2 * r2 + both);
    }
};

bool usable(const LensDesign& d) { return d.surfaces.size() >= 2 && d.aperture < d.surfaces.size() && d.fNumber > 0.0f && d.pictureHeight > 0.0f; }

// The design with its film where light from far away meets (for green light).
LensDesign focused(const LensDesign& design) {
    LensDesign d = design;
    d.surfaces.back().thickness = 0.0f;
    const Matrix m = Lens(d, 0.55).through(0, d.surfaces.size());
    if (std::abs(m.c) > 1e-9) d.surfaces.back().thickness = static_cast<float>(-m.a / m.c);
    return d;
}

}  // namespace

float lensFocalLength(const LensDesign& design) {
    if (!usable(design)) return 0.0f;
    const double c = Lens(design, 0.55).through(0, design.surfaces.size()).c;
    return c < -1e-9 ? static_cast<float>(-1.0 / c) : 0.0f;
}

std::vector<LensFlareElement> lensGhosts(const LensDesign& design, size_t most) {
    std::vector<LensFlareElement> out;
    const double f = lensFocalLength(design);
    if (f <= 0.0) return out;
    const LensDesign d = focused(design);
    const size_t count = d.surfaces.size(), stop = d.aperture;
    const Lens lenses[3] = {{d, 0.610}, {d, 0.550}, {d, 0.465}};
    const double pupil = f / (2.0 * d.fNumber);                            // mm: the light that passes, in front of the lens
    const double aperture = std::abs(lenses[1].through(0, stop).a) * pupil;  // mm: the opening itself
    const double height = d.pictureHeight;
    struct Color {
        double position, clip, size, clipSize, intensity;
    };
    for (size_t near = 0; near < count; ++near)
        for (size_t far = near + 1; far < count; ++far) {
            // (light that crosses the aperture three times is mostly stopped by it)
            if (near == stop || far == stop || (near < stop) != (far < stop)) continue;
            Color c[3];
            bool good = true;
            for (int k = 0; k < 3 && good; ++k) {
                const Lens& lens = lenses[k];
                // to the far surface, back to the near one, and on again
                Matrix m = after(lens.reflect(far, true), lens.through(0, far));
                for (size_t i = far - 1; i > near; --i) m = after(lens.refract(i, false), after(Lens::move(lens.thickness[i]), m));
                m = after(lens.reflect(near, false), after(Lens::move(lens.thickness[near]), m));
                m = after(Lens::move(lens.thickness[near]), m);  // in front of surface near + 1
                const Matrix toStop = far < stop ? after(lens.through(near + 1, stop), m) : lens.through(0, stop);
                const Matrix toFilm = far < stop ? after(lens.through(stop, count), toStop) : after(lens.through(near + 1, count), m);
                if (std::abs(toStop.a) < 1e-6 || std::abs(toFilm.a) < 1e-6) {
                    good = false;
                    break;
                }
                // where light through the middle of the opening and of the front lens lands, per angle of the light; the light's
                // own picture is at f, the middle of the film at 0
                const double middle = toFilm.b - toFilm.a * toStop.b / toStop.a;
                c[k].position = 1.0 - middle / f;
                c[k].clip = 1.0 - toFilm.b / f;
                c[k].size = std::abs(toFilm.a / toStop.a) * aperture / height;
                c[k].clipSize = std::abs(toFilm.a) * d.frontRadius / height;
                // the light on the film spread over the ghost, as the luminance that would light the film as much
                c[k].intensity = lens.reflectance(near) * lens.reflectance(far) * f * f / (kPi * toFilm.a * toFilm.a * pupil * pupil);
            }
            if (!good || c[1].size > 1.5) continue;  // (a veil over the whole picture)
            LensFlareElement e;
            e.name = "Ghost " + std::to_string(near + 1) + "-" + std::to_string(far + 1);
            e.position = static_cast<float>(c[1].position);
            e.size = static_cast<float>(c[1].size);
            const double brightest = std::max({c[0].intensity, c[1].intensity, c[2].intensity});
            e.intensity = static_cast<float>(brightest);
            for (int k = 0; k < 3; ++k) e.color[static_cast<size_t>(k)] = static_cast<float>(c[k].intensity / brightest);
            e.colorPosition = static_cast<float>(c[0].position - c[2].position);
            e.colorSize = static_cast<float>((c[0].size - c[2].size) / c[1].size);
            e.clipPosition = static_cast<float>(c[1].clip);
            e.clipSize = static_cast<float>(c[1].clipSize);
            e.softness = 0.06f;
            e.hollow = 0.25f;
            out.push_back(std::move(e));
        }
    std::stable_sort(out.begin(), out.end(), [](const LensFlareElement& a, const LensFlareElement& b) { return a.intensity > b.intensity; });
    if (out.size() > most) out.resize(most);
    return out;
}

// ================================================================================== the engine's looks

namespace {

// A 50 mm f/2 lens for small film (double Gauss, US patent 2,673,491), with single-layer coatings of different colors.
LensDesign photoLens() {
    LensDesign d;
    d.surfaces = {{29.475f, 3.76f, 1.67f, 47, 0.52f}, {84.83f, 0.12f, 1, 0, 0.60f},     {19.275f, 4.025f, 1.67f, 47, 0.48f}, {40.77f, 3.275f, 1.699f, 30},
                  {12.75f, 5.705f, 1, 0, 0.56f},      {0, 4.5f, 1, 0},                  {-14.495f, 1.18f, 1.603f, 38, 0.50f}, {40.77f, 6.065f, 1.658f, 51},
                  {-20.385f, 0.19f, 1, 0, 0.62f},     {437.065f, 3.22f, 1.717f, 48, 0.46f}, {-39.73f, 0, 1, 0, 0.54f}};
    d.aperture = 5;
    d.frontRadius = 12.6f;
    d.fNumber = 5.6f;
    d.pictureHeight = 24.0f;
    return d;
}

// A 100 mm f/3.5 lens for big film (Heliar), without coatings: few surfaces, and each of them mirrors.
LensDesign oldLens() {
    LensDesign d;
    d.surfaces = {{30.81f, 7.7f, 1.652f, 58}, {-89.35f, 1.85f, 1.603f, 38}, {580.38f, 3.52f, 1, 0},     {-80.63f, 1.85f, 1.643f, 48}, {28.34f, 4.18f, 1, 0},
                  {0, 3.0f, 1, 0},            {0, 1.85f, 1.581f, 41},       {32.19f, 7.27f, 1.694f, 53}, {-52.99f, 0, 1, 0}};
    d.aperture = 5;
    d.frontRadius = 14.5f;
    d.fNumber = 8.0f;
    d.pictureHeight = 90.0f;
    return d;
}

LensFlareElement element(const char* name, LensFlareShape shape, float size, float intensity, std::array<float, 4> color, float softness) {
    LensFlareElement e;
    e.name = name;
    e.shape = static_cast<int32_t>(shape);
    e.size = size;
    e.intensity = intensity;
    e.color = color;
    e.softness = softness;
    return e;
}

std::vector<LensFlarePreset> makePresets() {
    std::vector<LensFlarePreset> presets;
    // light scattered in the glass, and bent at the edges of the blades: red farther than blue
    LensFlareElement glow = element("Glow", LensFlareShape::Glow, 0.55f, 0.05f, {1.0f, 0.93f, 0.85f, 1}, 0.12f);
    LensFlareElement burst = element("Starburst", LensFlareShape::Starburst, 0.32f, 0.35f, {1, 1, 1, 1}, 0.012f);
    burst.colorSize = 0.3f;
    {
        // (a lens that has seen use: fingerprints and scratches make its ghosts a few times brighter than clean glass would)
        LensFlareLook look;
        look.elements = lensGhosts(photoLens());
        for (LensFlareElement& e : look.elements) e.intensity *= 4.0f;
        look.elements.insert(look.elements.begin(), {glow, burst});
        presets.push_back({"photo", "Photo Lens", std::move(look)});
    }
    {
        LensFlareLook look;
        look.blades = 10;
        look.bladeRoundness = 0.6f;
        look.elements = lensGhosts(oldLens());
        for (LensFlareElement& e : look.elements) e.intensity *= 0.7f;
        LensFlareElement veil = glow;
        veil.size = 0.9f;
        veil.intensity = 0.08f;
        look.elements.insert(look.elements.begin(), {veil, burst});
        presets.push_back({"old", "Old Lens", std::move(look)});
    }
    {
        // a cylinder in front squeezes the picture: ghosts are ovals, and it draws a blue line across
        LensFlareLook look;
        look.bladeRoundness = 0.7f;
        look.elements = lensGhosts(photoLens());
        for (LensFlareElement& e : look.elements) {
            e.stretch = 0.5f;
            e.intensity *= 3.0f;
        }
        LensFlareElement streak = element("Streak", LensFlareShape::Streak, 1.6f, 0.12f, {0.25f, 0.5f, 1.0f, 1}, 0.003f);
        look.elements.insert(look.elements.begin(), {glow, streak});
        presets.push_back({"anamorphic", "Anamorphic Lens", std::move(look)});
    }
    {
        LensFlareLook look;
        LensFlareElement halo = element("Halo", LensFlareShape::Ring, 0.42f, 0.008f, {1, 1, 1, 1}, 0.05f);
        halo.colorSize = 0.12f;
        look.elements = {glow, halo};
        presets.push_back({"glow", "Glow and Halo", std::move(look)});
    }
    return presets;
}

}  // namespace

const std::vector<LensFlarePreset>& lensFlarePresets() {
    static const std::vector<LensFlarePreset> presets = makePresets();
    return presets;
}

std::shared_ptr<const LensFlareLook> lensFlareLook(uint64_t asset) {
    static const std::shared_ptr<const LensFlareLook> own = std::make_shared<LensFlareLook>(lensFlarePresets().front().look);
    if (!asset) return own;
    registerRenderingAssetLoaders();
    const AssetRef<LensFlareLook> ref = AssetManager::instance().load<LensFlareLook>(asset);
    if (std::shared_ptr<const LensFlareLook> look = ref.get()) return look;
    return ref.state() == AssetState::Failed ? own : nullptr;
}

}  // namespace me
