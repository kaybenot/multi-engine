#include "me/rendering/RenderingAssets.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/assets/TextureFile.h"
#include "me/rendering/Environment.h"
#include "me/rendering/LensFlare.h"
#include "me/rendering/ReflectionProbe.h"
#include "me/rendering/VfxEffect.h"
#include "me/core/VirtualFiles.h"

namespace me {

namespace {

AssetLoaderSet& loaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions foliage;
            foliage.kind = AssetType::Foliage;
            foliage.label = "foliage";
            manager.registerLoader<FoliageAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<FoliageAsset> {
                    auto asset = std::make_shared<FoliageAsset>();
                    return readFoliage(file, asset->instances, error) ? asset : nullptr;
                },
                [](const FoliageAsset& asset) { return sizeof(FoliageAsset) + asset.instances.capacity() * sizeof(FoliageInstance); }, foliage);
            AssetLoaderOptions renderTexture;
            renderTexture.kind = AssetType::RenderTexture;
            renderTexture.label = "render texture";
            manager.registerLoader<RenderTextureAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<RenderTextureAsset> {
                    auto asset = std::make_shared<RenderTextureAsset>();
                    return readRenderTexture(file, *asset, error) ? asset : nullptr;
                },
                nullptr, renderTexture);
            AssetLoaderOptions probe;
            probe.kind = AssetType::ReflectionProbe;
            probe.budget = size_t{32} << 20;
            probe.label = "reflection probe";
            manager.registerLoader<ReflectionProbeAsset>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<ReflectionProbeAsset> {
                    auto asset = std::make_shared<ReflectionProbeAsset>();
                    return readReflectionProbe(file, *asset, error) ? asset : nullptr;
                },
                [](const ReflectionProbeAsset& asset) {
                    size_t bytes = sizeof(ReflectionProbeAsset);
                    for (const auto& mip : asset.mips) bytes += mip.capacity() * 2;
                    return bytes;
                },
                probe);
            AssetLoaderOptions profile;
            profile.kind = AssetType::VolumeProfile;
            profile.label = "volume profile";
            manager.registerLoader<VolumeProfile>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<VolumeProfile> {
                    auto asset = std::make_shared<VolumeProfile>();
                    return readVolumeProfile(file, *asset, error) ? asset : nullptr;
                },
                [](const VolumeProfile& p) {
                    return sizeof(VolumeProfile) + p.overrides.capacity() * sizeof(VolumeProfile::Override) + p.inactiveEffects.capacity() * sizeof(uint16_t);
                },
                profile);
            AssetLoaderOptions flare;
            flare.kind = AssetType::LensFlare;
            flare.label = "lens flare";
            manager.registerLoader<LensFlareLook>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<LensFlareLook> {
                    auto asset = std::make_shared<LensFlareLook>();
                    return readLensFlare(file, *asset, error) ? asset : nullptr;
                },
                [](const LensFlareLook& look) { return sizeof(LensFlareLook) + look.elements.capacity() * sizeof(LensFlareElement); }, flare);

            // ---- what renderers draw from
            AssetLoaderOptions mesh;
            mesh.importedExtension = ".mesh";
            mesh.kind = AssetType::Model;
            mesh.optional = true;  // not imported: the renderer says so (and draws the error mesh)
            mesh.budget = size_t{32} << 20;
            mesh.label = "mesh";
            manager.registerLoader<MeshData>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<MeshData> {
                    auto data = std::make_shared<MeshData>();
                    return readMesh(file, *data, error) ? data : nullptr;
                },
                [](const MeshData& m) {
                    size_t bytes = sizeof(MeshData) + m.vertices.capacity() * sizeof(MeshVertex) + m.indices.capacity() * sizeof(uint32_t) +
                                   m.lodVertices.capacity() * sizeof(MeshVertex) + m.skin.capacity() * sizeof(SkinVertex) + m.submeshes.capacity() * sizeof(SubMesh);
                    for (const MeshLod& lod : m.lods) bytes += sizeof(MeshLod) + lod.indices.capacity() * sizeof(uint32_t) + lod.parts.capacity() * sizeof(SubMesh);
                    return bytes;
                },
                mesh);
            AssetLoaderOptions texture;
            texture.importedExtension = ".tex";
            texture.optional = true;  // (no kind: AssetManager::preloadSet reads what is streamed, the TextureFile below)
            texture.budget = size_t{64} << 20;
            texture.label = "texture";
            manager.registerLoader<TextureData>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<TextureData> {
                    auto data = std::make_shared<TextureData>();
                    return readTextureForDevice(file, *data, error) ? data : nullptr;
                },
                [](const TextureData& t) {
                    size_t bytes = sizeof(TextureData);
                    for (const auto& mip : t.mips) bytes += mip.capacity();
                    return bytes;
                },
                texture);
            AssetLoaderOptions streamed;
            streamed.importedExtension = ".tex";
            streamed.kind = AssetType::Texture;
            streamed.optional = true;
            streamed.budget = size_t{32} << 20;
            streamed.label = "texture levels";
            manager.registerLoader<TextureFile>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<TextureFile> {
                    auto data = std::make_shared<TextureFile>();
                    return readTextureFile(file, *data, error) ? data : nullptr;
                },
                [](const TextureFile& t) {
                    size_t bytes = sizeof(TextureFile);
                    for (const auto& mip : t.tail.mips) bytes += mip.capacity();
                    return bytes;
                },
                streamed);
            AssetLoaderOptions material;
            material.kind = AssetType::Material;
            material.label = "material";
            manager.registerLoader<MaterialFile>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<MaterialFile> {
                    auto data = std::make_shared<MaterialFile>();
                    return readMaterialFile(file, *data, error) ? data : nullptr;
                },
                nullptr, material);
            AssetLoaderOptions shader;
            shader.importedExtension = ".shader";
            shader.kind = AssetType::ShaderGraph;
            shader.optional = true;  // not compiled: the material says so
            shader.label = "shader";
            manager.registerLoader<CompiledShader>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<CompiledShader> {
                    auto data = std::make_shared<CompiledShader>();
                    return readCompiledShader(file, *data, error) ? data : nullptr;
                },
                nullptr, shader);
            AssetLoaderOptions effect;
            effect.importedExtension = ".vfxc";
            effect.kind = AssetType::VisualEffect;
            effect.optional = true;
            effect.label = "visual effect";
            manager.registerLoader<vfx::CompiledEffect>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<vfx::CompiledEffect> {
                    auto data = std::make_shared<vfx::CompiledEffect>();
                    return vfx::readCompiledEffect(file, *data, error) ? data : nullptr;
                },
                nullptr, effect);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<FoliageAsset>();
            manager.unregisterLoader<RenderTextureAsset>();
            manager.unregisterLoader<ReflectionProbeAsset>();
            manager.unregisterLoader<VolumeProfile>();
            manager.unregisterLoader<LensFlareLook>();
            manager.unregisterLoader<MeshData>();
            manager.unregisterLoader<TextureData>();
            manager.unregisterLoader<TextureFile>();
            manager.unregisterLoader<MaterialFile>();
            manager.unregisterLoader<CompiledShader>();
            manager.unregisterLoader<vfx::CompiledEffect>();
        });
    return set;
}

}  // namespace

