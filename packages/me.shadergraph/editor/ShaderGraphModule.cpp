// Shader Graph module (editor part): node-based shaders, materials and texture import.
//
//   .shadergraph  edited in the Shader Graph window, compiled to Library/Imported/<id>.shader
//   .shadersubgraph  nodes reused in other graphs as one node (Subgraph.h)
//   .mat          a shader graph + property values, edited in the inspector
//   .png/.jpg/... imported to Library/Imported/<id>.tex (settings in the inspector)
//   .slang        node libraries: functions marked "// @node" become nodes (CustomNodes.h)
//
// Materials are assigned in the Model component (field "material"), or by dragging a material
// from the Project panel onto a model in the scene view.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>

#include "me/render/AppWindow.h"

#include "Compiler.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "CustomNodes.h"
#include "GraphEditor.h"
#include "LayeredLit.h"
#include "Preview.h"
#include "ShaderGraphTools.h"
#include "TextureImporter.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/StandardLit.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/World.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::shadergraph;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

constexpr const char* kNodeLibraryTemplate = R"(// Custom Shader Graph nodes. Every function marked with "@node" shows up in the Shader Graph
// node menu under Custom/<path>. Parameters are the node's inputs ("/*= value*/" sets the
// default shown on the node); "out" parameters and the return value ("Out") are its outputs.
// Types: float, float2, float3, float4, bool, float3x3, float4x4, Sampler2D (a texture).
//
// Engine helpers you can use: me_core.slang (camera / sun / time: meFrame, transforms) and
// me_nodes.slang (noise, blend modes, color functions) - see packages/me.render.universal/shaders/lib.
#include "me_nodes.slang"

// @node Effects/Dissolve: Burns the surface away along a noise pattern with a glowing edge.
float4 Dissolve(float4 Color, float Noise, float Amount /*= 0.5*/, float EdgeWidth /*= 0.05*/,
                float4 EdgeColor /*= float4(1, 0.45, 0.1, 1)*/, out float Alpha)
{
    Alpha = step(Amount, Noise);
    float edge = step(Amount, Noise + EdgeWidth) - Alpha;
    return lerp(Color, EdgeColor, edge);
}

// @node Effects/Toon Steps: Quantizes lighting into flat bands.
float ToonSteps(float NdotL, float Steps /*= 3*/)
{
    return floor(saturate(NdotL * 0.5 + 0.5) * Steps) / max(Steps - 1.0, 1.0);
}
)";

// A texture shown in the inspector (ImGui descriptor for the renderer's image).
struct TexturePreview {
    AssetId asset = 0;
    rhi::TextureView view = {};
    uint64_t set = 0;  // ImGui texture
    uint32_t width = 0, height = 0;
    std::string stored;  // the format and size in graphics memory
};

