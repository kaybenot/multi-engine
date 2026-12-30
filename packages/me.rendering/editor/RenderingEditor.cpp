// Editor part of package me.rendering: volume profiles (.volume) in the Create menus and the
// inspector (add effects, override parameters, live preview while dragging), render textures
// (.rendertexture: Create menu, inspector, a camera that draws into one), Entity > Volume,
// the Volume / LocalFogVolume components in the inspector and the scene view, Project Settings >
// Quality (quality levels and the default volume profile), the ready-made looks, and tools for AI assistants
// (render_volume_profile, render_look, render_environment).
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <map>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "LensFlareEditor.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Widgets.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace fs = std::filesystem;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& ext) {
    std::error_code ec;
    fs::path p = folder / (stem + ext);
    for (int i = 2; fs::exists(p, ec); ++i) p = folder / (stem + " " + std::to_string(i) + ext);
    return p;
}

float toSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(std::max(c, 0.0f), 1.0f / 2.4f) - 0.055f; }
float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

uint32_t bit(AssetType t) { return 1u << static_cast<uint32_t>(t); }

constexpr const char* kClientOnly = "MultiEngine.ClientOnly";  // package me.netcode's marker

// A profile with a good start for a new outdoor scene.
VolumeProfile outdoorPreset() {
    VolumeProfile p;
    auto set = [&](const char* dotted, auto value) {
        const int i = findEnvironmentParam(dotted);
        if (i < 0) return;
        const EnvironmentParam& param = environmentParams()[static_cast<size_t>(i)];
        EnvValue v = getEnvironmentValue(EnvironmentSettings{}, param);
        if constexpr (std::is_same_v<decltype(value), int>) v.i = value;
        else v.f[0] = static_cast<float>(value);
        p.set(static_cast<uint16_t>(i), v);
    };
    set("exposure.mode", static_cast<int>(ExposureMode::Automatic));
    set("exposure.minEV", 6.0f);
    set("exposure.maxEV", 15.0f);
    set("tonemapping.mode", static_cast<int>(TonemapMode::ACES));
    set("bloom.intensity", 0.15f);
    set("sky.type", static_cast<int>(SkyType::Physical));
    set("fog.enabled", 1);
    set("fog.meanFreePath", 1500.0f);
    set("fog.maxHeight", 300.0f);
    set("fog.volumetric", 1);
    return p;
}

// The ready-made looks: volume profiles that come with every new project (templates/project/Assets/Volumes/<file>.volume)
// and the sun that goes with each. The sun is an entity of the scene, so a profile alone cannot turn a day into a night.
struct Look {
    const char* id;    // for tools, and the profile's file name
    const char* menu;  // Entity > Volume
    bool sun;          // aims the sun and sets its light (an interior keeps the sun outside as it is)
    float yaw, pitch;  // radians: where the light travels to
    uint32_t color;    // RGBA8 (sRGB)
    float lux;         // above the atmosphere
};
constexpr Look kLooks[] = {
    {TR_NOOP("Day"), TR_NOOP("Day (sun and sky)"), true, 0.8f, -0.85f, 0xFFE5F2FF, 100000.0f},
    {TR_NOOP("Sunset"), TR_NOOP("Sunset (sun and sky)"), true, 2.75f, -0.09f, 0xFFE5F2FF, 100000.0f},
    {TR_NOOP("Night"), TR_NOOP("Night (moon and sky)"), true, 2.5f, -0.7f, 0xFFFFD4C4, 0.3f},
    {TR_NOOP("Interior"), TR_NOOP("Interior (box)"), false, 0.0f, 0.0f, 0, 0.0f},
};

}  // namespace

