// Model import module (editor only): converts model files in Assets/ into .mesh files and
// shows their import settings in the inspector.
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <utility>

#include "ModelImporter.h"
#include "me/editor/EditorUi.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

// What the inspector shows about an imported model's skeleton and clips (re-read when the files change).
struct AnimationInfo {
    AssetId id = 0;
    fs::file_time_type skelStamp{}, animStamp{};
    size_t bones = 0;
    struct Clip {
        std::string name;
        float seconds = 0;
        float speed = 0;  // m/s the clip moved its root before it was made in place
    };
    std::vector<Clip> clips;
};

const AnimationInfo& animationInfo(const AssetDatabase& assets, AssetId id) {
    static AnimationInfo info;
    std::error_code ec1, ec2;
    const fs::path skel = assets.importedPath(id, ".skel"), clips = assets.importedPath(id, ".anim");
    const auto s = fs::last_write_time(skel, ec1), a = fs::last_write_time(clips, ec2);
    if (info.id == id && info.skelStamp == s && info.animStamp == a) return info;
    info = AnimationInfo{};
    info.id = id;
    info.skelStamp = s;
    info.animStamp = a;
    anim::Skeleton skeleton;
    if (!ec1 && anim::readSkeleton(skel, skeleton)) info.bones = skeleton.bones.size();
    anim::AnimationClipSet set;
    if (!ec2 && anim::readClips(clips, set, true))
        for (const anim::AnimationClip& c : set.clips)
            info.clips.push_back({c.name, c.duration, std::sqrt(c.rootVelocity.x * c.rootVelocity.x + c.rootVelocity.z * c.rootVelocity.z)});
    return info;
}

class ModelImportModule final : public EditorPackage {
public:
    // Models in files assimp reads (.polymesh files are the modeler's: package me.modeler).
    bool importsFile(const fs::path& file) const override { return isAssimpModel(file); }

    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override { return importOutdatedModels(assets, force); }
    // only files (assimp, .mesh / .skel / .anim / materials): the import worker may run it
    bool importsOnWorker() const override { return true; }
    std::vector<AssetId> importAssetsWork(AssetDatabase& assets, bool force) override { return importOutdatedModels(assets, force); }