class ShaderGraphModule final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        rescanNodes();
        materialPreview_.init(context.renderer().device(), render::defaultAssetLoader(context.assets()));
    }

    void detach() override {
        for (auto& g : graphs_)
            if (g->dirty()) {
                g->save();
                logInfo("{}", trf("Shader graph saved on close: {}", g->title()));
            }
        graphs_.clear();
        materialPreview_.shutdown();
        releaseTexturePreview();
    }

    void update(float dt) override {
        time_ += dt;
        if (refreshAssets_) {
            refreshAssets_ = false;
            context_->refreshAssets();
        }
    }

    // ------------------------------------------------------------------ import
    bool importsFile(const fs::path& file) const override {
        const AssetType t = AssetDatabase::typeFromExtension(file);
        return t == AssetType::Texture || t == AssetType::ShaderGraph;
    }

    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override {
        std::vector<AssetId> changed = importAssetsWork(assets, force);
        assetsImported(changed);
        return changed;
    }
    bool importsOnWorker() const override { return true; }
    // textures and graphs to files (Slang): nothing of the renderer or the previews
    std::vector<AssetId> importAssetsWork(AssetDatabase& assets, bool force) override {
        rescanNodes();  // graphs may use the project's custom nodes
        std::vector<AssetId> changed = importOutdatedTextures(assets, force);
        for (AssetId id : importOutdatedGraphs(assets, force)) changed.push_back(id);
        return changed;
    }
    void assetsImported(const std::vector<AssetId>& changed) override {
        if (!changed.empty()) {
            for (AssetId id : changed) materialPreview_.invalidate(id);
            for (auto& g : graphs_) g->onAssetsChanged();
            releaseTexturePreview();
        }
    }

    void onEvent(EditorEvent event) override {
        if (event != EditorEvent::FilesChanged) return;
        rescanNodes();
        // materials edited outside the editor (git pull, text editor)
        for (const AssetInfo* info : context_->assets().all()) {
            if (info->type != AssetType::Material) continue;
            std::error_code ec;
            const auto time = fs::last_write_time(info->path, ec);
            auto [it, inserted] = materialTimes_.try_emplace(info->id, time);
            if (!inserted && it->second != time) {
                it->second = time;
                context_->renderer().invalidateAsset(info->id);
                materialPreview_.invalidate(info->id);
                cachedMaterialPath_.clear();
            }
        }
    }

    // ------------------------------------------------------------------ files
    bool openAsset(const AssetInfo& asset) override {
        if (asset.type != AssetType::ShaderGraph) return false;
        openGraph(asset.id);
        return true;
    }

    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("Shader"))) {
            if (ImGui::MenuItem(tr("Lit Shader Graph"))) createGraph(folder, MaterialModel::Lit);
            if (ImGui::MenuItem(tr("Unlit Shader Graph"))) createGraph(folder, MaterialModel::Unlit);
            if (ImGui::MenuItem(tr("Full Screen Shader Graph"))) createGraph(folder, MaterialModel::FullScreen);
            if (ImGui::MenuItem(tr("Shader Subgraph"))) createSubgraph(folder);
            if (ImGui::MenuItem(tr("Slang Node Library (custom nodes)"))) createNodeLibrary(folder);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Material"))) createMaterial(folder, 0);
        if (ImGui::BeginMenu(tr("Material of a Type"))) {
            for (int i = 0; i < kSurfaceTypeCount; ++i) {
                const SurfaceType type = static_cast<SurfaceType>(i);
                if (ImGui::MenuItem(surfaceTypeName(type))) createMaterialOfType(folder, type);
                ImGui::SetItemTooltip("%s", surfaceTypeHint(type));
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Layered Material"))) createLayeredMaterial(folder);
        ImGui::SetItemTooltip("%s", tr("Up to five sets of textures blended by the mesh's weights (MeshData.Layers in C#, or vertex colors): ground, roads, rocks."));
        if (ImGui::MenuItem(tr("Relief Material"))) createReliefMaterial(folder);
        ImGui::SetItemTooltip("%s", tr("Real depth from a height map (parallax occlusion mapping), with silhouettes at the edges: bricks, cobbles, bark."));
    }

    void drawFileContextMenu(const AssetInfo& asset) override {
        if (asset.type == AssetType::ShaderGraph) {
            if (ImGui::MenuItem(tr("Open Shader Graph"))) openGraph(asset.id);
            if (ImGui::MenuItem(tr("Create Material"))) createMaterial(asset.path.parent_path(), asset.id);
        }
        if (asset.type == AssetType::Texture && ImGui::MenuItem(tr("Reimport"))) reimport(asset);
    }

    // ------------------------------------------------------------------ windows
    void registerTools(ToolRegistry& tools) override {
        registerShaderGraphTools(tools, *context_, [this] { rescanNodes(); });
    }

    void drawWindows() override {
        for (auto it = graphs_.begin(); it != graphs_.end();) {
            if ((*it)->draw()) ++it;
            else it = graphs_.erase(it);
        }
    }

    bool wantsShortcuts() const override {
        return std::any_of(graphs_.begin(), graphs_.end(), [](const auto& g) { return g->focused(); });
    }

    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) override {
        for (auto& g : graphs_) g->renderOffscreen(cmd, frameIndex, time_);
        materialPreview_.renderOffscreen(cmd, frameIndex, time_);
    }

    // ------------------------------------------------------------------ inspector
    // MaterialValues: the fields are drawn below as a list of the material's properties
    bool customizeField(const ComponentDesc& c, const FieldDesc&, const uint8_t*, FieldWidget& out) override {
        if (c.name != kMaterialValuesName) return false;
        out.kind = FieldWidget::Kind::Hidden;
        return true;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name != kMaterialValuesName) return false;
        MaterialValues* values = world.get<MaterialValues>(e);
        const Model* model = world.get<Model>(e);
        if (!values) return false;
        // the shader of the entity's material: a shader graph, or the graph of a .mat
        AssetId shaderId = 0;
        if (const AssetInfo* info = model ? context_->assets().find(model->material) : nullptr) {
            if (info->type == AssetType::ShaderGraph) shaderId = info->id;
            else if (info->type == AssetType::Material) {
                MaterialFile m;
                if (readMaterialFile(info->path, m)) shaderId = m.shader;
            }
        }
        const CompiledShader* shader = shaderId ? shaderOf(shaderId) : nullptr;
        if (!shader) {
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s",
                               tr("The entity's Model needs a shader graph material (a .mat or .shadergraph) for its values to change."));
            return false;
        }
        std::vector<const ShaderProperty*> props;
        for (const ShaderProperty& p : shader->properties)
            if (p.exposed) props.push_back(&p);
        bool changed = false;
        char* names[MaterialValues::kSlots] = {values->property0, values->property1, values->property2, values->property3};
        float* vals[MaterialValues::kSlots] = {values->value0, values->value1, values->value2, values->value3};
        uint64_t* textures[MaterialValues::kSlots] = {&values->texture0, &values->texture1, &values->texture2, &values->texture3};
        for (int i = 0; i < MaterialValues::kSlots; ++i) {
            ImGui::PushID(i);
            const ShaderProperty* current = nullptr;
            for (const ShaderProperty* p : props)
                if (p->reference == names[i]) current = p;
            const std::string label = current ? current->name : names[i][0] ? std::string(names[i]) + " (?)" : std::string(tr("(none)"));
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
            if (ImGui::BeginCombo("##property", label.c_str())) {
                if (ImGui::Selectable(tr("(none)"), !names[i][0])) {
                    names[i][0] = 0;
                    *textures[i] = 0;
                    changed = true;
                }
                for (const ShaderProperty* p : props)
                    if (ImGui::Selectable(p->name.c_str(), p == current)) {
                        std::snprintf(names[i], 64, "%s", p->reference.c_str());
                        std::memcpy(vals[i], p->value.data(), sizeof(float) * 4);  // starts from the material's default
                        *textures[i] = 0;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("%s", tr("A property of the material whose value this entity changes."));
            if (current) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1);
                switch (current->type) {
                    case ShaderPropertyType::Texture2D: changed |= textureCombo("##value", *textures[i], tr("(the material's)")); break;
                    case ShaderPropertyType::Color: changed |= ImGui::ColorEdit4("##value", vals[i], current->hdr ? ImGuiColorEditFlags_HDR : 0); break;
                    case ShaderPropertyType::Bool: {
                        bool b = vals[i][0] != 0.0f;
                        if (ImGui::Checkbox("##value", &b)) vals[i][0] = b ? 1.0f : 0.0f, changed = true;
                        break;
                    }
                    case ShaderPropertyType::Vector2: changed |= ImGui::DragFloat2("##value", vals[i], 0.01f); break;
                    case ShaderPropertyType::Vector3: changed |= ImGui::DragFloat3("##value", vals[i], 0.01f); break;
                    case ShaderPropertyType::Vector4: changed |= ImGui::DragFloat4("##value", vals[i], 0.01f); break;
                    default:
                        if (current->slider) changed |= ImGui::SliderFloat("##value", vals[i], current->rangeMin, current->rangeMax);
                        else changed |= ImGui::DragFloat("##value", vals[i], 0.01f);
                        break;
                }
            }
            ImGui::PopID();
        }
        ui::hint(tr("Entities with different values are still drawn together."));
        return changed;
    }

    bool drawAssetInspector(const AssetInfo& asset) override {
        switch (asset.type) {
            case AssetType::Material: drawMaterialInspector(asset); return true;
            case AssetType::Texture: drawTextureInspector(asset); return true;
            case AssetType::ShaderGraph: drawGraphInspector(asset); return true;
            default: return false;
        }
    }

