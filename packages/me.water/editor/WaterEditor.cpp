// Editor side of package me.water: Entity > Water (Ocean, Lake, River), inspector widgets and
// tooltips, the extent of lakes and rivers (and a river's flow) drawn in the scene view.
#include <cmath>
#include <memory>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/water/WaterComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

class WaterEditor final : public EditorPackage {
public:
    void drawMenu(Menu menu) override {
        if (menu != Menu::Entity) return;
        if (!ImGui::BeginMenu(tr("Water"))) return;
        if (ImGui::MenuItem(tr("Ocean"))) create(WaterType::Ocean, "Ocean");
        if (ImGui::MenuItem(tr("Lake"))) create(WaterType::Lake, "Lake");
        if (ImGui::MenuItem(tr("River"))) create(WaterType::River, "River");
        ImGui::EndMenu();
    }

    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        static const std::vector<const char*> kTypes = {"Ocean", "River", "Lake"};
        if (c.name == kWaterSurfaceName) {
            const auto* s = reinterpret_cast<const WaterSurface*>(data);
            const bool ocean = s && s->type == static_cast<uint32_t>(WaterType::Ocean);
            const bool river = s && s->type == static_cast<uint32_t>(WaterType::River);
            if (f.name == "type") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = kTypes;
                out.tooltip = "Ocean: everywhere, at the Transform's height. Lake / River: inside a box (Size), placed and turned by the Transform.";
            } else if (f.name == "size") {
                out.kind = ocean ? FieldWidget::Kind::Hidden : FieldWidget::Kind::Default;
                out.tooltip = "Meters: width (x), depth below the surface (y), length (z). Waves calm down near the edges.";
            } else if (f.name == "windSpeed") {
                out.min = 0.0f;
                out.max = 40.0f;
                out.tooltip = "m/s. Stronger wind, longer and higher waves (open sea ~5..20). Lakes and rivers get smaller waves for the same wind.";
            } else if (f.name == "windDirection") {
                out.kind = FieldWidget::Kind::Default;
                out.tooltip = "Degrees: 0 = towards +X, 90 = towards +Z.";
            } else if (f.name == "amplitude") {
                out.min = 0.0f;
                out.max = 4.0f;
                out.tooltip = "Multiplier of the wave height (0 = flat).";
            } else if (f.name == "choppiness") {
                out.kind = FieldWidget::Kind::Slider;
                out.min = 0.0f;
                out.max = 2.0f;
                out.tooltip = "Sharper crests and wider troughs.";
            } else if (f.name == "currentSpeed") {
                out.kind = river ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
                out.tooltip = "m/s along the Transform's forward axis (-Z): carries the waves, floating bodies and foam.";
            } else if (f.name == "seed") {
                out.tooltip = "Another pattern of the same waves.";
            } else if (f.name == "scatteringColor") {
                out.kind = FieldWidget::Kind::Color;
                out.tooltip = "The color of deep water (light scattered inside it).";
            } else if (f.name == "absorptionDistance") {
                out.min = 0.1f;
                out.max = 100.0f;
                out.tooltip = "Meters you can see into the water: clear tropical sea ~20, a lake ~5, a muddy river ~1.";
            } else if (f.name == "smoothness" || f.name == "foam" || f.name == "caustics") {
                out.kind = FieldWidget::Kind::Slider;
                out.min = 0.0f;
                out.max = 1.0f;
            } else if (f.name == "refraction") {
                out.kind = FieldWidget::Kind::Slider;
                out.min = 0.0f;
                out.max = 1.0f;
                out.tooltip = "How much the waves bend what is seen through them.";
            } else if (f.name == "shoreFoam") {
                out.min = 0.0f;
                out.max = 10.0f;
                out.tooltip = "Meters of foam where the water touches objects and the shore.";
            } else {
                return false;
            }
            return true;
        }
        if (c.name == kBuoyancyName) {
            if (f.name == "volume") out.tooltip = "m³ of water the body displaces when fully under water (1000 kg of lift per m³).";
            else if (f.name == "height") out.tooltip = "Meters: how tall the body is (the part under water lifts).";
            else if (f.name == "offset") out.tooltip = "Where the force acts, from the Transform's position (lower = more stable).";
            else if (f.name == "drag") out.tooltip = "kg/s: how strongly the water slows the body (relative to the current).";
            else return false;
            return true;
        }
        return false;
    }

    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world) return;
        const ComponentRegistry& reg = view.world->registry();
        const ComponentId waterId = reg.idOf(kWaterSurfaceName), transformId = reg.idOf(kTransformName);
        if (waterId == kInvalidComponent || transformId == kInvalidComponent) return;
        for (EntityId e : view.world->entitiesWith(waterId)) {
            const auto* s = static_cast<const WaterSurface*>(view.world->get(waterId, e));
            const auto* t = static_cast<const Transform*>(view.world->get(transformId, e));
            if (!s || !t || s->type == static_cast<uint32_t>(WaterType::Ocean)) continue;
            const ImU32 color = e == view.selected ? ui::accentColor() : ui::overlayColor(ui::Hue::Blue, 0.47f);
            const float yaw = yawOf(t->rotation);
            const Vec3 r{std::cos(yaw), 0.0f, -std::sin(yaw)}, z{std::sin(yaw), 0.0f, std::cos(yaw)};
            const float hx = std::abs(s->size.x) * 0.5f, hz = std::abs(s->size.z) * 0.5f, depth = std::abs(s->size.y);
            auto at = [&](float x, float y, float zz) { return t->position + r * x + Vec3{0, y, 0} + z * zz; };
            const Vec3 top[4] = {at(-hx, 0, -hz), at(hx, 0, -hz), at(hx, 0, hz), at(-hx, 0, hz)};
            for (int i = 0; i < 4; ++i) {
                view.line(top[i], top[(i + 1) % 4], color);
                view.line(top[i], top[i] - Vec3{0, depth, 0}, color);
                view.line(top[i] - Vec3{0, depth, 0}, top[(i + 1) % 4] - Vec3{0, depth, 0}, color);
            }
            if (s->type == static_cast<uint32_t>(WaterType::River) && s->currentSpeed != 0.0f) {
                const float len = std::min(hz, 2.0f + std::abs(s->currentSpeed) * 2.0f) * (s->currentSpeed > 0 ? 1.0f : -1.0f);
                const Vec3 a = at(0, 0.05f, len * 0.5f), b = at(0, 0.05f, -len * 0.5f);
                view.line(a, b, color);
                view.line(b, at(-0.5f, 0.05f, -len * 0.5f + (len > 0 ? 1.0f : -1.0f)), color);
                view.line(b, at(0.5f, 0.05f, -len * 0.5f + (len > 0 ? 1.0f : -1.0f)), color);
            }
        }
    }

private:
    void create(WaterType type, const char* name) {
        const EntityId e = context_->createEntity(name);
        World& world = context_->editWorld();
        auto* s = static_cast<WaterSurface*>(world.add(context_->registry().idOf(kWaterSurfaceName), e));
        if (s) {
            *s = WaterSurface{};
            s->type = static_cast<uint32_t>(type);
            if (type == WaterType::River) {
                s->size = {12.0f, 3.0f, 80.0f};
                s->currentSpeed = 1.5f;
                s->windSpeed = 4.0f;
                s->absorptionDistance = 2.5f;
                s->scatteringColor = 0xFF4A6A2Eu;  // greener
            } else if (type == WaterType::Lake) {
                s->size = {60.0f, 8.0f, 60.0f};
                s->windSpeed = 5.0f;
                s->absorptionDistance = 5.0f;
            }
        }
        context_->markSceneChanged();
    }
};

}  // namespace

std::unique_ptr<EditorPackage> createWaterEditor() { return std::make_unique<WaterEditor>(); }

}  // namespace me::editor
