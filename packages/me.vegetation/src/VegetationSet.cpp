#include "me/vegetation/VegetationSet.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <random>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/Json.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace {

const char* const kKinds[] = {"model", "grass"};

void readAsset(const nlohmann::json& j, const char* key, uint64_t& out) {
    if (const auto it = j.find(key); it != j.end() && it->is_string()) out = AssetDatabase::idFromString(it->get<std::string>());
}

std::string colorText(uint32_t c) {
    char text[16];
    std::snprintf(text, sizeof(text), "#%02x%02x%02x%02x", c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24);
    return text;
}

void readColor(const nlohmann::json& j, const char* key, uint32_t& out) {
    std::string text;
    jsonRead(j, key, text);
    unsigned r = 0, g = 0, b = 0, a = 255;
    if (std::sscanf(text.c_str(), "#%2x%2x%2x%2x", &r, &g, &b, &a) >= 3) out = r | g << 8 | b << 16 | a << 24;
}

float finiteOr(float v, float fallback) { return std::isfinite(v) ? v : fallback; }

}  // namespace

void Plant::read(const nlohmann::json& j) {
    jsonRead(j, "id", id);
    jsonRead(j, "name", name);
    jsonRead(j, "enabled", enabled);
    std::string text = kKinds[static_cast<uint32_t>(kind)];
    jsonRead(j, "kind", text);
    kind = text == kKinds[1] ? PlantKind::Grass : PlantKind::Model;
    readAsset(j, "mesh", mesh);
    readAsset(j, "material", material);
    jsonRead(j, "spacing", spacing);
    jsonRead(j, "jitter", jitter);
    jsonRead(j, "amount", amount);
    jsonRead(j, "radius", radius);
    if (const auto it = j.find("layers"); it != j.end() && it->is_array()) {
        layers.clear();
        for (const nlohmann::json& l : *it) {
            LayerAmount& out = layers.emplace_back();
            jsonRead(l, "layer", out.layer);
            jsonRead(l, "amount", out.amount);
            out.amount = std::clamp(out.amount, 0.0f, 1.0f);
        }
    }
    jsonRead(j, "heightMin", heightMin);
    jsonRead(j, "heightMax", heightMax);
    jsonRead(j, "heightFalloff", heightFalloff);
    jsonRead(j, "slopeMin", slopeMin);
    jsonRead(j, "slopeMax", slopeMax);
    jsonRead(j, "slopeFalloff", slopeFalloff);
    jsonRead(j, "patchAmount", patchAmount);
    jsonRead(j, "patchScale", patchScale);
    jsonRead(j, "patchThreshold", patchThreshold);
    jsonRead(j, "scaleMin", scaleMin);
    jsonRead(j, "scaleMax", scaleMax);
    jsonRead(j, "align", align);
    jsonRead(j, "tilt", tilt);
    jsonRead(j, "sink", sink);
    readColor(j, "colorA", colorA);
    readColor(j, "colorB", colorB);
    jsonRead(j, "drawDistance", drawDistance);
    jsonRead(j, "shadowDistance", shadowDistance);
    jsonRead(j, "impostorDistance", impostorDistance);
    jsonRead(j, "wind", wind);
    jsonRead(j, "bladeHeight", bladeHeight);
    jsonRead(j, "bladeWidth", bladeWidth);
    jsonRead(j, "blades", blades);
    jsonRead(j, "bend", bend);
    jsonRead(j, "collision", collision);
    jsonRead(j, "collisionRadius", collisionRadius);
    jsonRead(j, "collisionHeight", collisionHeight);

    // (a spacing of nothing would mean endless plants)
    spacing = std::max(finiteOr(spacing, 6.0f), 0.02f);
    jitter = std::clamp(finiteOr(jitter, 1.0f), 0.0f, 1.0f);
    amount = std::clamp(finiteOr(amount, 1.0f), 0.0f, 1.0f);
    radius = std::max(finiteOr(radius, 0.0f), 0.0f);
    patchAmount = std::clamp(finiteOr(patchAmount, 0.0f), 0.0f, 1.0f);
    patchScale = std::max(finiteOr(patchScale, 40.0f), 0.1f);
    scaleMin = std::max(finiteOr(scaleMin, 1.0f), 0.001f);
    scaleMax = std::max(finiteOr(scaleMax, 1.0f), scaleMin);
    align = std::clamp(finiteOr(align, 0.0f), 0.0f, 1.0f);
    collisionRadius = std::max(finiteOr(collisionRadius, 0.3f), 0.01f);
    collisionHeight = std::max(finiteOr(collisionHeight, 4.0f), 0.0f);
    blades = std::max(blades, 1u);
}