private:
    // A texture picked from a list or dropped on it; `none`: how the list calls no texture.
    bool textureCombo(const char* id, AssetId& texture, const char* none) {
        bool changed = false;
        const std::string label = texture ? context_->assets().displayName(texture) : std::string(none);
        if (ImGui::BeginCombo(id, label.c_str())) {
            if (ImGui::Selectable(none, texture == 0)) texture = 0, changed = true;
            for (const AssetInfo* info : context_->assets().all())
                // a render texture too: what a camera draws (mirrors, monitors)
                if ((info->type == AssetType::Texture || info->type == AssetType::RenderTexture) && ImGui::Selectable(info->relative.c_str(), info->id == texture))
                    texture = info->id, changed = true;
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ME_ASSET")) {
                const AssetId dropped = *static_cast<const AssetId*>(payload->Data);
                const AssetInfo* info = context_->assets().find(dropped);
                if (info && (info->type == AssetType::Texture || info->type == AssetType::RenderTexture)) texture = dropped, changed = true;
            }
            ImGui::EndDragDropTarget();
        }
        return changed;
    }

    void rescanNodes() {
        if (!context_) return;
        std::vector<std::string> problems;
        NodeLibrary::instance().setProjectNodes(scanNodeLibraries(context_->assets(), &problems));
        for (const std::string& p : problems)
            if (reportedProblems_.insert(p).second) logWarn("custom shader node: {}", p);
    }

    void openGraph(AssetId id) {
        for (auto& g : graphs_)
            if (g->asset() == id) {
                g->focus();
                return;
            }
        auto editor = std::make_unique<GraphEditor>(*context_, id);
        std::string error;
        if (!editor->load(&error)) {
            logError("{}", trf("Cannot open the shader graph: {}", error));
            return;
        }
        graphs_.push_back(std::move(editor));
    }

    void createGraph(const fs::path& folder, MaterialModel model) {
        const char* base = model == MaterialModel::Lit ? "New Lit Shader Graph" : model == MaterialModel::Unlit ? "New Unlit Shader Graph" : "New Full Screen Shader Graph";
        const fs::path file = uniqueFile(folder, base, ".shadergraph");
        std::string error;
        if (!saveGraph(file, makeDefaultGraph(model), &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
        if (const AssetInfo* info = context_->assets().findByPath(file)) openGraph(info->id);
    }

    void createSubgraph(const fs::path& folder) {
        const fs::path file = uniqueFile(folder, "New Shader Subgraph", ".shadersubgraph");
        std::string error;
        if (!saveGraph(file, makeDefaultSubgraph(), &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
        if (const AssetInfo* info = context_->assets().findByPath(file)) openGraph(info->id);
    }

    void createMaterialOfType(const fs::path& folder, SurfaceType type) {
        std::string error;
        if (!ensureSurfaceGraph(context_->assets(), type, &error)) {
            logError("{}", error);
            return;
        }
        createMaterial(folder, surfaceGraphId(context_->assets(), type), "New Material");
    }

    void createMaterial(const fs::path& folder, AssetId shader, std::string stem = {}) {
        if (const AssetInfo* graph = shader && stem.empty() ? context_->assets().find(shader) : nullptr) stem = pathToUtf8(graph->path.stem()) + " Material";
        if (stem.empty()) stem = "New Material";
        const fs::path file = uniqueFile(folder, stem, ".mat");
        MaterialFile m;
        m.shader = shader;
        std::string error;
        if (!writeMaterialFile(file, m, &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
    }

    void createLayeredMaterial(const fs::path& folder) {
        std::string error;
        if (!ensureLayeredLit(context_->assets(), &error)) {
            logError("{}", error);
            return;
        }
        createMaterial(folder, layeredLitId(context_->assets()));
    }

    void createReliefMaterial(const fs::path& folder) {
        std::string error;
        if (!ensureReliefGraph(context_->assets(), &error)) {
            logError("{}", error);
            return;
        }
        createMaterial(folder, kStandardReliefId);
    }

    void createNodeLibrary(const fs::path& folder) {
        const fs::path file = uniqueFile(folder, "CustomNodes", ".slang");
        std::ofstream(file) << kNodeLibraryTemplate;
        context_->refreshAssets();
        context_->selectFile(file);
        context_->openFile(file);
    }

    void reimport(const AssetInfo& asset) {
        std::error_code ec;
        fs::remove(context_->assets().importedPath(asset.id, ".tex"), ec);
        context_->refreshAssets();
    }

    // ------------------------------------------------------------------ material inspector
    void loadMaterial(const AssetInfo& asset) {
        std::error_code ec;
        const auto time = fs::last_write_time(asset.path, ec);
        if (cachedMaterialPath_ == asset.path && cachedMaterialTime_ == time) return;
        cachedMaterialPath_ = asset.path;
        cachedMaterialTime_ = time;
        material_ = MaterialFile{};
        std::string error;
        if (!readMaterialFile(asset.path, material_, &error)) logWarn("{}", error);
        materialDirty_ = false;
    }

    void saveMaterial(const AssetInfo& asset) {
        std::string error;
        if (!writeMaterialFile(asset.path, material_, &error)) {
            logError("{}", error);
            return;
        }
        std::error_code ec;
        cachedMaterialTime_ = fs::last_write_time(asset.path, ec);
        materialTimes_[asset.id] = cachedMaterialTime_;
        materialDirty_ = false;
    }

    const CompiledShader* shaderOf(AssetId graph) {
        const fs::path file = context_->assets().importedPath(graph, ".shader");
        std::error_code ec;
        const auto time = fs::last_write_time(file, ec);
        if (ec) return nullptr;
        if (cachedShaderId_ != graph || cachedShaderTime_ != time) {
            cachedShaderId_ = graph;
            cachedShaderTime_ = time;
            cachedShaderOk_ = readCompiledShader(file, cachedShader_);
        }
        return cachedShaderOk_ ? &cachedShader_ : nullptr;
    }

    // A texture of the material. Standard Lit: a new map shows as it is, whatever the defaults of the numbers beside it are.
    void setMap(const std::string& reference, AssetId texture) {
        material_.textures[reference] = texture;
        if (!surfaceTypeOfGraph(context_->assets(), material_.shader)) return;
        if (texture) setValuesForMaps(material_);
        else resetValuesForMap(material_, reference);
    }

    // "Pack maps...": an ORM map from separate occlusion, roughness and metallic textures. True when the material got one.
    // `reference`: _OrmMap, or a layer's (_OrmMap1, ...).
    bool drawOrmPopup(const AssetInfo& asset, const std::string& reference) {
        if (ui::smallButton(tr("Pack maps..."))) {
            ormTextures_ = {};
            ormSmoothness_ = false;
            ormError_.clear();
            ImGui::OpenPopup("##orm");
        }
        ImGui::SetItemTooltip("%s", tr("Makes the ORM map from separate occlusion, roughness, metallic and height textures: one texture to load and sample instead of several."));
        if (!ImGui::BeginPopup("##orm")) return false;
        bool packed = false;
        const char* labels[] = {tr("Occlusion"), ormSmoothness_ ? tr("Smoothness") : tr("Roughness"), tr("Metallic"), tr("Height (where layers of textures meet)")};
        for (size_t i = 0; i < ormTextures_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
            textureCombo("##source", ormTextures_[i], tr("(none)"));
            ImGui::SameLine();
            ImGui::TextUnformatted(labels[i]);
            ImGui::PopID();
        }
        ImGui::Checkbox(tr("The second one is a smoothness (gloss) map"), &ormSmoothness_);
        if (!ormError_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", ormError_.c_str());
        ImGui::BeginDisabled(std::all_of(ormTextures_.begin(), ormTextures_.end(), [](AssetId t) { return t == 0; }));
        if (ui::button(tr("Pack"))) {
            const auto source = [&](size_t i, bool invert) {
                OrmSource s;
                if (const AssetInfo* info = ormTextures_[i] ? context_->assets().find(ormTextures_[i]) : nullptr) s.file = info->path;
                s.invert = invert;
                return s;
            };
            const fs::path target = asset.path.parent_path() / pathFromUtf8(pathToUtf8(asset.path.stem()) + "_ORM" + reference.substr(std::string_view("_OrmMap").size()) + ".png");
            if (std::error_code ec; fs::exists(target, ec) && !isMapOfMaterial(target, reference)) {
                ormError_ = trf("{} exists already.", pathToUtf8(target.filename()));
            } else if (const AssetId id = createOrmMap(context_->assets(), {source(0, false), source(1, ormSmoothness_), source(2, false), source(3, false)}, target, &ormError_)) {
                setMap(reference, id);
                refreshAssets_ = true;  // (not here: it may replace the asset this inspector is drawing)
                packed = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
        return packed;
    }

    // The ORM map this material uses now: packing again replaces it.
    bool isMapOfMaterial(const fs::path& file, const std::string& reference) const {
        const auto it = material_.textures.find(reference);
        const AssetInfo* info = context_->assets().findByPath(file);
        return info && it != material_.textures.end() && it->second == info->id;
    }

    void drawMaterialInspector(const AssetInfo& asset) {
        loadMaterial(asset);
        render::SceneRenderer& renderer = context_->renderer();
        bool changed = false, write = false;

        ImGui::SeparatorText(tr("Material"));
        const std::string current = material_.shader ? context_->assets().displayName(material_.shader) : std::string(tr("(pick a shader graph)"));
        if (ImGui::BeginCombo(tr("Shader graph"), current.c_str())) {
            for (const AssetInfo* info : context_->assets().all()) {
                if (info->type != AssetType::ShaderGraph) continue;
                if (ImGui::Selectable(info->relative.c_str(), info->id == material_.shader)) {
                    material_.shader = info->id;
                    write = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
                const AssetId id = *static_cast<const AssetId*>(p->Data);
                const AssetInfo* info = context_->assets().find(id);
                if (info && info->type == AssetType::ShaderGraph) material_.shader = id, write = true;
            }
            ImGui::EndDragDropTarget();
        }
        if (material_.shader) {
            ImGui::SameLine();
            if (ui::smallButton(tr("Edit"))) openGraph(material_.shader);
        }
        // what it is made of: one of the engine's graphs, which share their properties, so the maps and values stay
        if (const auto type = surfaceTypeOfGraph(context_->assets(), material_.shader); type || !material_.shader) {
            if (ImGui::BeginCombo(tr("Type"), type ? surfaceTypeName(*type) : tr("(pick a type)"))) {
                for (int i = 0; i < kSurfaceTypeCount; ++i) {
                    const SurfaceType t = static_cast<SurfaceType>(i);
                    if (ImGui::Selectable(surfaceTypeName(t), type == t) && type != t) {
                        std::string error;
                        bool created = false;
                        if (ensureSurfaceGraph(context_->assets(), t, &error, &created)) {
                            material_.shader = surfaceGraphId(context_->assets(), t);
                            write = true;
                            refreshAssets_ |= created;  // (not here: it may replace the asset this inspector is drawing)
                        } else {
                            logError("{}", error);
                        }
                    }
                    ImGui::SetItemTooltip("%s", surfaceTypeHint(t));
                }
                ImGui::EndCombo();
            }
            if (type) ImGui::SetItemTooltip("%s", surfaceTypeHint(*type));
        }
        // when its pipeline is not compiled yet during gameplay (docs/design/pipeline-cache.md)
        {
            const char* policies[] = {tr("Project default"), tr("Wait (compile at once)"), tr("Skip until ready")};
            int policy = material_.missingPipeline;
            if (ImGui::Combo(tr("Missing pipeline"), &policy, policies, 3)) {
                material_.missingPipeline = static_cast<uint8_t>(policy);
                write = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("What happens when this material's pipeline is not compiled yet during gameplay (a new graphics card or "
                                           "driver after the shader warm-up missed it): wait for it (a possible stutter) or skip drawing it for a "
                                           "few frames. Project Settings > Rendering > Shader Warmup has the default."));
        }

        const CompiledShader* shader = material_.shader ? shaderOf(material_.shader) : nullptr;
        if (!material_.shader) {
            ImGui::TextWrapped("%s", tr("A material is a shader graph plus values for its properties. Pick a graph, or create one with Create > Shader > Lit Shader Graph."));
        } else if (!shader) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("The shader graph is not compiled yet or has errors: open it to see why."));
        } else {
            ImGui::SeparatorText(tr("Properties"));
            int shown = 0;
            // "Layer 1/Color" is Color under the foldable heading Layer 1 (properties of a group follow one another)
            std::string group;
            bool open = true;
            for (const ShaderProperty& p : shader->properties) {
                if (!p.exposed) continue;
                ++shown;
                const size_t slash = p.name.find('/');
                const std::string in = slash == std::string::npos ? std::string() : p.name.substr(0, slash);
                const char* label = p.name.c_str() + (slash == std::string::npos ? 0 : slash + 1);
                if (in != group) {
                    group = in;
                    open = group.empty() || ImGui::CollapsingHeader(group.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
                }
                if (!open) continue;
                ImGui::PushID(p.reference.c_str());
                const bool overridden = material_.values.count(p.reference) || material_.textures.count(p.reference);
                if (p.type == ShaderPropertyType::Texture2D) {
                    AssetId t = material_.textures.count(p.reference) ? material_.textures[p.reference] : p.texture;
                    ImGui::SetNextItemWidth(ImGui::CalcItemWidth());
                    if (textureCombo("##tex", t, tr("(none)"))) setMap(p.reference, t), write = true;
                    ImGui::SameLine();
                    ImGui::TextUnformatted(label);
                    if (p.reference.starts_with("_OrmMap")) write |= drawOrmPopup(asset, p.reference);
                } else {
                    std::array<float, 4> v = material_.values.count(p.reference) ? material_.values[p.reference] : p.value;
                    bool c = false;
                    switch (p.type) {
                        case ShaderPropertyType::Float:
                            c = p.slider ? ImGui::SliderFloat(label, &v[0], p.rangeMin, p.rangeMax)
                                         : ImGui::DragFloat(label, &v[0], 0.01f);
                            break;
                        case ShaderPropertyType::Vector2: c = ImGui::DragFloat2(label, v.data(), 0.01f); break;
                        case ShaderPropertyType::Vector3: c = ImGui::DragFloat3(label, v.data(), 0.01f); break;
                        case ShaderPropertyType::Vector4: c = ImGui::DragFloat4(label, v.data(), 0.01f); break;
                        case ShaderPropertyType::Color:
                            c = ImGui::ColorEdit4(label, v.data(), p.hdr ? (ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float) : 0);
                            break;
                        case ShaderPropertyType::Int: {
                            int i = static_cast<int>(v[0]);
                            if ((c = ImGui::DragInt(label, &i))) v[0] = static_cast<float>(i);
                            break;
                        }
                        case ShaderPropertyType::Bool: {
                            bool b = v[0] != 0;
                            if ((c = ImGui::Checkbox(label, &b))) v[0] = b ? 1.0f : 0.0f;
                            break;
                        }
                        default: break;
                    }
                    if (c) {
                        material_.values[p.reference] = v;
                        changed = true;
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit()) write = true;
                    if (p.type == ShaderPropertyType::Bool && c) write = true;
                }
                if (overridden) {
                    ImGui::SameLine();
                    if (ui::smallButton(tr("reset"))) {
                        if (p.type == ShaderPropertyType::Texture2D) setMap(p.reference, 0);
                        material_.values.erase(p.reference);
                        material_.textures.erase(p.reference);
                        write = true;
                    }
                    ImGui::SetItemTooltip("%s", tr("Back to the shader graph's default value."));
                }
                ImGui::PopID();
            }
            if (!shown) ::me::editor::ui::hint(tr("The shader graph has no exposed properties (add them on its Blackboard)."));
        }
        // live: the scene and the preview see edits while dragging; the file is written when the edit ends
        if (changed || write) {
            renderer.updateMaterial(renderer.materialFor(asset.id), material_);
            materialPreview_.setAsset(asset.id);
            materialPreview_.setValues(material_);  // the preview has its own renderer
            materialDirty_ = true;
        }
        if (write) {
            saveMaterial(asset);
            renderer.invalidateAsset(asset.id);
            materialPreview_.invalidate(asset.id);
        }
        const std::string error = renderer.materialError(asset.id);
        if (!error.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error.c_str());

        ImGui::SeparatorText(tr("Preview"));
        materialPreview_.setAsset(asset.id);
        const float size = std::min(ImGui::GetContentRegionAvail().x, 260.0f);
        materialPreview_.draw(ImVec2(size, size));
        ::me::editor::ui::hint(tr("Use: drag the material onto a model in the scene, or set Model > material."));
    }

    // ------------------------------------------------------------------ texture inspector
    void releaseTexturePreview() {
        if (texturePreview_.set && context_) {
            const uint64_t old = texturePreview_.set;
            me::render::uiRemoveTexture(old);
        }
        texturePreview_ = TexturePreview{};
    }

    bool drawTextureSettings(const AssetInfo& asset, TextureSettings& s) {
        bool c = false;
        int kind = static_cast<int>(s.kind);
        const char* kinds[] = {tr("Color (sRGB)"), tr("Normal map"), tr("Data (linear: masks, roughness, ...)")};
        const bool hdr = asset.path.extension() == ".hdr";  // always linear color
        if (hdr) ImGui::TextDisabled("%s", tr("HDR picture: linear values, brighter than white too"));
        else if (ImGui::Combo(tr("Texture type"), &kind, kinds, 3)) s.kind = static_cast<TextureKind>(kind), c = true;
        int compression = static_cast<int>(s.compression);
        const char* compressions[] = {tr("None (exact, 4 to 8 times the memory)"), tr("Low (half the memory)"), tr("Standard"), tr("High (slower import)")};
        if (ImGui::Combo(tr("Compression"), &compression, compressions, 4)) s.compression = static_cast<TextureCompression>(compression), c = true;
        ImGui::SetItemTooltip("%s", tr("How the graphics card stores the texture. Low suits distant and noisy pictures without transparency; None pixel art and look-up tables. Normal maps and HDR pictures have a format of their own, which Low does not change."));
        c |= ImGui::Checkbox(tr("Mipmaps"), &s.mipmaps);
        if (s.mipmaps) {
            c |= ImGui::Checkbox(tr("Always sharp"), &s.alwaysSharp);
            ImGui::SetItemTooltip("%s", tr("Texture streaming leaves this texture alone: it is loaded whole and stays in memory. For textures whose size on the screen the engine cannot know."));
        }
        static const int sizes[] = {32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384};
        int index = 7;
        for (int i = 0; i < 10; ++i)
            if (sizes[i] == s.maxSize) index = i;
        const char* sizeNames[] = {"32", "64", "128", "256", "512", "1024", "2048", "4096", "8192", "16384"};
        if (ImGui::Combo(tr("Max size"), &index, sizeNames, 10)) s.maxSize = sizes[index], c = true;
        return c;
    }

    void drawTextureInspector(const AssetInfo& asset) {
        TextureSettings s = readTextureSettings(asset.path);
        bool c = false;
        ImGui::SeparatorText(tr("Import"));
        const bool profile = asset.path.extension() == ".ies" || asset.path.extension() == ".IES";
        if (profile) ImGui::TextWrapped("%s", tr("Light profile: how bright a real lamp is in each direction. Choose it as the Cookie of a Point or Spot Light; the light's Intensity stays its brightness."));
        else c = drawTextureSettings(asset, s);
        if (c) {
            writeTextureSettings(asset.path, s);
            context_->refreshAssets();  // re-imports: the .meta is newer than the texture
        }
        if (ui::button(tr("Reimport"))) reimport(asset);

        // preview
        if (texturePreview_.asset != asset.id || !texturePreview_.set) {
            releaseTexturePreview();
            texturePreview_.asset = asset.id;
            texturePreview_.view = context_->renderer().textureView(asset.id, &texturePreview_.width, &texturePreview_.height);
            if (texturePreview_.view) texturePreview_.set = me::render::uiAddTexture(texturePreview_.view);
            if (TextureData data; readTexture(context_->assets().importedPath(asset.id, ".tex"), data))
                texturePreview_.stored = std::format("{}, {}", textureFormatName(data.format),
                                                     data.bytes() < (1u << 20) ? std::format("{:.1f} KB", static_cast<double>(data.bytes()) / 1024.0)
                                                                               : std::format("{:.1f} MB", static_cast<double>(data.bytes()) / 1048576.0));
        }
        if (texturePreview_.set) {
            ImGui::TextDisabled("%s", (trf("{} x {}", texturePreview_.width, texturePreview_.height) + ", " + texturePreview_.stored).c_str());
            const float w = std::min(ImGui::GetContentRegionAvail().x, 320.0f);
            const float h = w * static_cast<float>(texturePreview_.height) / static_cast<float>(std::max(texturePreview_.width, 1u));
            ImGui::Image(ImTextureRef(static_cast<ImTextureID>(static_cast<uint64_t>(texturePreview_.set))), ImVec2(w, h));
        } else {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("Not imported (see the console)."));
        }
    }

    // ------------------------------------------------------------------ shader graph inspector
    void drawGraphInspector(const AssetInfo& asset) {
        ImGui::SeparatorText(tr("Shader Graph"));
        if (ui::button(tr("Open Shader Graph"))) openGraph(asset.id);
        ImGui::SameLine();
        if (ui::button(tr("Create Material"))) createMaterial(asset.path.parent_path(), asset.id);
        const CompiledShader* shader = shaderOf(asset.id);
        if (!shader) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("Not compiled (errors?): open it to see them."));
            return;
        }
        ImGui::TextDisabled("%s", trf("{}, {}", shader->state.transparent ? tr("Transparent") : tr("Opaque"),
                                      shader->state.cull == CullMode::Off ? tr("two-sided") : tr("one-sided"))
                                      .c_str());
        ImGui::SeparatorText(tr("Properties"));
        for (const ShaderProperty& p : shader->properties)
            if (p.exposed) ImGui::BulletText("%s  (%s, %s)", p.name.c_str(), p.reference.c_str(), propertyTypeName(p.type));
        ImGui::Spacing();
        ImGui::TextWrapped("%s", tr("Use it directly in Model > material (default values), or make materials with different values."));
    }

    std::vector<std::unique_ptr<GraphEditor>> graphs_;
    Preview materialPreview_;
    float time_ = 0.0f;
    std::set<std::string> reportedProblems_;
    std::map<AssetId, fs::file_time_type> materialTimes_;
    // material inspector cache
    fs::path cachedMaterialPath_;
    fs::file_time_type cachedMaterialTime_{};
    MaterialFile material_;
    bool materialDirty_ = false;
    // its "Pack maps..." popup: occlusion, roughness, metallic
    std::array<AssetId, 4> ormTextures_{};
    bool ormSmoothness_ = false;
    std::string ormError_;
    bool refreshAssets_ = false;  // at the next update
    AssetId cachedShaderId_ = 0;
    fs::file_time_type cachedShaderTime_{};
    CompiledShader cachedShader_;
    bool cachedShaderOk_ = false;
    TexturePreview texturePreview_;
};

}  // namespace

std::unique_ptr<EditorPackage> createShaderGraphEditor() { return std::make_unique<ShaderGraphModule>(); }

}  // namespace me::editor
