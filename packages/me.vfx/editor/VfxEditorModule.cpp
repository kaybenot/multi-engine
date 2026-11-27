// VFX Graph (editor part of package me.vfx): GPU particle effects edited as node graphs.
//
//   .vfx   edited in the VFX Graph window, compiled to Library/Imported/<id>.vfxc (what the
//          VisualEffect component and VisualEffects.PlayOneShot play, in the editor and in games)
//
// Create > Visual Effect offers templates (fire, smoke, sparks, explosion, rain, ...): a working
// effect to start from. Entity > Effects > Visual Effect adds an entity playing one.
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <set>

#include "CustomNodes.h"
#include "VfxCompiler.h"
#include "VfxGraphEditor.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"
#include "me/vfx/VfxComponents.h"
#include "me/world/World.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::vfxgraph;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

class VfxEditorModule final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        registerVfxNodes(shadergraph::NodeLibrary::instance());
        rescanNodes();
    }

    void detach() override {
        for (auto& g : editors_)
            if (g->dirty()) {
                g->save();
                logInfo("{}", trf("Visual effect saved on close: {}", g->title()));
            }
        editors_.clear();
    }

    void update(float dt) override { time_ += dt; }

    // ------------------------------------------------------------------ import
    bool importsFile(const fs::path& file) const override { return AssetDatabase::typeFromExtension(file) == AssetType::VisualEffect; }

    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override {
        std::vector<AssetId> changed = importAssetsWork(assets, force);
        assetsImported(changed);
        return changed;
    }
    bool importsOnWorker() const override { return true; }
    std::vector<AssetId> importAssetsWork(AssetDatabase& assets, bool force) override {
        rescanNodes();  // effects may use the project's custom Slang nodes
        return importOutdatedEffects(assets, force);
    }
    void assetsImported(const std::vector<AssetId>& changed) override {
        if (!changed.empty()) {
            for (AssetId id : changed) context_->renderer().invalidateAsset(id);
            cached_.clear();
        }
        for (auto& e : editors_) e->onAssetsChanged();
    }

    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::FilesChanged) rescanNodes();
    }

    // ------------------------------------------------------------------ files
    bool openAsset(const AssetInfo& asset) override {
        if (asset.type != AssetType::VisualEffect) return false;
        openEditor(asset.id);
        return true;
    }

    void drawCreateMenu(const fs::path& folder) override {
        if (ImGui::BeginMenu(tr("Visual Effect"))) {
            for (const TemplateInfo& t : templates()) {
                if (ImGui::MenuItem(tr(t.name))) createEffect(folder, t);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(t.description));
            }
            ImGui::EndMenu();
        }
    }

    void drawFileContextMenu(const AssetInfo& asset) override {
        if (asset.type != AssetType::VisualEffect) return;
        if (ImGui::MenuItem(tr("Open VFX Graph"))) openEditor(asset.id);
        if (ImGui::MenuItem(tr("Add to the scene"))) createEntity(asset.id);
        if (ImGui::MenuItem(tr("Recompile"))) {
            std::error_code ec;
            fs::remove(context_->assets().importedPath(asset.id, ".vfxc"), ec);
            context_->refreshAssets();
        }
    }

    void drawMenu(Menu menu) override {
        if (menu == Menu::Entity && ImGui::BeginMenu(tr("Effects"))) {
            if (ImGui::MenuItem(tr("Visual Effect"))) createEntity(0);
            ImGui::SetItemTooltip("%s", tr("An entity playing a VFX Graph (pick the .vfx in its Visual Effect component)."));
            ImGui::EndMenu();
        }
    }

    // ------------------------------------------------------------------ windows
    void drawWindows() override {
        for (auto it = editors_.begin(); it != editors_.end();) {
            if ((*it)->draw()) ++it;
            else it = editors_.erase(it);
        }
    }

    bool wantsShortcuts() const override {
        return std::any_of(editors_.begin(), editors_.end(), [](const auto& e) { return e->focused(); });
    }

    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) override {
        for (auto& e : editors_) e->renderOffscreen(cmd, frameIndex, time_);
    }

    std::string statusText() const override {
        const render::SceneRenderer::EffectStats s = context_->renderer().effectStats();
        if (!s.effects) return {};
        return trf("VFX: {} effects, {} particles", s.effects, s.particles);
    }

    // ------------------------------------------------------------------ inspector
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* /*data*/, FieldWidget& out) override {
        if (c.name != kVisualEffectName) return false;
        if (f.name == "flags" || f.name == "restart" || f.name == "properties") {
            out.kind = FieldWidget::Kind::Hidden;  // drawComponentExtras: checkboxes, a button, the effect's properties
            return true;
        }
        if (f.name == "asset") {
            out.label = "Effect";
            out.tooltip = TR_NOOP("The .vfx to play (Create > Visual Effect makes one from a template).");
            return true;
        }
        if (f.name == "playRate") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.0f;
            out.max = 4.0f;
            out.tooltip = TR_NOOP("Simulation speed: 0.5 = slow motion, 2 = twice as fast.");
            return true;
        }
        if (f.name == "seed") {
            out.tooltip = TR_NOOP("0: different particles every time it plays. Any other number: the same particles every time.");
            return true;
        }
        return false;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name != kVisualEffectName) return false;
        auto* fx = static_cast<VisualEffect*>(world.get(c.id, e));
        if (!fx) return false;
        bool changed = false;
        auto flag = [&](const char* label, uint32_t bit, const char* tooltip) {
            bool on = (fx->flags & bit) != 0;
            if (ImGui::Checkbox(tr(label), &on)) {
                fx->flags = on ? fx->flags | bit : fx->flags & ~bit;
                changed = true;
            }
            ImGui::SetItemTooltip("%s", tr(tooltip));
        };
        flag(TR_NOOP("Stopped"), kVfxStopped, TR_NOOP("Spawning stopped (OnStop); the particles alive finish their life. Clear it to play again."));
        ImGui::SameLine();
        flag(TR_NOOP("Paused"), kVfxPaused, TR_NOOP("The simulation is frozen."));
        ImGui::SameLine();
        if (ui::button(tr("Restart"))) {
            ++fx->restart;
            fx->flags &= ~kVfxStopped;
            changed = true;
        }
        const AssetInfo* info = fx->asset ? context_->assets().find(fx->asset) : nullptr;
        if (!info) {
            ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Warn), "%s", tr("Choose a visual effect (.vfx)."));
            return changed;
        }
        ImGui::SameLine();
        if (ui::button(tr("Open VFX Graph"))) openEditor(info->id);
        const std::string error = context_->renderer().effectError(info->id);
        if (!error.empty()) ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", error.c_str());

        // exposed properties: values per entity, kept in `properties` ("Rate=40;Color=1,0.5,0.2,1")
        const vfx::CompiledEffect* effect = compiled(info->id);
        if (!effect) {
            ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", tr("Not compiled (errors?): open it to see them."));
            return changed;
        }
        vfx::PropertyOverrides overrides = vfx::parseOverrides(fx->properties);
        bool any = false, edited = false;
        for (const ShaderProperty& p : effect->properties) {
            if (!p.exposed || p.type == ShaderPropertyType::Texture2D) continue;
            if (!any) ImGui::SeparatorText(tr("Effect properties"));
            any = true;
            std::array<float, 4> v = p.value;
            bool overridden = false;
            for (const auto& [name, value] : overrides)
                if (name == p.name || name == p.reference) v = value, overridden = true;
            ImGui::PushID(p.reference.c_str());
            bool edit = false;
            switch (p.type) {
                case ShaderPropertyType::Float:
                    edit = p.slider ? ImGui::SliderFloat(p.name.c_str(), &v[0], p.rangeMin, p.rangeMax) : ImGui::DragFloat(p.name.c_str(), &v[0], 0.01f);
                    break;
                case ShaderPropertyType::Vector2: edit = ImGui::DragFloat2(p.name.c_str(), v.data(), 0.01f); break;
                case ShaderPropertyType::Vector3: edit = ImGui::DragFloat3(p.name.c_str(), v.data(), 0.01f); break;
                case ShaderPropertyType::Vector4: edit = ImGui::DragFloat4(p.name.c_str(), v.data(), 0.01f); break;
                case ShaderPropertyType::Color:
                    edit = ImGui::ColorEdit4(p.name.c_str(), v.data(), p.hdr ? (ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float) : 0);
                    break;
                case ShaderPropertyType::Int: {
                    int i = static_cast<int>(v[0]);
                    if ((edit = ImGui::DragInt(p.name.c_str(), &i))) v[0] = static_cast<float>(i);
                    break;
                }
                case ShaderPropertyType::Bool: {
                    bool b = v[0] != 0;
                    if ((edit = ImGui::Checkbox(p.name.c_str(), &b))) v[0] = b ? 1.0f : 0.0f;
                    break;
                }
                default: break;
            }
            if (edit) {
                // keyed by the shortest name (the field holds 63 characters)
                const std::string& key = p.reference.size() < p.name.size() ? p.reference : p.name;
                overrides.erase(std::remove_if(overrides.begin(), overrides.end(),
                                               [&](const auto& o) { return o.first == p.name || o.first == p.reference; }),
                                overrides.end());
                vfx::setOverride(overrides, key, v);
                edited = true;
            }
            if (overridden) {
                ImGui::SameLine();
                if (ui::smallButton(tr("reset"))) {
                    overrides.erase(std::remove_if(overrides.begin(), overrides.end(),
                                                   [&](const auto& o) { return o.first == p.name || o.first == p.reference; }),
                                    overrides.end());
                    edited = true;
                }
                ImGui::SetItemTooltip("%s", tr("Back to the effect's default value."));
            }
            ImGui::PopID();
        }
        if (edited) {
            const std::string text = vfx::formatOverrides(overrides);
            if (text.size() >= sizeof(fx->properties)) {
                ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", tr("Too many changed values for one entity (63 characters): set the rest from C#."));
            } else {
                std::memset(fx->properties, 0, sizeof(fx->properties));
                std::memcpy(fx->properties, text.data(), text.size());
                changed = true;
            }
        }
        if (!any) ui::hint(tr("The effect has no exposed properties (add them on the VFX Graph's Blackboard)."));
        return changed;
    }

    bool drawAssetInspector(const AssetInfo& asset) override {
        if (asset.type != AssetType::VisualEffect) return false;
        ImGui::SeparatorText(tr("Visual Effect"));
        if (ui::button(tr("Open VFX Graph"))) openEditor(asset.id);
        ImGui::SameLine();
        if (ui::button(tr("Add to the scene"))) createEntity(asset.id);
        const vfx::CompiledEffect* effect = compiled(asset.id);
        if (!effect) {
            ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", tr("Not compiled (errors?): open it to see them."));
            return true;
        }
        ImGui::SeparatorText(tr("Systems"));
        for (const vfx::EffectSystem& s : effect->systems)
            ImGui::BulletText("%s", trf("{}: up to {} particles, {} outputs{}", s.name, s.capacity, s.outputs.size(), s.lights ? tr(", lights") : "").c_str());
        std::set<std::string> events;
        for (const vfx::EffectSystem& s : effect->systems) {
            for (const vfx::SpawnContext& sc : s.spawners) {
                events.insert(sc.startEvents.begin(), sc.startEvents.end());
                events.insert(sc.stopEvents.begin(), sc.stopEvents.end());
            }
            for (const vfx::DirectEvent& d : s.directEvents) events.insert(d.name);
        }
        if (!events.empty()) {
            ImGui::SeparatorText(tr("Events"));
            std::string list;
            for (const std::string& e : events) list += (list.empty() ? "" : ", ") + e;
            ImGui::TextWrapped("%s", list.c_str());
        }
        ImGui::SeparatorText(tr("Properties"));
        int shown = 0;
        for (const ShaderProperty& p : effect->properties)
            if (p.exposed) {
                ImGui::BulletText("%s  (%s, %s)", p.name.c_str(), p.reference.c_str(), propertyTypeName(p.type));
                ++shown;
            }
        if (!shown) ui::hint(tr("No exposed properties."));
        ImGui::Spacing();
        ImGui::TextWrapped("%s", tr("Play it with a Visual Effect component, or from C#: VisualEffects.PlayOneShot(effect, position)."));
        return true;
    }