class RenderingEditor final : public EditorPackage {
public:
    // ================================================================ files
    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Volume Profile"))) {
            const fs::path file = createProfile(folder, "New Volume Profile", VolumeProfile{});
            if (!file.empty()) context_->selectFile(file);
        }
        if (ImGui::MenuItem(tr("Render Texture"))) {
            const fs::path file = createRenderTexture(folder, "New Render Texture");
            if (!file.empty()) context_->selectFile(file);
        }
        flares().drawCreateMenu(folder);
    }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type == AssetType::LensFlare) {
            flares().inspector(info);
            return true;
        }
        if (info.type == AssetType::RenderTexture) {
            renderTextureInspector(info);
            return true;
        }
        if (info.type != AssetType::VolumeProfile) return false;
        profileInspector(info);
        return true;
    }

    void update(float) override {
        // write edited profiles once the mouse lets go (dragging a slider changes the preview only)
        if (ImGui::IsAnyItemActive()) return;
        flares().save();
        for (auto it = edits_.begin(); it != edits_.end();) {
            if (it->second.dirty) {
                std::string error;
                if (const AssetInfo* info = context_->assets().find(it->first)) {
                    if (!writeVolumeProfile(info->path, it->second.profile, &error)) logError("{}", error);
                }
                it->second.dirty = false;
            }
            ++it;
        }
    }

    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::FilesChanged) {
            // re-read what is on disk (git, external editors); a profile being edited right now keeps the edit
            std::erase_if(edits_, [](const auto& edit) { return !edit.second.dirty; });
            VolumeProfileCache::instance().clear();
            flares().filesChanged();
        }
    }

    // ================================================================ menus
    void drawMenu(Menu menu) override {
        if (menu != Menu::Entity) return;
        if (!ImGui::BeginMenu(tr("Volume"))) return;
        for (const Look& look : kLooks) {
            if (ImGui::MenuItem(tr(look.menu))) addLook(look);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", look.sun ? tr("A ready-made look: the scene's global volume (a new one if there is none) uses this profile, and the sun turns to match.")
                                                 : tr("A ready-made look for the inside of a building: a new box volume. Fit its size to the room."));
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Global Volume"))) createVolume(VolumeShape::Global, "Global Volume", false);
        if (ImGui::MenuItem(tr("Global Volume (sky, fog, auto exposure)"))) createVolume(VolumeShape::Global, "Sky and Fog Volume", true);
        if (ImGui::MenuItem(tr("Box Volume"))) createVolume(VolumeShape::Box, "Box Volume", false);
        if (ImGui::MenuItem(tr("Sphere Volume"))) createVolume(VolumeShape::Sphere, "Sphere Volume", false);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Local Fog Volume"))) {
            const EntityId e = context_->createEntity("Local Fog");
            World& world = context_->editWorld();
            world.add(context_->registry().idOf(kLocalFogVolumeName), e);
            world.add(context_->registry().idOf(kClientOnly), e);
            context_->markSceneChanged();
        }
        ImGui::EndMenu();
    }

    // ================================================================ inspector
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        static const std::vector<const char*> kShapes = {"Global", "Box", "Sphere"};
        if (c.name == kVolumeName) {
            const auto* v = reinterpret_cast<const Volume*>(data);
            const bool global = v && v->shape == static_cast<uint32_t>(VolumeShape::Global);
            if (f.name == "shape") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = kShapes;
                out.tooltip = "Global: everywhere. Box / Sphere: inside the shape (scaled by the Transform), fading out over Blend Distance.";
            } else if (f.name == "size") {
                out.kind = global ? FieldWidget::Kind::Hidden : FieldWidget::Kind::Default;
                out.tooltip = "Box: full size in meters. Sphere: x = radius.";
            } else if (f.name == "blendDistance") {
                out.kind = global ? FieldWidget::Kind::Hidden : FieldWidget::Kind::Default;
                out.min = 0.0f;
                out.max = 1000.0f;
                out.tooltip = "Meters outside the shape over which the volume fades out.";
            } else if (f.name == "weight") {
                out.kind = FieldWidget::Kind::Slider;
                out.min = 0.0f;
                out.max = 1.0f;
                out.tooltip = "How much the volume counts (0..1). Change it from code for flashes, or on the server for weather.";
            } else if (f.name == "priority") {
                out.tooltip = "Volumes with a higher priority are applied later (they win where they overlap).";
            } else if (f.name == "profile") {
                out.assetTypes = bit(AssetType::VolumeProfile);
                out.tooltip = "The .volume asset: which effects this volume overrides and with what.";
            } else if (f.name == "layers") {
                out.tooltip = "Bit mask matched against the camera's Volume Layers.";
            } else {
                return false;
            }
            return true;
        }
        if (c.name == kLensFlareName) return flares().customizeField(f, out);
        if (c.name == kBlendShapesName) {  // a slider for each shape instead: drawBlendShapes
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if (c.name == kLocalFogVolumeName) {
            if (f.name == "albedo") out.kind = FieldWidget::Kind::Color;
            else if (f.name == "meanFreePath") out.tooltip = "Meters: at this distance the fog hides ~63%. Smaller = thicker.";
            else if (f.name == "noiseIntensity") {
                out.kind = FieldWidget::Kind::Slider;
                out.min = 0.0f;
                out.max = 1.0f;
            } else if (f.name == "blendDistance") out.tooltip = "Meters inside the box over which the fog fades in (soft edges).";
            else return false;
            return true;
        }
        if (c.name == kCameraName) {
            const auto* camera = reinterpret_cast<const Camera*>(data);
            const bool toTexture = camera && camera->targetTexture != 0;
            if (f.name == "volumeLayers") out.tooltip = "Which Volume layers affect this camera (bit mask).";
            else if (f.name == "volumeTrigger")
                out.tooltip = "Entity whose position picks box / sphere volumes (0 = the camera). Games set the local player here.";
            else if (f.name == "viewportX" || f.name == "viewportY" || f.name == "viewportWidth" || f.name == "viewportHeight") {
                out.kind = toTexture ? FieldWidget::Kind::Hidden : FieldWidget::Kind::Slider;  // a texture is drawn whole
                out.min = 0.0f;
                out.max = 1.0f;
                out.tooltip = "The part of the screen this camera draws (0..1 from the top-left corner; 0, 0, 1, 1: the whole screen). "
                              "Cameras with a smaller part are drawn over the full-screen camera: split screen, picture in picture.";
            } else if (f.name == "targetTexture") {
                out.assetTypes = bit(AssetType::RenderTexture);
                out.tooltip = "A render texture (.rendertexture) this camera draws into instead of the screen, every frame. Materials and UI images "
                              "that use the texture show the picture: mirrors, monitors, minimaps.";
            } else if (f.name == "renderInterval") {
                out.kind = toTexture ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;  // the screen is drawn every frame
                out.tooltip = "How often the camera draws into its texture: 1 = every frame, 3 = every third frame (a monitor at 20 fps), "
                              "0 = only when game code asks (Camera.RequestRender). The texture keeps its last picture in between.";
            } else if (f.name == "renderRequest") {
                out.kind = FieldWidget::Kind::Hidden;  // game code's (Camera.RequestRender)
            } else if (f.name == "effects") {
                out.kind = FieldWidget::Kind::Hidden;  // drawCameraQuality
                out.tooltip = "Bits: what the camera draws of what the quality level allows (1 sun shadows, 2 local shadows, 4 ambient occlusion, "
                              "8 global illumination, 16 reflections, 32 volumetric fog, 64 volumetric clouds, 128 post-processing, 256 depth of field, "
                              "512 motion blur, 1024 anti-aliasing). 4294967295 = everything, 193 = medium, 0 = low.";
            } else if (f.name == "renderScale") {
                out.tooltip = "Times the quality level's render scale: 0.5 draws half the pixels in each direction and scales the picture up, "
                              "2 draws twice as many.";
            } else return false;
            return true;
        }
        return false;
    }

    // BlendShapes: a slider for each shape of the model. A shape without a weight here has the one of the model file.
    bool drawBlendShapes(const World& world, EntityId e, BlendShapes& own) {
        const auto* model = static_cast<const Model*>(world.get(world.registry().idOf(kModelName), e));
        const std::shared_ptr<const BlendShapeSet> shapes = model ? blendShapesOf(model->mesh) : nullptr;
        if (!shapes) {
            ui::hint(!model ? tr("Blend shapes need a Model on the same entity.")
                            : tr("This model has no blend shapes (or is still being loaded). They come from the model file: shape keys in Blender, morph targets in glTF."));
            return false;
        }
        bool changed = false;
        if (shapes->names.size() > 12) {
            UndoService::Ignore ignore;  // the search is no part of the scene
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##shapeFilter", tr("Search shapes"), shapeFilter_, sizeof(shapeFilter_));
        }
        auto lower = [](std::string s) {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };
        const std::string filter = shapes->names.size() > 12 ? lower(shapeFilter_) : std::string();
        if (ui::beginProperties("##blendShapes")) {
            for (size_t i = 0; i < shapes->names.size(); ++i) {
                const std::string& name = shapes->names[i];
                if (!filter.empty() && lower(name).find(filter) == std::string::npos) continue;
                const uint32_t hash = blendShapeHash(name);
                const float* set = own.find(hash);
                float weight = set ? *set : shapes->defaults[i];
                ImGui::PushID(static_cast<int>(i));
                ui::propertyRow(name.c_str(), tr("0: the plain model, 1: the whole shape. Ctrl+click to type any value; right-click to take it back to the model file's."));
                if (ImGui::SliderFloat("##weight", &weight, std::min(0.0f, weight), std::max(1.0f, weight), "%.2f")) changed |= own.set(hash, weight);
                if (set && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    own.clear(hash);
                    changed = true;
                }
                ImGui::PopID();
            }
            ui::endProperties();
        }
        int used = 0, unknown = 0;
        for (const uint32_t name : own.names) {
            used += name != 0;
            unknown += name != 0 && shapes->find(name) < 0;
        }
        if (unknown > 0) {
            ui::hint(trf("{} weights are for shapes this model does not have.", unknown).c_str());
            if (ui::button(tr("Remove them"), ui::Icon::None)) {
                for (const uint32_t name : BlendShapes(own).names)
                    if (name != 0 && shapes->find(name) < 0) own.clear(name);
                changed = true;
            }
        }
        if (used == static_cast<int>(BlendShapes::kSlots)) ui::hint(trf("All {} weights are used: clips and game code (BlendShapeWeights) can move more shapes.", used).c_str());
        return changed;
    }

    // Camera::effects: a ready-made level, or its own choice of effects.
    bool drawCameraQuality(Camera& camera) {
        static constexpr struct {
            const char* label;
            uint32_t bit;
        } kEffects[] = {{"Sun shadows", kCameraSunShadows},
                        {"Local light shadows", kCameraLocalShadows},
                        {"Ambient occlusion", kCameraAmbientOcclusion},
                        {"Screen space GI", kCameraGlobalIllumination},
                        {"Screen space reflections", kCameraReflections},
                        {"Volumetric fog", kCameraVolumetricFog},
                        {"Volumetric clouds", kCameraVolumetricClouds},
                        {"Post-processing", kCameraPostProcessing},
                        {"Depth of field", kCameraDepthOfField},
                        {"Motion blur", kCameraMotionBlur},
                        {"TAA / MSAA (off: FXAA)", kCameraAntiAliasing}};
        static constexpr uint32_t kLevels[] = {kCameraEffectsAll, kCameraEffectsMedium, kCameraEffectsLow};
        uint32_t known = 0;
        for (const auto& effect : kEffects) known |= effect.bit;
        // (levels are compared by the bits there are: all boxes ticked by hand is Full)
        int level = 3;
        for (int i = 2; i >= 0; --i)
            if ((camera.effects & known) == (kLevels[i] & known)) level = i;
        bool changed = false;
        if (ui::beginProperties("##cameraQuality")) {
            const char* names[] = {tr("Full"), tr("Medium"), tr("Low"), tr("Custom")};
            ui::propertyRow(tr("Quality"), tr("What this camera draws of what the game's quality level allows. Medium and Low make mirrors, monitors and minimaps cheaper."));
            if (ImGui::Combo("##quality", &level, names, level == 3 ? 4 : 3) && level < 3) {
                camera.effects = kLevels[level];
                changed = true;
            }
            ui::endProperties();
        }
        if (ImGui::TreeNode("##cameraEffects", "%s", tr("Effects"))) {
            for (const auto& effect : kEffects) {
                bool on = (camera.effects & effect.bit) != 0;
                if (ImGui::Checkbox(tr(effect.label), &on)) {
                    camera.effects = on ? camera.effects | effect.bit : camera.effects & ~effect.bit;
                    if ((camera.effects & known) == known) camera.effects = kCameraEffectsAll;  // everything: later effects too
                    changed = true;
                }
            }
            ImGui::TreePop();
        }
        return changed;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name == kCameraName) {
            auto* camera = static_cast<Camera*>(world.get(c.id, e));
            return camera && drawCameraQuality(*camera);
        }
        if (c.name == kBlendShapesName) {
            auto* shapes = static_cast<BlendShapes*>(world.get(c.id, e));
            return shapes && drawBlendShapes(world, e, *shapes);
        }
        if (c.name != kVolumeName) return false;
        auto* v = static_cast<Volume*>(world.get(c.id, e));
        if (!v) return false;
        bool changed = false;
        ui::hint(tr("Ready-made looks (the sun turns to match):"));
        for (const Look& look : kLooks) {
            if (&look != kLooks) ImGui::SameLine();
            if (!ui::button(tr(look.id), ui::Icon::None)) continue;
            applyLook(look, world, e);
            v = static_cast<Volume*>(world.get(c.id, e));  // a new sun may have moved the components
            if (!v) return true;
            changed = true;
        }
        const AssetInfo* info = v->profile ? context_->assets().find(v->profile) : nullptr;
        if (info) {
            const VolumeProfile& p = editable(info->id).profile;
            std::string summary;
            for (size_t i = 0; i < environmentEffects().size(); ++i)
                if (p.hasEffect(static_cast<uint16_t>(i))) {
                    if (!summary.empty()) summary += ", ";
                    summary += tr(environmentEffects()[i].label);
                    if (!p.effectActive(static_cast<uint16_t>(i))) summary += tr(" (off)");
                }
            ui::hint(summary.empty() ? tr("The profile overrides nothing yet.") : summary.c_str());
            if (ui::button(tr("Edit profile"), ui::Icon::Palette)) context_->selectFile(info->path);
            ImGui::SameLine();
            if (ui::button(tr("Clone"), ui::Icon::Plus, tr("A copy of the profile for this volume only"))) {
                const fs::path file = createProfile(info->path.parent_path(), info->path.stem().string(), p);
                if (!file.empty()) {
                    v->profile = context_->assets().ensure(file);
                    changed = true;
                }
            }
        } else if (ui::button(tr("New profile"), ui::Icon::Plus, tr("Creates Assets/Volumes/<name>.volume and uses it here"))) {
            const fs::path file = createProfile(context_->project().root / "Assets" / "Volumes", "Volume Profile", VolumeProfile{});
            if (!file.empty()) {
                v->profile = context_->assets().ensure(file);
                changed = true;
            }
        }
        return changed;
    }

    // ================================================================ scene view
    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world) return;
        const ComponentRegistry& reg = view.world->registry();
        const ComponentId volumeId = reg.idOf(kVolumeName), fogId = reg.idOf(kLocalFogVolumeName), transformId = reg.idOf(kTransformName);
        if (transformId == kInvalidComponent) return;
        auto drawBox = [&](const Transform& t, Vec3 size, ImU32 color) {
            float r[3][3];
            rotationMatrix(t.rotation, r);
            const Vec3 h{size.x * t.scale.x * 0.5f, size.y * t.scale.y * 0.5f, size.z * t.scale.z * 0.5f};
            Vec3 corners[8];
            for (int i = 0; i < 8; ++i) {
                const float l[3] = {(i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z};
                corners[i] = t.position + Vec3{r[0][0] * l[0] + r[0][1] * l[1] + r[0][2] * l[2], r[1][0] * l[0] + r[1][1] * l[1] + r[1][2] * l[2],
                                               r[2][0] * l[0] + r[2][1] * l[1] + r[2][2] * l[2]};
            }
            static const int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            for (const auto& e : kEdges) view.line(corners[e[0]], corners[e[1]], color);
        };
        auto drawSphere = [&](Vec3 c, float radius, ImU32 color) {
            constexpr int kSeg = 48;
            for (int axis = 0; axis < 3; ++axis)
                for (int i = 0; i < kSeg; ++i) {
                    const float a0 = 6.2831853f * static_cast<float>(i) / kSeg, a1 = 6.2831853f * static_cast<float>(i + 1) / kSeg;
                    auto p = [&](float a) {
                        const float s = std::sin(a) * radius, k = std::cos(a) * radius;
                        return axis == 0 ? c + Vec3{0, s, k} : axis == 1 ? c + Vec3{s, 0, k} : c + Vec3{s, k, 0};
                    };
                    view.line(p(a0), p(a1), color);
                }
        };
        const ImU32 accent = ui::accentColor();
        if (volumeId != kInvalidComponent)
            for (EntityId e : view.world->entitiesWith(volumeId)) {
                const auto* v = static_cast<const Volume*>(view.world->get(volumeId, e));
                const auto* t = static_cast<const Transform*>(view.world->get(transformId, e));
                if (!v || !t || v->shape == static_cast<uint32_t>(VolumeShape::Global)) continue;
                const bool selected = e == view.selected;
                const ImU32 color = selected ? accent : ui::overlayColor(ui::Hue::Green, 0.43f);
                if (v->shape == static_cast<uint32_t>(VolumeShape::Sphere)) {
                    const float s = std::max({std::abs(t->scale.x), std::abs(t->scale.y), std::abs(t->scale.z)});
                    drawSphere(t->position, std::abs(v->size.x) * s, color);
                    if (selected && v->blendDistance > 0.0f) drawSphere(t->position, std::abs(v->size.x) * s + v->blendDistance, ui::overlayColor(ui::Hue::Green, 0.24f));
                } else {
                    drawBox(*t, v->size, color);
                    if (selected && v->blendDistance > 0.0f) {
                        Transform grown = *t;
                        grown.scale = {1, 1, 1};
                        drawBox(grown,
                                {std::abs(v->size.x * t->scale.x) + 2 * v->blendDistance, std::abs(v->size.y * t->scale.y) + 2 * v->blendDistance,
                                 std::abs(v->size.z * t->scale.z) + 2 * v->blendDistance},
                                ui::overlayColor(ui::Hue::Green, 0.24f));
                    }
                }
            }
        if (fogId != kInvalidComponent)
            for (EntityId e : view.world->entitiesWith(fogId)) {
                const auto* f = static_cast<const LocalFogVolume*>(view.world->get(fogId, e));
                const auto* t = static_cast<const Transform*>(view.world->get(transformId, e));
                if (f && t) drawBox(*t, f->size, e == view.selected ? accent : ui::overlayColor(ui::Hue::Steel, 0.39f));
            }
    }

    // ================================================================ project settings
    std::vector<std::string> settingsPages() const override { return {"Quality"}; }

    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Quality") return false;
        RenderingSettings rs = settings.get<RenderingSettings>();
        bool changed = false;
        ui::hint(tr("What the GPU may spend. Games offer these levels as graphics options (C#: GraphicsSettings.QualityLevel, and "
                    "GraphicsSettings.SetQuality for single values); how things look is the job of Volume components and their profiles."));
        if (ui::beginProperties("##qualityTop")) {
            ui::propertyRow(tr("Default Volume Profile"), tr("Applied under every Volume of every scene (exposure, tonemapping, sky, ...)."));
            changed |= profileField("##defaultProfile", rs.defaultVolumeProfile);
            ui::propertyRow(tr("Default Level"), tr("The editor and a game's first start use this level."));
            std::vector<const char*> names;
            for (const QualityLevel& q : rs.qualityLevels) names.push_back(q.name.c_str());
            int current = static_cast<int>(rs.defaultQuality);
            if (ImGui::Combo("##defaultQuality", &current, names.data(), static_cast<int>(names.size()))) {
                rs.defaultQuality = static_cast<uint32_t>(current);
                changed = true;
            }
            ui::endProperties();
        }
        ImGui::Spacing();
        static const char* kAA[] = {"None", "FXAA", "SMAA", "TAA", "MSAA 2x", "MSAA 4x", "MSAA 8x"};
        static const char* kClouds[] = {"Layer only", "Low", "Medium", "High"};
        static const char* kWater[] = {"Low", "Medium", "High", "Ultra"};
        static const char* kGi[] = {"The map's choice", "Baked only", "Screen space", "Surface cache", "Ray traced (experimental)"};
        static const char* kSsgi[] = {"Off", "Low", "Medium", "High", "Ultra"};
        static const char* kSurfaceCache[] = {"Off", "Very low", "Low", "Medium", "High", "Very high"};
        int remove = -1;
        for (size_t i = 0; i < rs.qualityLevels.size(); ++i) {
            QualityLevel& q = rs.qualityLevels[i];
            ImGui::PushID(static_cast<int>(i));
            const ui::HeaderResult h = ui::sectionHeader(q.name.c_str(), ui::Icon::Gear, i == rs.defaultQuality ? tr("default") : nullptr, false);
            if (h.menu) ImGui::OpenPopup("levelMenu");
            if (ImGui::BeginPopup("levelMenu")) {
                if (ImGui::MenuItem(tr("Duplicate"))) {
                    QualityLevel copy = q;
                    copy.name += tr(" (copy)");
                    rs.qualityLevels.insert(rs.qualityLevels.begin() + static_cast<long>(i) + 1, copy);
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Remove"), nullptr, false, rs.qualityLevels.size() > 1)) remove = static_cast<int>(i);
                ImGui::EndPopup();
            }
            if (h.open && i < rs.qualityLevels.size() && ui::beginProperties("##level")) {
                QualityLevel& l = rs.qualityLevels[i];
                char name[64];
                std::snprintf(name, sizeof(name), "%s", l.name.c_str());
                ui::propertyRow(tr("Name"));
                if (ImGui::InputText("##name", name, sizeof(name))) {
                    l.name = name;
                    changed = true;
                }
                auto check = [&](const char* label, bool& value, const char* tip = nullptr) {
                    ui::propertyRow(tr(label), tip ? tr(tip) : nullptr);
                    changed |= ImGui::Checkbox((std::string("##") + label).c_str(), &value);
                };
                auto combo = [&](const char* label, uint32_t& value, const char* const* items, int count, const char* tip = nullptr) {
                    ui::propertyRow(tr(label), tip ? tr(tip) : nullptr);
                    int v = static_cast<int>(value);
                    if (ImGui::Combo((std::string("##") + label).c_str(), &v, items, count)) {
                        value = static_cast<uint32_t>(v);
                        changed = true;
                    }
                };
                check("Post-processing", l.postProcessing, "Bloom, color grading and lens effects (exposure and tonemapping always run).");
                check("High quality bloom", l.highQualityBloom, "13-tap filtered chain from half resolution (else quarter resolution).");
                uint32_t lut = l.lutSize == 16 ? 0 : l.lutSize == 32 ? 1 : 2;
                static const char* kLut[] = {"16", "32", "64"};
                combo("Grading LUT size", lut, kLut, 3, "Precision of color grading (64: smoother gradients, more memory).");
                l.lutSize = lut == 0 ? 16 : lut == 1 ? 32 : 64;
                uint32_t aa = static_cast<uint32_t>(l.antiAliasing);
                combo("Anti-aliasing", aa, kAA, 7,
                      "TAA is the smoothest and feeds volumetrics and upscaling; SMAA / FXAA never ghost; MSAA: sharp geometry edges without history (forward rendering), shader aliasing stays.");
                l.antiAliasing = static_cast<AntiAliasing>(aa);
                changed |= upscalingFields(l);
                ui::propertyRow(tr("Render scale"), tr("Below 1: draw smaller and upscale (with TAA: temporal upscaling). 1 = native. Above 1: supersampling (2 = four times the pixels)."));
                changed |= ui::sliderFloat("##scale", &l.renderScale, 0.5f, 2.0f, "%.2f", 0.1f, 8.0f);
                ui::propertyRow(tr("TAA sharpness"));
                changed |= ImGui::SliderFloat("##sharp", &l.taaSharpness, 0.0f, 1.0f, "%.2f");
                check("Volumetric fog", l.volumetricFog, "Fog lit by the sun and lights (god rays). Off: the analytic height fog only.");
                uint32_t tile = l.fogTileSize == 8 ? 0 : 1;
                static const char* kTile[] = {"8 px", "16 px"};
                combo("Fog resolution", tile, kTile, 2, "Screen pixels per froxel column.");
                l.fogTileSize = tile == 0 ? 8 : 16;
                ui::propertyRow(tr("Fog slices"), tr("Depth slices of the froxel grid."));
                int slices = static_cast<int>(l.fogSlices);
                if (ui::sliderInt("##slices", &slices, 32, 128, "%d", 16, 2048)) {
                    l.fogSlices = static_cast<uint32_t>(slices);
                    changed = true;
                }
                combo("Clouds", l.cloudsQuality, kClouds, 4, "Volumetric clouds: ray-march steps and resolution (Layer only: the 2D cloud layer).");
                combo("Water", l.waterQuality, kWater, 4, "FFT size, cascades and mesh density of oceans and lakes.");
                combo("Global illumination", l.giMethod, kGi, 5,
                      "How maps with global illumination are lit on this level. The map's choice: its Global Illumination effect. Where the graphics "
                      "card cannot do the chosen one, the next simpler one runs.");
                combo("Screen space GI", l.ssgiQuality, kSsgi, 5,
                      "Light bounced off what is on screen (when the map turns it on; replaces ambient occlusion): Low, Medium and High a quarter "
                      "of the resolution with more and more samples, Ultra half of it (about three times the time of High).");
                combo("Surface cache", l.surfaceCacheQuality, kSurfaceCache, static_cast<int>(std::size(kSurfaceCache)),
                      "Light from the surroundings kept on patches of the surfaces in view (when the map turns it on): Medium patches of about 48 pixels of a "
                      "1080p picture; Low the same looked up at an eighth of the resolution, Very low also with new light every other frame, for the least time; High 32 pixels, Very "
                      "high 16, each with more rays and for several times the time.");
                if (l.surfaceCacheQuality > 0) {
                    const auto number = [&](const char* id, uint32_t& value, int usual, int most) {
                        int v = static_cast<int>(value);
                        if (!ui::sliderInt(id, &v, 0, usual, "%d", 0, most)) return;
                        value = static_cast<uint32_t>(v);
                        changed = true;
                    };
                    ui::propertyRow(tr("Surface cache patch size"), tr("How many pixels of a 1080p picture a patch covers along a side: larger ones are fewer, cost less and give softer light. 0: as the quality has it."));
                    number("##cache0", l.surfaceCachePatchPixels, 128, 2048);
                    ui::propertyRow(tr("Surface cache rays"), tr("Rays of a patch per frame: fewer cost less and settle more slowly. 0: as the quality has it."));
                    number("##cache1", l.surfaceCacheRays, 64, 252);
                    ui::propertyRow(tr("Surface cache rays per frame"), tr("The most rays all patches shoot in a frame: the upper end of the cost while the camera moves. 0: as the quality has it."));
                    number("##cache2", l.surfaceCacheFrameRays, 262144, 262144);
                    static const char* kFrames[] = {"As the quality", "Every frame", "Two frames"};
                    uint32_t frames = std::min(l.surfaceCacheFrames, 2u);
                    combo("Surface cache new light", frames, kFrames, 3, "Over how many frames new light is worked out: two take half of the work each, and light follows changes and a moving camera half as fast.");
                    l.surfaceCacheFrames = frames;
                    uint32_t resolution = l.surfaceCacheResolution ? static_cast<uint32_t>(std::bit_width(std::min(l.surfaceCacheResolution, 8u))) : 0;
                    const uint32_t had = resolution;
                    static const char* kResolution[] = {"As the quality", "Full", "Half", "Quarter", "Eighth"};
                    combo("Surface cache resolution", resolution, kResolution, 5, "The resolution at which pixels look the light up: lower costs less and blurs small things.");
                    if (resolution != had) l.surfaceCacheResolution = resolution ? 1u << (resolution - 1) : 0;
                }
                combo("Live light (experimental)", l.liveLightQuality, kSsgi, 4,
                      "Light from the surroundings found with rays (when the map turns it on and the graphics card has ray tracing): Low a ray per "
                      "pixel of a quarter of the resolution, Medium of half of it, High more of them where something comes into view.");
                if (l.liveLightQuality > 0 || l.surfaceCacheQuality > 0) {
                    uint32_t places = static_cast<uint32_t>(std::bit_width(std::clamp<uint32_t>(l.liveLightPlaces, 1u << 16, 1u << 21))) - 17;
                    const uint32_t had = places;
                    static const char* kPlaces[] = {"64 k", "128 k", "256 k", "512 k", "1 M", "2 M"};
                    combo("Live light places", places, kPlaces, 6,
                          "Places in the world whose light is kept (256 k: 13 MB of video memory, 53 MB with the surface cache). More for wide views with fine detail.");
                    if (places != had) l.liveLightPlaces = 1u << (places + 16);
                    ui::propertyRow(tr("Live light updates"), tr("How many of those places get new light in a frame: more follow changes faster and cost more."));
                    int updates = static_cast<int>(l.liveLightUpdates);
                    if (ui::sliderInt("##liveUpdates", &updates, 1024, 65536, "%d", 64, 1 << 24)) {
                        l.liveLightUpdates = static_cast<uint32_t>(updates);
                        changed = true;
                    }
                    ui::propertyRow(tr("Live light characters"), tr("The nearest animated characters and soft bodies that rays see."));
                    int characters = static_cast<int>(l.liveLightCharacters);
                    if (ui::sliderInt("##liveCharacters", &characters, 0, 256, "%d", 0, 1 << 20)) {
                        l.liveLightCharacters = static_cast<uint32_t>(characters);
                        changed = true;
                    }
                    ui::propertyRow(tr("Live light groups"), tr("Still objects near each other are joined for rays, up to this many triangles: larger groups make rays cheaper, and the frame that makes a group longer. 0: every object on its own."));
                    int group = static_cast<int>(l.liveLightGroupTriangles);
                    if (ui::sliderInt("##liveGroups", &group, 0, 2'000'000, "%d", 0, 1 << 28)) {
                        l.liveLightGroupTriangles = static_cast<uint32_t>(group);
                        changed = true;
                    }
                }
                check("Ambient occlusion", l.ambientOcclusion);
                {
                    uint32_t reflections = l.screenSpaceReflections ? std::min(l.ssrQuality, 4u) : 0;
                    const uint32_t before = reflections;
                    combo("Screen space reflections", reflections, kSsgi, 5,
                          "Smooth surfaces reflect what is on screen (when the map turns it on): Low at a quarter of the resolution, Medium at half of it with "
                          "half the steps per ray, High with all of them, Ultra at the full resolution (about four times the time of High).");
                    if (reflections != before) {
                        l.screenSpaceReflections = reflections > 0;
                        if (reflections > 0) l.ssrQuality = reflections;
                    }
                }
                {
                    // (any power of two in the settings file; the list has the usual ones)
                    static const char* kProbe[] = {"Off", "32", "64", "128", "256", "512", "1024", "2048"};
                    const uint32_t r = l.reflectionProbeResolution;
                    uint32_t probes = r == 0 ? 0 : std::clamp<uint32_t>(static_cast<uint32_t>(std::bit_width(r)) - 1, 5, 11) - 4;
                    const uint32_t before = probes;
                    combo("Reflection probes", probes, kProbe, 8,
                          "Pixels along a side of the cubes that shiny surfaces reflect (ReflectionProbe). Twice as many: sharper mirrors, four times the memory "
                          "(128: 1 MB a probe).");
                    if (probes != before) l.reflectionProbeResolution = probes == 0 ? 0 : 16u << probes;
                    ui::propertyRow(tr("Probe sides per frame"),
                                    tr("How many of the six sides of a reflection probe are drawn in a frame while the game runs (probes that are live, on demand or not baked). "
                                       "0: only baked probes are shown."));
                    int sides = static_cast<int>(l.reflectionProbeFaces);
                    if (ui::sliderInt("##probeSides", &sides, 0, 6, "%d", 0, 1024)) {
                        l.reflectionProbeFaces = static_cast<uint32_t>(sides);
                        changed = true;
                    }
                }
                ui::propertyRow(tr("Glass layers"),
                                tr("How many times a frame the picture is copied for what shows through glass. Each copy lets one more glass object show the transparent things "
                                   "behind it (other glass, water, particles), the nearest ones first. 0: glass shows the sky and reflection probes instead of the scene."));
                int glass = static_cast<int>(l.refractionLayers);
                if (ui::sliderInt("##glassLayers", &glass, 0, 8, "%d", 0, 1024)) {
                    l.refractionLayers = static_cast<uint32_t>(glass);
                    changed = true;
                }
                {
                    ui::propertyRow(tr("Relief steps"),
                                    tr("Reliefs from height maps (the Shader Graph node Parallax Occlusion Mapping): how many steps the view takes through them at most. "
                                       "More: finer at flat angles. 0: no reliefs, those surfaces are flat."));
                    int steps = static_cast<int>(std::min<uint32_t>(l.reliefSteps, INT_MAX));
                    if (ui::sliderInt("##reliefSteps", &steps, 0, 128, "%d", 0)) {
                        l.reliefSteps = static_cast<uint32_t>(steps);
                        changed = true;
                    }
                    check("Relief silhouettes", l.reliefSilhouettes,
                          "Reliefs stand out at the edge of curved surfaces, at cut edges and in shadows. Off: the outline of the mesh, and those surfaces cost less.");
                    check("Relief shadows", l.reliefShadows, "Reliefs throw shadows of the main light on themselves.");
                }
                {
                    ui::propertyRow(tr("Decals"), tr("How many decals a view shows at most, the nearest ones (Decal components and Decals.Place together). 0: none."));
                    int decals = static_cast<int>(std::min<uint32_t>(l.maxDecals, INT_MAX));
                    if (ui::sliderInt("##maxDecals", &decals, 0, 4096, "%d", 0)) {
                        l.maxDecals = static_cast<uint32_t>(decals);
                        changed = true;
                    }
                    // (any power of two in the settings file; the list has the usual ones)
                    static const char* kDecalSize[] = {"64", "128", "256", "512", "1024", "2048", "4096"};
                    uint32_t size = std::clamp<uint32_t>(static_cast<uint32_t>(std::bit_width(std::max(l.decalResolution, 1u))) - 1, 6, 12) - 6;
                    const uint32_t before = size;
                    combo("Decal resolution", size, kDecalSize, 7,
                          "Pixels along a side of the pictures decals are drawn with: every map of their materials is brought to this size, and so are the patterns of lights (Cookie). Twice as many: sharper up close, "
                          "four times the memory (512: 1.3 MB a map).");
                    if (size != before) l.decalResolution = 64u << size;
                }
                ui::propertyRow(tr("Texture memory"),
                                tr("How much memory of the graphics card textures may take (texture streaming, Project Settings > Rendering). When the picture needs "
                                   "more, all textures are a little less sharp, those out of view first. 0: as much as the graphics card has."));
                {
                    int textures = static_cast<int>(std::min<uint32_t>(l.textureMemoryMB, INT_MAX));
                    if (ui::sliderInt("##textureMemory", &textures, 0, 16384, "%d MB", 0)) {
                        l.textureMemoryMB = static_cast<uint32_t>(textures);
                        changed = true;
                    }
                }
                check("Depth of field", l.depthOfField);
                check("Motion blur", l.motionBlur);
                ui::propertyRow(tr("Sky update frames"), tr("The sky's ambient light and reflections are refreshed over this many frames."));
                int frames = static_cast<int>(l.skyUpdateFrames);
                if (ui::sliderInt("##skyFrames", &frames, 1, 16, "%d", 1)) {
                    l.skyUpdateFrames = static_cast<uint32_t>(frames);
                    changed = true;
                }
                ui::propertyRow(tr("Contact shadow steps"),
                                tr("Contact shadows (Project Settings > Rendering > Shadows): ray-march steps per pixel. 0: off on this level."));
                int contactSteps = static_cast<int>(l.contactShadowSteps);
                if (ui::sliderInt("##contactSteps", &contactSteps, 0, 32, "%d", 0)) {
                    l.contactShadowSteps = static_cast<uint32_t>(contactSteps);
                    changed = true;
                }
                ui::propertyRow(tr("Model detail (pixels)"),
                                tr("Far models are drawn with fewer triangles, as long as their shape changes by less than this many pixels. "
                                   "Higher: faster. 0: always the full model."));
                if (ui::sliderFloat("##lodError", &l.lodPixelError, 0.0f, 8.0f, "%.2f", 0.0f)) changed = true;
                ui::propertyRow(tr("Effect particles"), tr("Visual effects spawn this share of their particles (fewer on weaker machines; above 1: more)."));
                if (ui::sliderFloat("##vfxSpawn", &l.vfxSpawnScale, 0.1f, 1.0f, "%.2f", 0.0f)) changed = true;
                ui::propertyRow(tr("Effect distance"), tr("Multiplies the effects' LOD Distance: how far away they still spawn all their particles."));
                if (ui::sliderFloat("##vfxDistance", &l.vfxDistanceScale, 0.1f, 4.0f, "%.2f", 0.01f)) changed = true;
                ui::propertyRow(tr("Effect particle budget"),
                                tr("Living particles of all effects before the farthest ones spawn fewer (0: no limit)."));
                int budget = static_cast<int>(std::min<uint32_t>(l.vfxParticleBudget, 1u << 30));
                if (ImGui::DragInt("##vfxBudget", &budget, 10000.0f, 0, 1 << 26)) {
                    l.vfxParticleBudget = static_cast<uint32_t>(std::max(budget, 0));
                    changed = true;
                }
                ui::propertyRow(tr("Particle lights"), tr("The most lights particles emit in a frame (Output Particle Light)."));
                int vfxLights = static_cast<int>(l.vfxMaxLights);
                if (ui::sliderInt("##vfxLights", &vfxLights, 256, 16384, "%d", 64, 1 << 22)) {
                    l.vfxMaxLights = static_cast<uint32_t>(vfxLights);
                    changed = true;
                }
                ui::endProperties();
            }
            ImGui::PopID();
        }
        if (remove >= 0) {
            rs.qualityLevels.erase(rs.qualityLevels.begin() + remove);
            rs.defaultQuality = std::min<uint32_t>(rs.defaultQuality, static_cast<uint32_t>(rs.qualityLevels.size() - 1));
            changed = true;
        }
        if (ui::button(tr("Add level"), ui::Icon::Plus)) {
            QualityLevel q;
            q.name = "Custom";
            rs.qualityLevels.push_back(q);
            changed = true;
        }
        ImGui::SameLine();
        if (ui::button(tr("Reset to defaults"))) {
            rs.qualityLevels = RenderingSettings::defaultQualityLevels();
            rs.defaultQuality = 2;
            changed = true;
        }
        if (changed) settings.set(rs);
        return changed;
    }

    // ================================================================ tools
    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "render_volume_profile",
            .title = "Read / change a volume profile",
            .description =
                "Volume profiles (.volume, package me.rendering) hold the post-processing, sky, fog and clouds of Volume entities: which "
                "parameters of which effects they override. Without 'set' / 'remove' this returns the profile's overrides as {effect: {param: "
                "value}} plus every effect and parameter that exists (kind, range, options, description). 'set' is {effect: {param: value}} "
                "(numbers, booleans, enum names like \"Automatic\", colors as linear [r, g, b], textures and lens flares as a path in the "
                "project or an asset id in hex, \"\" for none); 'remove' lists "
                "\"effect.param\" or \"effect\" to stop overriding. Volume entities reference profiles with the Volume component's 'profile' "
                "field; Entity > Volume creates them. Units: exposure in EV100, sky brightness in nits, distances in meters.",
            .input = ToolSchema()
                         .string("profile", "The profile: a path relative to the project (Assets/Volumes/Day.volume) or an asset id (hex)", true)
                         .object("set", "Overrides to add or change: {effect: {param: value}}")
                         .stringArray("remove", "Overrides to remove: \"bloom.intensity\" or a whole effect \"bloom\"")
                         .boolean("create", "Create the file when it does not exist (default false)"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return profileTool(args); },
        });
        tools.add({
            .name = "render_blend_shapes",
            .title = "Read / set blend shapes",
            .description =
                "Blend shapes (morph targets: faces, lip-sync, muscles) of an entity of the edited scene whose Model has them. Returns every "
                "shape by name with its weight as drawn. 'set' is {shape name: weight} (0 = plain model, 1 = the whole shape) and is kept in the "
                "entity's BlendShapes component, which is added when missing; null takes a shape back to the model file's weight. In C#: "
                "BlendShapes.Set (part of the entity, sent to players) and BlendShapeWeights.Set (this client only); in clips: tracks on "
                "MultiEngine.BlendShapes with the shape's name as the field.",
            .input = ToolSchema().integer("entity", "The entity with the Model", true).object("set", "Weights to change: {\"jawOpen\": 0.5, \"smile\": null}"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return blendShapesTool(args); },
        });
        tools.add({
            .name = "render_environment",
            .title = "What a camera sees (volumes)",
            .description = "The blended environment (exposure, tonemapping, bloom, sky, fog, clouds, ...) at a position of the edited scene "
                           "(default: the scene view camera), with the volumes that contribute and their weights. Values that differ from "
                           "the built-in defaults are listed as {effect: {param: value}}.",
            .input = ToolSchema().vec3("position", "World position in meters (default: the scene view camera)"),
            .readOnly = true,
            .handler = [this](const ToolArgs& args, ToolCall&) { return environmentTool(args); },
        });
        std::vector<std::string> looks;
        for (const Look& look : kLooks) looks.push_back(look.id);
        tools.add({
            .name = "render_look",
            .title = "Give the scene a ready-made look",
            .description =
                "Lights the edited scene with one of the ready-made looks: Day, Sunset and Night set the profile of the scene's global volume (a new "
                "one if there is none) to Assets/Volumes/<look>.volume (physically based sky, automatic exposure, tonemapping, ambient occlusion, "
                "bloom) and aim the sun to match (Night: a moon of 0.3 lux; a sun is added if there is none). Interior adds a box volume for a room: "
                "fit its Transform and size. A quick start for a scene that looks dark or flat; refine it with render_volume_profile.",
            .input = ToolSchema().choice("look", "The look", std::move(looks), true),
            .handler = [this](const ToolArgs& args, ToolCall&) { return lookTool(args); },
        });
    }

