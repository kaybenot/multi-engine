#include "me/terrain/GeneratedTerrain.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/core/Hash.h"
#include "me/core/VirtualFiles.h"
#include "me/terrain/TerrainGenerator.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainVolumes.h"

namespace me {

namespace {

constexpr uint64_t kFormat = 1;  // of what is written: another number makes every generated terrain again

struct Known {
    std::shared_mutex mutex;
    struct Terrain {
        TerrainInfo info;
        uint32_t users = 0;  // generatedTerrain minus forgetGeneratedTerrain
    };
    std::unordered_map<uint64_t, Terrain> terrains;
    // contents of the sources, looked at again when the file changed
    struct Content {
        FileStamp stamp = 0;
        uint64_t hash = 0;
    };
    std::unordered_map<uint64_t, Content> contents;
};

Known& known() {
    static Known* k = new Known();
    return *k;
}

// 0: the file cannot be read.
uint64_t contentHash(uint64_t asset) {
    const AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(asset) : nullptr;
    if (!info) return 0;
    Known& k = known();
    const AssetManager& manager = AssetManager::instance();
    std::unique_lock lock(k.mutex);
    const auto it = k.contents.find(asset);
    if (it != k.contents.end() && !manager.hotReload()) return it->second.hash;
    const FileStamp stamp = manager.fileStamp(info->path);
    if (it != k.contents.end() && it->second.stamp == stamp) return it->second.hash;
    std::string text;
    if (!vfs::read(info->path, text)) return 0;
    // (line endings are not part of it: a checkout on Windows must give the same ground)
    std::erase(text, '\r');
    const uint64_t hash = std::max<uint64_t>(1, fnv1a64(text));
    k.contents[asset] = {stamp, hash};
    return hash;
}

uint64_t withFloat(uint64_t h, float v) { return hashCombine(h, std::bit_cast<uint32_t>(v == 0.0f ? 0.0f : v)); }  // (-0 is 0)

bool generate(const TerrainRecipe& recipe, const GeneratedFiles& files, std::string* error) {
    TerrainGenerator* generator = TerrainGenerators::instance().find(recipe.generator);
    if (!generator) {
        if (error) *error = "no generator \"" + recipe.generator + "\" (is its package enabled?)";
        return false;
    }
    const std::shared_ptr<const TerrainMaterial> material = recipe.material ? TerrainStore::instance().material(recipe.material) : nullptr;
    const bool masks = material && material->usesMasks();
    TerrainData data;
    // (paint nobody asked for: the smallest there is)
    data.create(recipe.resolution, recipe.size, 0.0f, masks ? recipe.paintResolution : 32);
    TerrainGeneratorRequest request;
    request.asset = recipe.source;
    request.seed = recipe.seed;
    request.origin = recipe.origin;
    request.size = recipe.size;
    request.resolution = data.resolution();
    request.maskResolution = masks ? data.paintResolution() : 0;
    TerrainGeneratorResult result;
    if (!generator->generate(request, result)) {
        if (error) *error = result.error.empty() ? "the generator failed" : result.error;
        return false;
    }
    if (result.heights.size() != data.heights().size()) {
        if (error) *error = "the generator made another number of heights than asked for";
        return false;
    }
    float lowest = result.heights[0], highest = result.heights[0];
    for (const float h : result.heights) {
        if (!std::isfinite(h)) {
            if (error) *error = "the generator made a height that is not a number";
            return false;
        }
        lowest = std::min(lowest, h);
        highest = std::max(highest, h);
    }
    const bool fixed = recipe.maxHeight > recipe.minHeight;
    if (fixed) {
        lowest = recipe.minHeight;
        highest = recipe.maxHeight;
        // to the steps of the file already here: collision and drawing get the same heights
        const float range = highest - lowest;
        for (float& h : result.heights) h = lowest + std::round((std::clamp(h, lowest, highest) - lowest) / range * 65535.0f) / 65535.0f * range;
    }
    data.setGenerated(result.heights);
    data.setMasks(std::move(result.masks));
    const int n = static_cast<int>(data.resolution());
    composeTerrain(data, recipe.origin, {}, {0, 0, n, n}, material.get());
    if (!data.saveFinal(files.file(".terrain"), lowest, highest, error) || !data.writeCollision(files.file(".hcol"), error)) return false;
    for (uint32_t level = 1; level < TerrainData::lodCount(data.resolution()); ++level)
        if (!data.lod(level).saveFinal(files.file(("." + std::to_string(level) + ".tlod").c_str()), lowest, highest, error)) return false;
    return true;
}

}  // namespace

uint64_t generatedTerrain(const TerrainRecipe& wanted, std::string* error) {
    TerrainRecipe recipe = wanted;
    recipe.resolution = TerrainData::validResolution(recipe.resolution);
    if (!(recipe.size > 0.0f) || !std::isfinite(recipe.size)) {
        if (error) *error = "a terrain needs a size";
        return 0;
    }
    const uint64_t source = contentHash(recipe.source);
    if (!source) {
        if (error) *error = "no source to generate from (asset " + AssetDatabase::idToString(recipe.source) + ")";
        return 0;
    }
    const TerrainGenerator* generator = TerrainGenerators::instance().find(recipe.generator);
    if (!generator) {
        if (error) *error = "no generator \"" + recipe.generator + "\" (is its package enabled?)";
        return 0;
    }
    const bool masks = recipe.material && TerrainStore::instance().material(recipe.material)->usesMasks();
    uint64_t id = hashCombine(fnv1a64(recipe.generator), kFormat);
    id = hashCombine(id, generator->version());
    id = hashCombine(id, source);
    id = hashCombine(id, recipe.seed);
    for (const float v : {recipe.origin.x, recipe.origin.y, recipe.origin.z, recipe.size, recipe.minHeight, recipe.maxHeight}) id = withFloat(id, v);
    id = hashCombine(id, recipe.resolution);
    if (masks) id = hashCombine(hashCombine(id, contentHash(recipe.material)), recipe.paintResolution);
    if (id == 0 || isBuiltinAsset(id)) id = ~id;

    Known& k = known();
    std::unique_lock lock(k.mutex);
    Known::Terrain& t = k.terrains[id];
    if (t.users++ > 0) return id;
    t.info.resolution = recipe.resolution;
    t.info.size = recipe.size;
    // (without fixed limits the range is known once it is made)
    t.info.minHeight = recipe.maxHeight > recipe.minHeight ? recipe.minHeight : -10000.0f;
    t.info.maxHeight = recipe.maxHeight > recipe.minHeight ? recipe.maxHeight : 10000.0f;
    t.info.lods = TerrainData::lodCount(recipe.resolution);
    GeneratedAssets::instance().add(id, AssetType::Terrain, ".terrain", [recipe](const GeneratedFiles& files, std::string* e) { return generate(recipe, files, e); });
    return id;
}

bool makeGeneratedTerrain(uint64_t asset, std::string* error) {
    GeneratedAssets& assets = GeneratedAssets::instance();
    const std::filesystem::path file = assets.file(asset, ".terrain"), collision = assets.file(asset, ".hcol");
    if (file.empty()) {
        if (error) *error = "not a generated terrain";
        return false;
    }
    return assets.prepare(file, error) && assets.prepare(collision, error);
}

void forgetGeneratedTerrain(uint64_t asset) {
    Known& k = known();
    std::unique_lock lock(k.mutex);
    const auto it = k.terrains.find(asset);
    if (it == k.terrains.end() || --it->second.users > 0) return;
    k.terrains.erase(it);
    GeneratedAssets::instance().remove(asset);
}

bool generatedTerrainInfo(uint64_t asset, TerrainInfo& out) {
    if (GeneratedAssets::instance().count() == 0) return false;
    Known& k = known();
    std::shared_lock lock(k.mutex);
    const auto it = k.terrains.find(asset);
    if (it == k.terrains.end()) return false;
    out = it->second.info;
    return true;
}

}  // namespace me