private:
    void rescanNodes() {
        if (!context_) return;
        std::vector<std::string> problems;
        shadergraph::NodeLibrary::instance().setProjectNodes(shadergraph::scanNodeLibraries(context_->assets(), &problems));
    }

    const vfx::CompiledEffect* compiled(AssetId id) {
        const fs::path file = context_->assets().importedPath(id, ".vfxc");
        std::error_code ec;
        const auto time = fs::last_write_time(file, ec);
        if (ec) return nullptr;
        Cached& c = cached_[id];
        if (c.time != time) {
            c.time = time;
            c.ok = vfx::readCompiledEffect(file, c.effect);
        }
        return c.ok ? &c.effect : nullptr;
    }

    void openEditor(AssetId id) {
        for (auto& e : editors_)
            if (e->asset() == id) {
                e->focus();
                return;
            }
        auto editor = std::make_unique<VfxGraphEditor>(*context_, id);
        std::string error;
        if (!editor->load(&error)) {
            logError("{}", trf("Cannot open the visual effect: {}", error));
            return;
        }
        editors_.push_back(std::move(editor));
    }

    // Tools for AI assistants (MCP): a new effect from a template (like Create > Visual Effect).
    void registerTools(ToolRegistry& tools) override {
        std::vector<std::string> names;
        std::string list;
        for (const TemplateInfo& t : templates()) {
            names.push_back(t.name);
            list += std::string("'") + t.name + "': " + t.description + " ";
        }
        tools.add({
            .name = "vfx_create",
            .title = "Create a visual effect",
            .description = "Creates a visual effect (.vfx, VFX Graph) from a template, like Project > Create > Visual Effect, and imports "
                           "it (compiled to a shader). Put it on an entity with the VisualEffect component (field 'asset'), or play it "
                           "from C# (VisualEffects.Play / PlayOneShot). Exposed properties (e.g. Rate, Color) can be set per entity. "
                           "Templates: " + list,
            .input = ToolSchema()
                         .choice("template", "Which template", names, true)
                         .string("path", "Where, e.g. 'Assets/VFX/Torch Fire.vfx'", true)
                         .boolean("overwrite", "Replace an existing file (default false)"),
            .timeoutSeconds = 120,
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    const std::string name = args.string("template");
                    const TemplateInfo* found = nullptr;
                    for (const TemplateInfo& t : templates())
                        if (name == t.name) found = &t;
                    if (!found) throw ToolError("No template '" + name + "'.");
                    fs::path file = pathFromUtf8(args.string("path"));
                    if (file.is_relative()) file = context_->project().root / file;
                    if (file.extension() != ".vfx") file += ".vfx";
                    file = file.lexically_normal();
                    const fs::path assetsDir = (context_->project().root / "Assets").lexically_normal();
                    const std::string rel = pathToUtf8(file.lexically_relative(assetsDir));
                    if (rel.empty() || rel.rfind("..", 0) == 0) throw ToolError("Effects go under Assets/.");
                    std::error_code ec;
                    if (fs::exists(file, ec) && !args.boolean("overwrite", false)) throw ToolError("'" + args.string("path") + "' exists (overwrite = true replaces it).");
                    fs::create_directories(file.parent_path(), ec);
                    std::string error;
                    if (!saveDocument(file, makeTemplate(found->id), &error)) throw ToolError(error);
                    context_->refreshAssets();
                    const AssetInfo* info = context_->assets().findByPath(file);
                    return ToolResult::json({{"path", info ? info->relative : pathToUtf8(file)},
                                             {"assetId", info ? AssetDatabase::idToString(info->id) : std::string()},
                                             {"template", found->name}});
                },
        });
    }

    void createEffect(const fs::path& folder, const TemplateInfo& t) {
        const std::string stem = t.id == Template::Empty ? std::string("New Visual Effect") : std::string(t.name);
        std::string clean;
        for (char ch : stem)
            if (ch != '(' && ch != ')') clean += ch;
        const fs::path file = uniqueFile(folder, clean, ".vfx");
        std::string error;
        if (!saveDocument(file, makeTemplate(t.id), &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
        if (const AssetInfo* info = context_->assets().findByPath(file)) openEditor(info->id);
    }

    void createEntity(AssetId effect) {
        std::string name = "Visual Effect";
        if (const AssetInfo* info = effect ? context_->assets().find(effect) : nullptr) name = pathToUtf8(info->path.stem());
        const EntityId e = context_->createEntity(name.c_str());
        World& world = context_->editWorld();
        const ComponentId id = world.registry().idOf(kVisualEffectName);
        if (e == kInvalidEntity || id == kInvalidComponent) return;
        world.add(id, e);
        if (auto* fx = static_cast<VisualEffect*>(world.get(id, e))) fx->asset = effect;
        context_->markSceneChanged();
    }

    struct Cached {
        fs::file_time_type time{};
        vfx::CompiledEffect effect;
        bool ok = false;
    };
    std::vector<std::unique_ptr<VfxGraphEditor>> editors_;
    std::map<AssetId, Cached> cached_;
    float time_ = 0.0f;
};

}  // namespace

std::unique_ptr<EditorPackage> createVfxEditor() { return std::make_unique<VfxEditorModule>(); }

}  // namespace me::editor