void registerRenderingAssetLoaders() { loaders().ensure(); }
void unregisterRenderingAssetLoaders() { loaders().remove(); }

bool parseRenderTexture(std::string_view text, RenderTextureAsset& out, std::string* error) {
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object()) {
        if (error) *error = "not a render texture (a JSON object with width and height)";
        return false;
    }
    auto size = [&](const char* key, uint32_t& value) {
        const auto it = j.find(key);
        if (it == j.end() || !it->is_number()) return;
        const double v = it->get<double>();
        value = static_cast<uint32_t>(std::clamp(v, static_cast<double>(RenderTextureAsset::kMinSize), static_cast<double>(RenderTextureAsset::kMaxSize)));
    };
    out = RenderTextureAsset{};
    size("width", out.width);
    size("height", out.height);
    return true;
}

std::string renderTextureJson(const RenderTextureAsset& asset) {
    const nlohmann::ordered_json j = {{"version", 1}, {"width", asset.width}, {"height", asset.height}};
    return j.dump(2) + "\n";
}

bool readRenderTexture(const std::filesystem::path& file, RenderTextureAsset& out, std::string* error) {
    std::string text;
    if (!vfs::read(file, text)) {  // loose, or in a game build's content package
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    std::string why;
    if (parseRenderTexture(text, out, &why)) return true;
    if (error) *error = file.string() + ": " + why;
    return false;
}

bool writeRenderTexture(const std::filesystem::path& file, const RenderTextureAsset& asset, std::string* error) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << renderTextureJson(asset);
    return static_cast<bool>(out);
}

std::shared_ptr<const RenderTextureAsset> renderTextureAsset(uint64_t id) {
    if (id == 0) return nullptr;
    const AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(id) : nullptr;
    if (!info || info->type != AssetType::RenderTexture) return nullptr;  // (asked of every texture: no warnings for the others)
    loaders().ensure();
    return AssetManager::instance().get<RenderTextureAsset>(id);
}

std::shared_ptr<const ReflectionProbeAsset> reflectionProbeAsset(uint64_t id) {
    if (id == 0) return nullptr;
    loaders().ensure();
    return AssetManager::instance().get<ReflectionProbeAsset>(id);
}

std::shared_ptr<const FoliageAsset> foliageAsset(uint64_t id) {
    if (id == 0) return nullptr;
    loaders().ensure();
    return AssetManager::instance().get<FoliageAsset>(id);
}

}  // namespace me