private:
    LensFlareEditor flares_;
    LensFlareEditor& flares() {
        flares_.attach(*context_, [this](const char* id, uint64_t& value, AssetType type) { return assetCombo(id, value, type); });
        return flares_;
    }

    char shapeFilter_[64] = {};
    struct Edit {
        VolumeProfile profile;
        bool dirty = false;
    };
    std::unordered_map<AssetId, Edit> edits_;

    Edit& editable(AssetId id) {
        auto it = edits_.find(id);
        if (it != edits_.end()) return it->second;
        Edit e;
        if (const AssetInfo* info = context_->assets().find(id)) readVolumeProfile(info->path, e.profile);
        return edits_.emplace(id, std::move(e)).first->second;
    }

    void changedProfile(AssetId id) {
        Edit& e = edits_[id];
        e.dirty = true;
        VolumeProfileCache::instance().put(id, e.profile);  // the views show it right away
    }

    fs::path createProfile(const fs::path& folder, const std::string& stem, const VolumeProfile& profile) {
        std::error_code ec;
        fs::create_directories(folder, ec);
        const fs::path file = uniqueFile(folder, stem, ".volume");
        std::string error;
        if (!writeVolumeProfile(file, profile, &error)) {
            logError("{}", error);
            return {};
        }
        context_->refreshAssets();
        return file;
    }

    // ---- render textures
    fs::path createRenderTexture(const fs::path& folder, const std::string& stem) {
        std::error_code ec;
        fs::create_directories(folder, ec);
        const fs::path file = uniqueFile(folder, stem, ".rendertexture");
        std::string error;
        if (!writeRenderTexture(file, RenderTextureAsset{}, &error)) {
            logError("{}", error);
            return {};
        }
        context_->refreshAssets();
        return file;
    }

    void renderTextureInspector(const AssetInfo& info) {
        RenderTextureAsset asset;
        std::string error;
        if (!readRenderTexture(info.path, asset, &error)) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error.c_str());
            return;
        }
        ui::hint(tr("A texture that a camera draws into every frame. Set it as the camera's Target Texture, then use it in a material "
                    "(a mirror, a monitor) or a UI image (a minimap)."));
        int size[2] = {static_cast<int>(asset.width), static_cast<int>(asset.height)};
        bool changed = false;
        if (ImGui::InputInt2(tr("Size"), size, ImGuiInputTextFlags_EnterReturnsTrue)) changed = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Width and height in pixels. Bigger is sharper and costs more: the camera draws them all."));
        static const int kSizes[] = {128, 256, 512, 1024, 2048};
        for (int s : kSizes) {
            ImGui::SameLine();
            const std::string label = std::to_string(s);
            if (ui::button(label.c_str(), ui::Icon::None)) {
                size[0] = size[1] = s;
                changed = true;
            }
        }
        if (changed) {
            asset.width = static_cast<uint32_t>(std::clamp(size[0], static_cast<int>(RenderTextureAsset::kMinSize), static_cast<int>(RenderTextureAsset::kMaxSize)));
            asset.height = static_cast<uint32_t>(std::clamp(size[1], static_cast<int>(RenderTextureAsset::kMinSize), static_cast<int>(RenderTextureAsset::kMaxSize)));
            if (!writeRenderTexture(info.path, asset, &error)) logError("{}", error);
        }
        // the cameras of the open scene that draw into it
        World& world = context_->editWorld();
        const ComponentId cameraId = context_->registry().idOf(kCameraName);
        int cameras = 0;
        if (cameraId != kInvalidComponent)
            for (EntityId e : world.entitiesWith(cameraId))
                if (const auto* c = static_cast<const Camera*>(world.get(cameraId, e)); c && c->targetTexture == info.id) ++cameras;
        ImGui::Spacing();
        if (cameras == 0) ui::hint(tr("No camera of the open scene draws into it."));
        else ImGui::TextUnformatted(trf("Cameras of the open scene that draw into it: {}", cameras).c_str());
        if (ui::button(tr("Create a Camera That Draws Into It"), ui::Icon::None)) {
            const EntityId e = context_->createEntity((pathToUtf8(info.path.stem()) + " Camera").c_str());
            if (e != kInvalidEntity && cameraId != kInvalidComponent) {
                if (auto* c = static_cast<Camera*>(world.add(cameraId, e))) c->targetTexture = info.id;
                world.add(context_->registry().idOf(kClientOnly), e);  // cameras are client-side
                context_->markSceneChanged();
            }
        }
    }

    void createVolume(VolumeShape shape, const char* name, bool outdoor) {
        const EntityId e = context_->createEntity(name);
        if (e == kInvalidEntity) return;
        World& world = context_->editWorld();
        const ComponentRegistry& reg = context_->registry();
        auto* v = static_cast<Volume*>(world.add(reg.idOf(kVolumeName), e));
        world.add(reg.idOf(kClientOnly), e);  // usually client-side (servers may own weather volumes)
        if (v) {
            v->shape = static_cast<uint32_t>(shape);
            if (shape != VolumeShape::Global) v->blendDistance = 2.0f;
            if (shape == VolumeShape::Sphere) v->size = {5, 5, 5};
            const fs::path file = createProfile(context_->project().root / "Assets" / "Volumes", name, outdoor ? outdoorPreset() : VolumeProfile{});
            if (!file.empty()) v->profile = context_->assets().ensure(file);
        }
        context_->markSceneChanged();
    }

    // ---- ready-made looks
    // The project's copy of a look's profile: Assets/Volumes/<look>.volume, added when the project has none (one made
    // before they came with the template). The project's own changes to it stay.
    AssetId lookProfile(const Look& look) {
        const std::string name = std::string(look.id) + ".volume";
        const fs::path file = context_->project().root / "Assets" / "Volumes" / name;
        std::error_code ec;
        if (!fs::exists(file, ec)) {
            fs::create_directories(file.parent_path(), ec);
            const fs::path source = context_->engineDir() / "templates" / "project" / "Assets" / "Volumes" / name;
            if (!fs::copy_file(source, file, ec)) {
                logError("{}", trf("Cannot copy {}: {}", pathToUtf8(source), ec.message()));
                return 0;
            }
            context_->refreshAssets();
        }
        return context_->assets().ensure(file);
    }

    // The volume gets the look's profile, the scene's sun its direction and light (a sun is added when there is none).
    // Returns the sun (kInvalidEntity: the look has none of its own). Components of `volume` may move in memory.
    // `world`: the edited scene, or a world of play mode shown in the inspector (there the sun must exist).
    EntityId applyLook(const Look& look, World& world, EntityId volume) {
        const ComponentRegistry& reg = world.registry();
        const AssetId profile = lookProfile(look);
        auto* v = static_cast<Volume*>(world.get(reg.idOf(kVolumeName), volume));
        if (!v || profile == 0) return kInvalidEntity;
        v->profile = profile;
        EntityId sun = kInvalidEntity;
        if (look.sun) {
            const ComponentId sunId = reg.idOf(kDirectionalLightName);
            if (const auto& suns = world.entitiesWith(sunId); !suns.empty()) sun = suns.front();
            if (sun == kInvalidEntity) {
                if (&world == &context_->editWorld()) sun = context_->createEntity("Sun");
                if (sun == kInvalidEntity) return sun;
                world.add(sunId, sun);
                if (auto* t = static_cast<Transform*>(world.get(reg.idOf(kTransformName), sun))) t->position.y += 10.0f;
                context_->selectEntity(volume);
            }
            if (auto* t = static_cast<Transform*>(world.get(reg.idOf(kTransformName), sun))) t->rotation = quatFromYawPitchRoll(look.yaw, look.pitch);
            if (auto* light = static_cast<DirectionalLight*>(world.get(sunId, sun))) {
                light->color = look.color;
                light->intensity = look.lux;
            }
        }
        if (&world == &context_->editWorld()) context_->markSceneChanged();
        return sun;
    }

    // The global volume a look replaces the profile of: the one under all others (weather, zones and effects are above it).
    EntityId baseVolume() {
        World& world = context_->editWorld();
        const ComponentId volumeId = context_->registry().idOf(kVolumeName);
        EntityId best = kInvalidEntity;
        float priority = 0.0f;
        for (EntityId e : world.entitiesWith(volumeId)) {
            const auto* v = static_cast<const Volume*>(world.get(volumeId, e));
            if (!v || v->shape != static_cast<uint32_t>(VolumeShape::Global)) continue;
            if (best == kInvalidEntity || v->priority < priority || (v->priority == priority && e < best)) {
                best = e;
                priority = v->priority;
            }
        }
        return best;
    }

    // Entity > Volume > a look, and the tool render_look. Returns the volume.
    EntityId addLook(const Look& look, EntityId* sun = nullptr) {
        if (context_->playSession()) return kInvalidEntity;
        World& world = context_->editWorld();
        const ComponentRegistry& reg = context_->registry();
        EntityId e = look.sun ? baseVolume() : kInvalidEntity;
        if (e == kInvalidEntity) {
            e = context_->createEntity(look.sun ? "Sky" : look.id);
            if (e == kInvalidEntity) return e;
            world.add(reg.idOf(kClientOnly), e);
            auto* v = static_cast<Volume*>(world.add(reg.idOf(kVolumeName), e));
            if (v && !look.sun) {
                v->shape = static_cast<uint32_t>(VolumeShape::Box);
                v->size = {8, 4, 8};
                v->blendDistance = 1.0f;
                v->priority = 1.0f;  // over the scene's sky
                if (auto* t = static_cast<Transform*>(world.get(reg.idOf(kTransformName), e))) t->position.y += v->size.y * 0.5f;
            }
        }
        const EntityId lookSun = applyLook(look, world, e);
        if (sun) *sun = lookSun;
        context_->selectEntity(e);
        return e;
    }

    // ---- widgets
    // Upscaler and frame generation of a quality level (docs/design/upscaling.md). What the packages in this editor can do
    // is known once a game view was drawn; a stored name stays, whatever runs here.
    bool upscalingFields(QualityLevel& l) {
        bool changed = false;
        const UpscalingInfo& info = upscalingInfo();
        struct Choice {
            const char* id;
            const char* name;
        };
        const auto choice = [&](const char* id, std::string& value, std::initializer_list<Choice> choices, const std::vector<UpscalingInfo::Entry>& known) {
            std::string shown = value;
            for (const Choice& c : choices)
                if (value == c.id) shown = tr(c.name);
            if (ImGui::BeginCombo(id, shown.c_str())) {
                for (const Choice& c : choices) {
                    if (ImGui::Selectable(tr(c.name), value == c.id) && value != c.id) {
                        value = c.id;
                        changed = true;
                    }
                    for (const UpscalingInfo::Entry& e : known)
                        if (e.id == c.id && !e.available && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("Not on this computer: {}", e.reason).c_str());
                }
                ImGui::EndCombo();
            }
        };
        ui::propertyRow(tr("Upscaler"), tr("Draws the scene smaller and lets the graphics card vendor's library make the full picture, in place of the anti-aliasing. "
                                           "Automatic: the best one for the player's card. Needs the packages NVIDIA DLSS, AMD FSR or Intel XeSS with their vendor files; "
                                           "where none runs, TAA upscales."));
        choice("##upscaler", l.upscaler, {{"", "Off"}, {"auto", "Automatic"}, {"dlss", "NVIDIA DLSS"}, {"fsr", "AMD FSR"}, {"xess", "Intel XeSS"}}, info.upscalers);
        if (!l.upscaler.empty()) {
            const char* names[] = {tr("Native (anti-aliasing only)"), tr("Quality (67%)"),           tr("Balanced (59%)"), tr("Performance (50%)"),
                                   tr("Ultra performance (33%)"),     tr("Custom (render scale)")};
            ui::propertyRow(tr("Upscaling quality"), tr("How large the scene is drawn, in percent of the screen's width and height."));
            int quality = static_cast<int>(l.upscaleQuality);
            if (ImGui::Combo("##upscaleQuality", &quality, names, 6)) {
                l.upscaleQuality = static_cast<UpscaleQuality>(quality);
                changed = true;
            }
            ui::propertyRow(tr("Upscaling sharpness"), tr("For upscalers that can sharpen the picture (FSR)."));
            changed |= ImGui::SliderFloat("##upscaleSharpness", &l.upscaleSharpness, 0.0f, 1.0f, "%.2f");
        }
        ui::propertyRow(tr("Generated frames"),
                        tr("New frames shown between two drawn ones (1: twice the frame rate). Smoother motion, not a faster answer to the player: best from 60 drawn "
                           "frames per second. The card may do fewer; only in the game's own window, not in the editor."));
        int frames = static_cast<int>(l.generatedFrames);
        if (ui::sliderInt("##generatedFrames", &frames, 0, 5, "%d", 0, 64)) {
            l.generatedFrames = static_cast<uint32_t>(frames);
            changed = true;
        }
        if (l.generatedFrames > 0) {
            ui::propertyRow(tr("Frame generator"), tr("Automatic: the one of the upscaler's vendor, else one that runs on the player's card."));
            choice("##frameGenerator", l.frameGenerator, {{"auto", "Automatic"}, {"dlss", "NVIDIA DLSS"}, {"fsr", "AMD FSR"}, {"xess", "Intel XeSS"}}, info.frameGenerators);
        }
        return changed;
    }

    bool profileField(const char* id, uint64_t& value) { return assetCombo(id, value, AssetType::VolumeProfile); }

    bool assetCombo(const char* id, uint64_t& value, AssetType type) {
        bool changed = false;
        const AssetInfo* current = value ? context_->assets().find(value) : nullptr;
        const std::string label = current ? current->path.filename().string() : (value ? tr("(missing)") : tr("None"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo(id, label.c_str())) {
            if (ImGui::Selectable(tr("None"), value == 0)) {
                value = 0;
                changed = true;
            }
            for (const AssetInfo* info : context_->assets().all()) {
                if (info->type != type) continue;
                if (ImGui::Selectable(info->relative.c_str(), info->id == value)) {
                    value = info->id;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                const AssetId dropped = *static_cast<const AssetId*>(p->Data);
                if (const AssetInfo* info = context_->assets().find(dropped); info && info->type == type) {
                    value = dropped;
                    changed = true;
                }
            }
            ImGui::EndDragDropTarget();
        }
        return changed;
    }

    // One parameter's value widget. Returns true when the value changed.
    bool valueWidget(const EnvironmentParam& p, EnvValue& v) {
        const char* id = "##v";
        switch (p.kind) {
            case EnvParamKind::Float: {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (p.max > p.min) {
                    const ImGuiSliderFlags flags = p.logarithmic ? ImGuiSliderFlags_Logarithmic : 0;
                    return ImGui::SliderFloat(id, &v.f[0], p.min, p.max, std::abs(p.max) >= 1000 ? "%.0f" : "%.3f", flags);
                }
                return ImGui::DragFloat(id, &v.f[0], 0.01f);
            }
            case EnvParamKind::Int: ImGui::SetNextItemWidth(-FLT_MIN); return ImGui::DragInt(id, &v.i, 0.1f);
            case EnvParamKind::Bool: {
                bool b = v.i != 0;
                if (!ImGui::Checkbox(id, &b)) return false;
                v.i = b ? 1 : 0;
                return true;
            }
            case EnvParamKind::Enum: {
                std::vector<const char*> names;
                for (const char* o : p.options) names.push_back(tr(o));
                ImGui::SetNextItemWidth(-FLT_MIN);
                return ImGui::Combo(id, &v.i, names.data(), static_cast<int>(names.size()));
            }
            case EnvParamKind::Color:
            case EnvParamKind::HdrColor: {
                float c[3] = {toSrgb(v.f[0]), toSrgb(v.f[1]), toSrgb(v.f[2])};
                ImGui::SetNextItemWidth(-FLT_MIN);
                const ImGuiColorEditFlags flags = p.kind == EnvParamKind::HdrColor ? ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float : 0;
                if (!ImGui::ColorEdit3(id, c, flags)) return false;
                for (int i = 0; i < 3; ++i) v.f[i] = toLinear(c[i]);
                return true;
            }
            case EnvParamKind::Trackball: {
                float c[3] = {toSrgb(v.f[0]), toSrgb(v.f[1]), toSrgb(v.f[2])};
                bool changed = false;
                if (ImGui::ColorEdit3("##c", c, ImGuiColorEditFlags_NoInputs)) {
                    for (int i = 0; i < 3; ++i) v.f[i] = toLinear(c[i]);
                    changed = true;
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-FLT_MIN);
                changed |= ImGui::SliderFloat("##w", &v.f[3], p.min < p.max ? p.min : -1.0f, p.min < p.max ? p.max : 1.0f, "%.2f");
                return changed;
            }
            case EnvParamKind::Vec2: ImGui::SetNextItemWidth(-FLT_MIN); return ImGui::DragFloat2(id, v.f.data(), 0.01f, p.min, p.max);
            case EnvParamKind::Vec3: ImGui::SetNextItemWidth(-FLT_MIN); return ImGui::DragFloat3(id, v.f.data(), 0.01f, p.min, p.max);
            case EnvParamKind::Texture: return assetCombo(id, v.asset, AssetType::Texture);
            case EnvParamKind::LensFlare: return assetCombo(id, v.asset, AssetType::LensFlare);
        }
        return false;
    }

    // ---- the profile inspector
    void profileInspector(const AssetInfo& info) {
        Edit& edit = editable(info.id);
        VolumeProfile& p = edit.profile;
        const auto& effects = environmentEffects();
        const auto& params = environmentParams();
        const EnvironmentSettings defaults;
        ui::hint(tr("A volume profile overrides parameters of effects. Volume entities that use it blend it into the cameras they reach."));
        int removeEffect = -1;
        for (size_t e = 0; e < effects.size(); ++e) {
            const auto effect = static_cast<uint16_t>(e);
            if (!p.hasEffect(effect)) continue;
            ImGui::PushID(static_cast<int>(e));
            bool active = p.effectActive(effect);
            const ui::HeaderResult h = ui::sectionHeader(tr(effects[e].label), ui::Icon::Gear, tr(effects[e].group), true);
            if (h.menu) ImGui::OpenPopup("effectMenu");
            if (ImGui::BeginPopup("effectMenu")) {
                if (ImGui::MenuItem(active ? tr("Switch off") : tr("Switch on"))) {
                    p.setEffectActive(effect, !active);
                    changedProfile(info.id);
                }
                if (ImGui::MenuItem(tr("Override all"))) {
                    for (size_t i = 0; i < params.size(); ++i)
                        if (params[i].effect == effect && !p.has(static_cast<uint16_t>(i)))
                            p.set(static_cast<uint16_t>(i), getEnvironmentValue(defaults, params[i]));
                    changedProfile(info.id);
                }
                if (ImGui::MenuItem(tr("Remove"))) removeEffect = static_cast<int>(e);
                ImGui::EndPopup();
            }
            if (ImGui::IsItemHovered() && effects[e].description) ImGui::SetTooltip("%s", tr(effects[e].description));
            if (h.open) {
                if (ImGui::Checkbox(tr("Active"), &active)) {
                    p.setEffectActive(effect, active);
                    changedProfile(info.id);
                }
                ImGui::BeginDisabled(!active);
                if (ui::beginProperties("##params")) {
                    for (size_t i = 0; i < params.size(); ++i) {
                        const EnvironmentParam& param = params[i];
                        if (param.effect != effect) continue;
                        const auto index = static_cast<uint16_t>(i);
                        ImGui::PushID(static_cast<int>(i));
                        ui::propertyRow(tr(param.label), param.tooltip && *param.tooltip ? tr(param.tooltip) : nullptr);
                        bool overridden = p.has(index);
                        if (ImGui::Checkbox("##o", &overridden)) {
                            if (overridden) p.set(index, getEnvironmentValue(defaults, param));
                            else p.clear(index);
                            changedProfile(info.id);
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Override: this profile sets the value"));
                        ImGui::SameLine();
                        EnvValue v = overridden ? p.find(index)->value : getEnvironmentValue(defaults, param);
                        ImGui::BeginDisabled(!overridden);
                        if (valueWidget(param, v) && overridden) {
                            p.set(index, v);
                            changedProfile(info.id);
                        }
                        ImGui::EndDisabled();
                        ImGui::PopID();
                    }
                    ui::endProperties();
                }
                ImGui::EndDisabled();
            }
            ImGui::PopID();
        }
        if (removeEffect >= 0) {
            p.removeEffect(static_cast<uint16_t>(removeEffect));
            changedProfile(info.id);
        }
        ImGui::Spacing();
        if (ui::button(tr("Add Override"), ui::Icon::Plus, nullptr, false, -FLT_MIN)) ImGui::OpenPopup("addEffect");
        if (ImGui::BeginPopup("addEffect")) {
            std::map<std::string, std::vector<size_t>> groups;
            for (size_t e = 0; e < effects.size(); ++e) groups[effects[e].group].push_back(e);
            for (const auto& [group, list] : groups) {
                if (!ImGui::BeginMenu(tr(group.c_str()))) continue;
                for (size_t e : list) {
                    const bool present = p.hasEffect(static_cast<uint16_t>(e));
                    if (ImGui::MenuItem(tr(effects[e].label), nullptr, false, !present)) {
                        // the effect's switch / mode (its first parameter) is overridden so it shows up
                        for (size_t i = 0; i < params.size(); ++i)
                            if (params[i].effect == e) {
                                p.set(static_cast<uint16_t>(i), getEnvironmentValue(defaults, params[i]));
                                break;
                            }
                        changedProfile(info.id);
                    }
                    if (ImGui::IsItemHovered() && effects[e].description) ImGui::SetTooltip("%s", tr(effects[e].description));
                }
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
    }

    // ---- tools
    const AssetInfo* findAsset(const std::string& ref) {
        AssetDatabase& assets = context_->assets();
        if (AssetId id = AssetDatabase::idFromString(ref)) {
            if (const AssetInfo* info = assets.find(id)) return info;
        }
        return assets.findByPath(context_->project().root / ref);
    }

    static nlohmann::json describeParams() {
        nlohmann::json effects = nlohmann::json::object();
        for (const EnvironmentParam& p : environmentParams()) {
            const EnvironmentEffect& e = environmentEffects()[p.effect];
            nlohmann::json& effect = effects[e.id];
            if (!effect.contains("description")) effect["description"] = e.description;
            static const char* kKinds[] = {"float", "int", "bool", "enum", "color", "hdrColor", "trackball", "vec2", "vec3", "texture", "lensFlare"};
            nlohmann::json d = {{"kind", kKinds[static_cast<size_t>(p.kind)]},
                                {"default", environmentValueToJson(p, getEnvironmentValue(EnvironmentSettings{}, p))}};
            if (p.max > p.min) d["range"] = {p.min, p.max};
            if (!p.options.empty()) d["options"] = p.options;
            if (p.tooltip && *p.tooltip) d["description"] = p.tooltip;
            effect["params"][p.id] = d;
        }
        return effects;
    }

    ToolResult blendShapesTool(const ToolArgs& args) {
        World& world = context_->editWorld();
        const EntityId e = static_cast<EntityId>(args.integer("entity"));
        if (!world.alive(e)) throw ToolError("no entity " + std::to_string(e) + " in the open scene");
        const ComponentId id = world.registry().idOf(kBlendShapesName);
        const auto* model = static_cast<const Model*>(world.get(world.registry().idOf(kModelName), e));
        const std::shared_ptr<const BlendShapeSet> shapes = model ? blendShapesOf(model->mesh) : nullptr;
        if (!shapes) throw ToolError(model ? "the entity's model has no blend shapes, or it was not drawn yet (look at it in the scene view)" : "the entity has no Model");
        if (args.has("set")) {
            const nlohmann::json& set = args.get("set");
            if (!set.is_object()) throw ToolError("set is {\"shape name\": weight}");
            for (const auto& [name, weight] : set.items()) {
                if (shapes->find(blendShapeHash(name)) < 0) throw ToolError("the model has no shape '" + name + "'");
                if (!weight.is_number() && !weight.is_null()) throw ToolError("the weight of '" + name + "' must be a number or null");
            }
            auto* own = static_cast<BlendShapes*>(world.get(id, e));
            if (!own) own = static_cast<BlendShapes*>(world.add(id, e));
            for (const auto& [name, weight] : set.items()) {
                if (weight.is_null()) own->clear(blendShapeHash(name));
                else if (!own->set(blendShapeHash(name), weight.get<float>()))
                    throw ToolError("a BlendShapes component holds " + std::to_string(BlendShapes::kSlots) + " weights; the rest can be set by clips and from C#");
            }
            context_->markSceneChanged();
        }
        const auto* own = static_cast<const BlendShapes*>(world.get(id, e));
        nlohmann::json out = nlohmann::json::object();
        for (const std::string& name : shapes->names) out[name] = BlendShapeWeights::instance().weightOf(&world, e, *shapes, own, blendShapeHash(name));
        return ToolResult::json({{"entity", e}, {"shapes", std::move(out)}});
    }

    ToolResult profileTool(const ToolArgs& args) {
        const std::string ref = args.string("profile");
        const AssetInfo* info = findAsset(ref);
        if (!info && args.boolean("create", false)) {
            fs::path file = context_->project().root / ref;
            if (file.extension() != ".volume") file += ".volume";
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
            if (!writeVolumeProfile(file, VolumeProfile{})) throw ToolError("cannot create " + file.string());
            context_->refreshAssets();
            info = context_->assets().findByPath(file);
        }
        if (!info || info->type != AssetType::VolumeProfile) throw ToolError("no volume profile '" + ref + "' (pass create: true to make one)");
        Edit& edit = editable(info->id);
        VolumeProfile& p = edit.profile;
        bool changed = false;
        std::vector<std::string> problems;
        if (const nlohmann::json& set = args.get("set"); set.is_object()) {
            for (const auto& [effectId, values] : set.items()) {
                if (!values.is_object()) continue;
                for (const auto& [paramId, value] : values.items()) {
                    if (paramId == "active") {
                        const int e = findEnvironmentEffect(effectId);
                        if (e >= 0 && value.is_boolean()) {
                            p.setEffectActive(static_cast<uint16_t>(e), value.get<bool>());
                            changed = true;
                        }
                        continue;
                    }
                    const int i = findEnvironmentParam(effectId, paramId);
                    if (i < 0) {
                        problems.push_back("unknown parameter " + effectId + "." + paramId);
                        continue;
                    }
                    const EnvironmentParam& param = environmentParams()[static_cast<size_t>(i)];
                    EnvValue v = getEnvironmentValue(EnvironmentSettings{}, param);
                    const bool asset = param.kind == EnvParamKind::Texture || param.kind == EnvParamKind::LensFlare;
                    // a path or an id; "" and an id of zeros are none
                    if (asset && value.is_string() && value.get_ref<const std::string&>().find_first_not_of('0') != std::string::npos) {
                        const AssetInfo* used = findAsset(value.get<std::string>());
                        if (!used) {
                            problems.push_back("no asset '" + value.get<std::string>() + "' for " + effectId + "." + paramId);
                            continue;
                        }
                        v.asset = used->id;
                    } else if (!environmentValueFromJson(param, value, v)) {
                        problems.push_back("bad value for " + effectId + "." + paramId);
                        continue;
                    }
                    p.set(static_cast<uint16_t>(i), v);
                    changed = true;
                }
            }
        }
        for (const std::string& r : args.strings("remove")) {
            if (const int i = findEnvironmentParam(r); i >= 0) p.clear(static_cast<uint16_t>(i));
            else if (const int e = findEnvironmentEffect(r); e >= 0) p.removeEffect(static_cast<uint16_t>(e));
            else problems.push_back("unknown " + r);
            changed = true;
        }
        if (changed) {
            std::string error;
            if (!writeVolumeProfile(info->path, p, &error)) throw ToolError(error);
            VolumeProfileCache::instance().put(info->id, p);
        }
        nlohmann::json out = {{"profile", info->relative}, {"id", AssetDatabase::idToString(info->id)}, {"overrides", p.write()["effects"]}};
        if (!problems.empty()) out["problems"] = problems;
        if (!changed) out["available"] = describeParams();
        return ToolResult::json(out);
    }

    ToolResult lookTool(const ToolArgs& args) {
        const std::string id = args.string("look");
        const Look* look = nullptr;
        for (const Look& l : kLooks)
            if (id == l.id) look = &l;
        if (!look) throw ToolError("unknown look '" + id + "'");
        EntityId sun = kInvalidEntity;
        const EntityId volume = addLook(*look, &sun);
        if (volume == kInvalidEntity) throw ToolError("the scene cannot be edited now (play mode, or no project is open)");
        const auto* v = static_cast<const Volume*>(context_->editWorld().get(context_->registry().idOf(kVolumeName), volume));
        const AssetInfo* info = v ? context_->assets().find(v->profile) : nullptr;
        if (!info) throw ToolError("the look's profile could not be added to Assets/Volumes (see the console)");
        nlohmann::json out = {{"volume", volume}, {"profile", info->relative}};
        if (sun != kInvalidEntity) out["sun"] = sun;
        return ToolResult::json(out);
    }

    ToolResult environmentTool(const ToolArgs& args) {
        World* world = context_->viewedWorld();
        if (!world) throw ToolError("no scene is open");
        const RenderingSettings& rs = context_->projectSettings().get<RenderingSettings>();
        Vec3 position = args.vec3("position", Vec3{0, 0, 0});
        EnvironmentSettings env;
        VolumeProfileCache& cache = VolumeProfileCache::instance();
        if (const VolumeProfile* p = cache.get(rs.defaultVolumeProfile)) applyVolumeProfile(env, *p, 1.0f);
        nlohmann::json contributing = nlohmann::json::array();
        const ComponentRegistry& reg = world->registry();
        const ComponentId volumeId = reg.idOf(kVolumeName), transformId = reg.idOf(kTransformName);
        struct Hit {
            float priority;
            EntityId e;
            float w;
            const VolumeProfile* p;
        };
        std::vector<Hit> hits;
        if (volumeId != kInvalidComponent)
            for (EntityId e : world->entitiesWith(volumeId)) {
                const auto* v = static_cast<const Volume*>(world->get(volumeId, e));
                const auto* t = static_cast<const Transform*>(world->get(transformId, e));
                if (!v || !t) continue;
                const float w = volumeWeight(*v, *t, position);
                const VolumeProfile* p = cache.get(v->profile);
                if (w > 0 && p) hits.push_back({v->priority, e, w, p});
                contributing.push_back({{"entity", e}, {"weight", w}, {"priority", v->priority},
                                        {"profile", v->profile ? context_->assets().displayName(v->profile) : std::string()}});
            }
        std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.priority != b.priority ? a.priority < b.priority : a.e < b.e; });
        for (const Hit& h : hits) applyVolumeProfile(env, *h.p, h.w);
        nlohmann::json differs = nlohmann::json::object();
        const EnvironmentSettings defaults;
        for (const EnvironmentParam& p : environmentParams()) {
            const nlohmann::json a = environmentValueToJson(p, getEnvironmentValue(env, p)), b = environmentValueToJson(p, getEnvironmentValue(defaults, p));
            if (a != b) differs[environmentEffects()[p.effect].id][p.id] = a;
        }
        return ToolResult::json({{"position", {position.x, position.y, position.z}}, {"volumes", contributing}, {"environment", differs}});
    }
};

std::unique_ptr<EditorPackage> createRenderingEditor() { return std::make_unique<RenderingEditor>(); }

}  // namespace me::editor
