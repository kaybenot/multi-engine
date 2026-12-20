#include "StudioRigFiles.h"

#include <nlohmann/json.hpp>

#include "me/animation/AnimationSystem.h"
#include "me/assets/Scene.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
fs::path metaOf(const fs::path& file) { return fs::path(file).concat(".meta"); }

anim::RigLoader loaderFor(AssetDatabase& assets) {
    return [&assets](uint64_t id, anim::Rig& out, std::string& error) {
        const AssetInfo* info = assets.find(id);
        if (!info) {
            error = "no such asset";
            return false;
        }
        return anim::readRig(info->path, out, &error);
    };
}
}  // namespace

uint64_t modelRig(const AssetInfo& model) {
    json j;
    if (!scene::readJson(metaOf(model.path), j) || !j.is_object()) return 0;
    return AssetDatabase::idFromString(j.value("rig", std::string()));
}

bool rebakeModel(AssetDatabase& assets, const AssetInfo& model, std::string* error) {
    const fs::path skel = assets.importedPath(model.id, ".skel");
    anim::Skeleton skeleton;
    if (!fs::exists(skel) || !anim::readSkeleton(skel, skeleton, error)) {
        if (error && error->empty()) *error = "the model has no imported skeleton";
        return false;
    }
    json meta;
    scene::readJson(metaOf(model.path), meta);
    std::vector<std::string> warnings;
    anim::applyModelSettings(skeleton, meta, loaderFor(assets), &warnings);
    if (!anim::writeSkeleton(skel, skeleton, error)) return false;
    anim::AnimationAssets::instance().poll();  // the skeleton is read again (posing, previews, play mode)
    if (error && !warnings.empty()) *error = warnings.front();
    return true;
}

bool assignRig(AssetDatabase& assets, const AssetInfo& model, uint64_t rig, std::string* error) {
    json j;
    scene::readJson(metaOf(model.path), j);  // the id and the import settings stay
    if (!j.is_object()) j = json::object();
    if (rig) j["rig"] = AssetDatabase::idToString(rig);
    else j.erase("rig");
    if (!scene::writeJson(metaOf(model.path), j, error)) return false;
    return rebakeModel(assets, model, error);
}

int rebakeModelsUsing(AssetDatabase& assets, uint64_t rig) {
    int count = 0;
    if (!rig) return 0;
    for (const AssetInfo* info : assets.list(AssetType::Model))
        if (modelRig(*info) == rig && rebakeModel(assets, *info)) ++count;
    return count;
}

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const char* extension) {
    fs::path file = folder / pathFromUtf8(stem + extension);
    for (int i = 2; fs::exists(file); ++i) file = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return file;
}

fs::path createRigForModel(AssetDatabase& assets, const AssetInfo& model, anim::RigTemplate kind, std::string* error) {
    auto skeleton = anim::AnimationAssets::instance().skeleton(model.id);
    if (!skeleton || skeleton->bones.empty()) {
        if (error) *error = "the model has no skeleton";
        return {};
    }
    anim::Rig rig;
    if (!anim::makeRig(*skeleton, kind, rig, error)) return {};
    rig.skeleton = model.id;
    const fs::path file = uniqueFile(model.path.parent_path(), pathToUtf8(model.path.stem()) + " Rig", ".rig");
    if (!anim::writeRig(file, rig, error)) return {};
    const AssetId id = assets.ensure(file);
    if (!id) {
        if (error) *error = "the rig file could not be registered";
        return {};
    }
    if (!assignRig(assets, model, id, error)) return {};
    return file;
}

}  // namespace me::editor