    // Imports made textures / materials under Assets: let their importers (Shader Graph) run.
    void update(float) override {
        if (takeCreatedAssets()) context_->refreshAssets();
    }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type != AssetType::Model || !isAssimpModel(info.path)) return false;
        const fs::path& path = info.path;
        ImportSettings settings = readImportSettings(path);
        ImGui::SeparatorText(tr("Import"));
        bool changed = false;
        ui::dragFloat(tr("Scale"), &settings.scale, 0.01f, 0.000001f, 1000000.0f, "%.6g");
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        changed |= ImGui::Checkbox(tr("Convert units to meters"), &settings.convertUnits);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Files store their unit (FBX from Mixamo or Maya: centimeters). On: the model gets its real size in meters."));
        int rotation = static_cast<int>(std::lround(settings.rotateY / 90.0f)) & 3;
        const char* rotations[] = {"0", "90", "180", "270"};
        if (ImGui::Combo(tr("Rotate Y (degrees)"), &rotation, rotations, 4)) {
            settings.rotateY = static_cast<float>(rotation * 90);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("The engine's forward is -Z. Characters from Mixamo and glTF files face +Z: use 180."));
        const bool skinned = animationInfo(context_->assets(), info.id).bones > 0;
        if (skinned) {
            int motion = settings.rootMotion == RootMotion::Keep ? 1 : 0;
            const char* motions[] = {tr("In place"), tr("Keep (moves away from the entity)")};
            if (ImGui::Combo(tr("Root motion"), &motion, motions, 2)) {
                settings.rootMotion = motion == 1 ? RootMotion::Keep : RootMotion::InPlace;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("In place: walks and runs stay on their entity (game code moves it); how fast they moved is kept "
                                           "as the clip's root speed (Animation.ClipVelocity)."));
        }
        if (skinned || !animationInfo(context_->assets(), info.id).clips.empty()) {
            changed |= ImGui::Checkbox(tr("Convert animations to Studio clips"), &settings.convertClips);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("On: each take becomes an editable .clip in \"<Model> Animations\" and the model plays those clips "
                                           "(edits survive reimports). Off: the takes play as imported (large motion capture libraries)."));
        }
        changed |= ImGui::Checkbox(tr("Simplified copies"), &settings.lods.enabled);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Copies of the model with fewer triangles, drawn when it is far away (Project Settings > Rendering > Model detail "
                                       "says how soon). Physics and navigation keep the full model."));
        if (settings.lods.enabled) {
            int count = static_cast<int>(settings.lods.count);
            if (ImGui::InputInt(tr("Copies"), &count) && count >= 1) {
                settings.lods.count = static_cast<uint32_t>(count);
                changed = true;
            }
            ui::dragFloat(tr("Triangles kept by each"), &settings.lods.reduction, 0.005f, 0.05f, 0.95f, "%.2f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ui::dragFloat(tr("Largest error (share of the size)"), &settings.lods.maxError, 0.001f, 0.0f, 1.0f, "%.3f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            if (!skinned) {
                changed |= ImGui::Checkbox(tr("Keep plants dense"), &settings.lods.thinLeaves);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", tr("In copies of plants some leaves, stems and blades go and the others grow, so that together they cover "
                                               "what all of them did. Off: they only get fewer."));
                if (settings.lods.thinLeaves) {
                    ui::dragFloat(tr("Extra vertices (share of the model's)"), &settings.lods.extraVertices, 0.01f, 0.0f, 4.0f, "%.2f");
                    changed |= ImGui::IsItemDeactivatedAfterEdit();
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", tr("Leaves that grow need vertices of their own: the most all copies together may add. Less saves graphics "
                                                   "memory, more keeps plants simple from nearer."));
                }
            }
            changed |= ImGui::Checkbox(tr("Compare pictures"), &settings.lods.checkPictures);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Draws each copy next to the full model while importing and uses it only from where they look the same. "
                                           "Makes importing slower."));
        }
        if (!skinned) {
            changed |= ImGui::Checkbox(tr("Lightmap UVs"), &settings.lightmap.enabled);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Gives every triangle a place of its own in a lightmap. Baking lightmaps turns it on for the models that need it."));
        }
        if (info.path.extension() == ".bvh" || info.path.extension() == ".BVH") {  // motion capture: which frame is the rest pose
            int rest = settings.restFrame;
            ImGui::SetNextItemWidth(120);
            if (ImGui::InputInt(tr("Rest frame"), &rest) && rest >= -1) {
                settings.restFrame = rest;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("-1: the file's offsets without rotation. A frame of the motion (often 0, a T-pose) makes the rest pose retargeting compares against."));
        }
        // nodes left out: "Sword_*, Shield_Spikes" (packs with every variant in one file)
        std::string joined;
        for (const std::string& name : settings.excludeNodes) joined += (joined.empty() ? "" : ", ") + name;
        char buf[512];
        std::snprintf(buf, sizeof(buf), "%s", joined.c_str());
        ImGui::InputTextWithHint(tr("Exclude nodes"), tr("names, * ? (comma separated)"), buf, sizeof(buf));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Meshes of these nodes (and their children) are left out: packs often put every weapon or helmet variant "
                                       "in one file. * matches any text, ? one character."));
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            settings.excludeNodes.clear();
            std::string item;
            for (const char* c = buf;; ++c) {
                if (*c == ',' || *c == 0) {
                    const size_t a = item.find_first_not_of(' '), b = item.find_last_not_of(' ');
                    if (a != std::string::npos) settings.excludeNodes.push_back(item.substr(a, b - a + 1));
                    item.clear();
                    if (*c == 0) break;
                } else {
                    item.push_back(*c);
                }
            }
            changed = true;
        }
        if (changed) {
            writeImportSettings(path, settings);
            context_->refreshAssets();  // re-imports: the .meta is newer than the mesh
        }
        if (ui::button(tr("Use these settings for every model in this folder"))) {
            int count = 0;
            for (const AssetInfo* other : context_->assets().all())
                if (other->type == AssetType::Model && isAssimpModel(other->path) && other->id != info.id && other->path.parent_path() == path.parent_path()) {
                    writeImportSettings(other->path, settings);
                    ++count;
                }
            logInfo("{}", trf("Import settings copied to {} models", count));
            context_->refreshAssets();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Animations downloaded one per file (Mixamo) need the same unit, rotation and root motion as their character."));
        if (ui::button(tr("Reimport"))) {
            ModelImport model;
            std::string error;
            if (importModel(path, settings, model, &error) && writeModelImport(context_->assets(), info.id, model, &error)) {
                context_->renderer().invalidateMesh(info.id);
                logInfo("{}", trf("Reimported {} ({} triangles)", pathToUtf8(path.filename()), model.mesh.indices.size() / 3));
            } else {
                logError("{}", trf("Import failed: {}", error));
            }
        }
        const AnimationInfo& anim = animationInfo(context_->assets(), info.id);
        if (anim.bones > 0) {
            ImGui::SeparatorText(tr("Animation"));
            ImGui::TextUnformatted(trf("Skeleton: {} bones", anim.bones).c_str());
            if (anim.clips.empty()) {
                ImGui::TextDisabled("%s", tr("No clips in this file."));
            } else if (ImGui::BeginTable("##clips", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
                ImGui::TableSetupColumn(tr("Clip"));
                ImGui::TableSetupColumn(tr("Length"), ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn(tr("Root speed"), ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableHeadersRow();
                for (const auto& clip : anim.clips) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(clip.name.c_str());
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The name to use in AnimationPlayer.Clip / Animation.Play"));
                    ImGui::TableNextColumn();
                    ImGui::Text("%.2f s", clip.seconds);
                    ImGui::TableNextColumn();
                    if (clip.speed > 0.01f) ImGui::Text("%.2f m/s", clip.speed);
                    else ImGui::TextDisabled("-");
                }
                ImGui::EndTable();
            }
        }
        return true;
    }

    // Tool for AI assistants (MCP): import settings and the size of a model.
    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "model_import",
            .title = "Import / inspect a model",
            .description =
                "Imports a model file under Assets/ (FBX, glTF/GLB, OBJ, DAE, 3DS, PLY, STL) again, optionally with a new import "
                "scale (e.g. 0.01 for models made in centimetres), and returns its size in metres (bounds), vertex and triangle "
                "counts, and for skinned / animated models the bone count and the animation clips (names for AnimationPlayer.Clip, "
                "lengths in seconds), and the materials with the textures they were given. Use it to check that a model has a sensible size before placing it.",
            .input = ToolSchema()
                         .string("path", "The model, e.g. 'Assets/Models/Tree.fbx'", true)
                         .number("scale", "New import scale (kept in the model's .meta)")
                         .number("rotateY", "New rotation around Y in degrees (0, 90, 180, 270): Mixamo / glTF characters face +Z, the engine's forward is -Z, so 180")
                         .boolean("convertUnits", "Convert the file's unit to meters (default on; FBX in centimeters)")
                         .boolean("convertClips", "Convert the takes to editable Studio clips in '<Model> Animations' (default on)")
                         .boolean("lods", "Make simplified copies, drawn when the model is far away (default on)")
                         .boolean("lightmapUvs", "Give every triangle a place of its own in a lightmap (default off; baking lightmaps turns it on where it is needed)")
                         .choice("rootMotion", "inPlace (default: walks stay on their entity, their speed is kept as rootSpeed) or keep", {"inPlace", "keep"})
                         .stringArray("excludeNodes", "Nodes whose meshes are left out, by name (* and ? match): packs that put every weapon / helmet variant in one file. [] = none. The result lists meshNodes"),
            .timeoutSeconds = 120,
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    fs::path path = pathFromUtf8(args.string("path"));
                    if (path.is_relative()) path = context_->project().root / path;
                    const AssetInfo* info = context_->assets().findByPath(path.lexically_normal());
                    if (!info || info->type != AssetType::Model) throw ToolError("'" + args.string("path") + "' is not a model asset (assets_list type=Model shows them).");
                    if (!isAssimpModel(info->path)) throw ToolError("'" + args.string("path") + "' is a modeler mesh (.polymesh): modeler_* tools edit it.");
                    ImportSettings settings = readImportSettings(info->path);
                    bool changed = false;
                    if (args.has("scale")) {
                        const double scale = args.number("scale");
                        if (!(scale > 0)) throw ToolError("The scale must be greater than 0.");
                        settings.scale = static_cast<float>(scale);
                        changed = true;
                    }
                    if (args.has("rotateY")) settings.rotateY = static_cast<float>(args.number("rotateY")), changed = true;
                    if (args.has("convertUnits")) settings.convertUnits = args.boolean("convertUnits", true), changed = true;
                    if (args.has("convertClips")) settings.convertClips = args.boolean("convertClips", true), changed = true;
                    if (args.has("lods")) settings.lods.enabled = args.boolean("lods", true), changed = true;
                    if (args.has("lightmapUvs")) settings.lightmap.enabled = args.boolean("lightmapUvs", true), changed = true;
                    if (args.has("excludeNodes")) {
                        settings.excludeNodes.clear();
                        for (const auto& name : args.get("excludeNodes"))
                            if (name.is_string() && !name.get<std::string>().empty()) settings.excludeNodes.push_back(name.get<std::string>());
                        changed = true;
                    }
                    if (args.has("rootMotion")) {
                        const std::string m = args.string("rootMotion");
                        if (m != "inPlace" && m != "keep") throw ToolError("rootMotion is 'inPlace' or 'keep'.");
                        settings.rootMotion = m == "keep" ? RootMotion::Keep : RootMotion::InPlace;
                        changed = true;
                    }
                    if (changed) writeImportSettings(info->path, settings);
                    ModelImport model;
                    std::string error;
                    if (!importModel(info->path, settings, model, &error) || !writeModelImport(context_->assets(), info->id, model, &error))
                        throw ToolError("Import failed: " + error);
                    const MeshData& mesh = model.mesh;
                    context_->renderer().invalidateMesh(info->id);
                    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
                    for (const MeshVertex& v : mesh.vertices)
                        for (int i = 0; i < 3; ++i) {
                            mn[i] = std::min(mn[i], v.position[i]);
                            mx[i] = std::max(mx[i], v.position[i]);
                        }
                    nlohmann::json out{{"path", info->relative},
                                       {"assetId", AssetDatabase::idToString(info->id)},
                                       {"scale", settings.scale},
                                       {"convertUnits", settings.convertUnits},
                                       {"convertClips", settings.convertClips},
                                       {"fileUnitInMeters", model.fileScale},
                                       {"rotateY", settings.rotateY},
                                       {"vertices", mesh.vertices.size()},
                                       {"triangles", mesh.indices.size() / 3},
                                       {"lightmapUvs", mesh.hasLightUvs()}};
                    if (!mesh.lods.empty()) {
                        nlohmann::json lods = nlohmann::json::array();
                        for (const MeshLod& lod : mesh.lods) lods.push_back({{"triangles", lod.indices.size() / 3}, {"error", lod.error}});
                        out["lods"] = std::move(lods);
                        if (!mesh.lodVertices.empty()) out["lodVertices"] = mesh.lodVertices.size();
                    }
                    if (!model.materials.empty()) {
                        nlohmann::json mats = nlohmann::json::array();
                        for (size_t i = 0; i < model.materials.size(); ++i) {
                            const ImportedMaterial& m = model.materials[i];
                            const AssetInfo* mat = i < mesh.submeshes.size() ? context_->assets().find(mesh.submeshes[i].material) : nullptr;
                            nlohmann::json mj{{"name", m.name}, {"material", mat ? mat->relative : ""}};
                            if (m.baseMap >= 0) mj["baseMap"] = model.textures[static_cast<size_t>(m.baseMap)].name;
                            if (m.normalMap >= 0) mj["normalMap"] = model.textures[static_cast<size_t>(m.normalMap)].name;
                            if (m.emissionMap >= 0) mj["emissionMap"] = model.textures[static_cast<size_t>(m.emissionMap)].name;
                            const std::pair<const char*, const ImportedChannel*> maps[] = {
                                {"occlusionMap", &m.occlusion}, {"roughnessMap", &m.roughness}, {"metallicMap", &m.metal}};
                            for (const auto& [key, c] : maps)
                                if (c->texture >= 0) mj[key] = model.textures[static_cast<size_t>(c->texture)].name;
                            mats.push_back(std::move(mj));
                        }
                        out["materials"] = mats;
                    }
                    if (!model.skeleton.bones.empty()) {
                        out["bones"] = model.skeleton.bones.size();
                        nlohmann::json clips = nlohmann::json::array();
                        for (const anim::AnimationClip& c : model.clips.clips)
                            clips.push_back({{"name", c.name},
                                             {"seconds", c.duration},
                                             {"rootSpeed", std::sqrt(c.rootVelocity.x * c.rootVelocity.x + c.rootVelocity.z * c.rootVelocity.z)}});
                        out["rootMotion"] = settings.rootMotion == RootMotion::Keep ? "keep" : "inPlace";
                        out["clips"] = clips;
                    }
                    if (!model.meshNodes.empty()) {
                        nlohmann::json nodes = nlohmann::json::array();
                        for (const auto& n : model.meshNodes) nodes.push_back(n.excluded ? n.name + " (excluded)" : n.name);
                        out["meshNodes"] = nodes;
                    }
                    if (!mesh.vertices.empty())
                        out["bounds"] = {{"min", {mn[0], mn[1], mn[2]}}, {"max", {mx[0], mx[1], mx[2]}}, {"size", {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]}}};
                    return ToolResult::json(out);
                },
        });
    }
};

}  // namespace

std::unique_ptr<EditorPackage> createModelImportEditor() { return std::make_unique<ModelImportModule>(); }

}  // namespace me::editor