nlohmann::json Plant::write() const {
    nlohmann::json l = nlohmann::json::array();
    for (const LayerAmount& a : layers) l.push_back({{"layer", a.layer}, {"amount", a.amount}});
    nlohmann::json j{{"id", id},
                     {"name", name},
                     {"enabled", enabled},
                     {"kind", kKinds[static_cast<uint32_t>(kind)]},
                     {"mesh", AssetDatabase::idToString(mesh)},
                     {"material", AssetDatabase::idToString(material)},
                     {"spacing", spacing},
                     {"jitter", jitter},
                     {"amount", amount},
                     {"radius", radius},
                     {"layers", std::move(l)},
                     {"heightMin", heightMin},
                     {"heightMax", heightMax},
                     {"heightFalloff", heightFalloff},
                     {"slopeMin", slopeMin},
                     {"slopeMax", slopeMax},
                     {"slopeFalloff", slopeFalloff},
                     {"patchAmount", patchAmount},
                     {"patchScale", patchScale},
                     {"patchThreshold", patchThreshold},
                     {"scaleMin", scaleMin},
                     {"scaleMax", scaleMax},
                     {"align", align},
                     {"tilt", tilt},
                     {"sink", sink},
                     {"colorA", colorText(colorA)},
                     {"colorB", colorText(colorB)},
                     {"drawDistance", drawDistance},
                     {"shadowDistance", shadowDistance},
                     {"impostorDistance", impostorDistance},
                     {"wind", wind},
                     {"collision", collision},
                     {"collisionRadius", collisionRadius},
                     {"collisionHeight", collisionHeight}};
    if (kind == PlantKind::Grass) {
        j["bladeHeight"] = bladeHeight;
        j["bladeWidth"] = bladeWidth;
        j["blades"] = blades;
        j["bend"] = bend;
    }
    return j;
}

const Plant* VegetationSet::find(uint32_t id) const {
    for (const Plant& p : plants)
        if (p.id == id) return &p;
    return nullptr;
}

Plant& VegetationSet::add(PlantKind kind, const char* name) {
    static std::mt19937 random{std::random_device{}()};
    Plant p;
    do p.id = static_cast<uint32_t>(random());
    while (p.id == 0 || find(p.id));
    p.kind = kind;
    p.name = name;
    if (kind == PlantKind::Grass) {
        p.spacing = 0.3f;
        p.blades = 8;
        p.slopeMax = 45.0f;
        p.align = 0.5f;
        p.drawDistance = 80.0f;
        p.shadowDistance = -1.0f;
        p.impostorDistance = -1.0f;
        p.scaleMin = 0.6f;
        p.scaleMax = 1.3f;
        p.colorA = 0xFF2F7A4Eu;  // (greens)
        p.colorB = 0xFF3FA08Cu;
    }
    plants.push_back(std::move(p));
    return plants.back();
}

nlohmann::json VegetationSet::toJson() const {
    nlohmann::json list = nlohmann::json::array();
    for (const Plant& p : plants) list.push_back(p.write());
    return {{"version", 1}, {"plants", std::move(list)}};
}

bool VegetationSet::fromJson(const nlohmann::json& j, std::string* error) {
    const auto it = j.is_object() ? j.find("plants") : j.end();
    if (it == j.end() || !it->is_array()) {
        if (error) *error = "not a vegetation set (no \"plants\")";
        return false;
    }
    plants.clear();
    for (const nlohmann::json& p : *it) {
        Plant plant;
        plant.read(p);
        // (written by hand, or two sets merged: an id of its own that stays the same as long as the file does)
        for (uint32_t next = static_cast<uint32_t>(plants.size()) + 1; plant.id == 0 || find(plant.id); ++next) plant.id = next;
        plants.push_back(std::move(plant));
    }
    ++version;
    return true;
}

bool VegetationSet::save(const std::filesystem::path& file, std::string* error) const {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << toJson().dump(2) << '\n';
    if (!out && error) *error = "cannot write " + file.string();
    return static_cast<bool>(out);
}

bool VegetationSet::load(const std::filesystem::path& file, std::string* error) {
    std::string text;
    if (!vfs::read(file, text, error)) return false;
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = "not valid JSON: " + file.string();
        return false;
    }
    return fromJson(j, error);
}

}  // namespace me
