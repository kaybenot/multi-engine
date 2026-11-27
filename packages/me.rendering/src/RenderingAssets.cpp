#include "me/rendering/RenderingAssets.h"

#include "me/assets/AssetManager.h"
#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/rendering/Environment.h"
#include "me/rendering/VfxEffect.h"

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
                    return sizeof(MeshData) + m.vertices.capacity() * sizeof(MeshVertex) + m.indices.capacity() * sizeof(uint32_t) +
                           m.skin.capacity() * sizeof(SkinVertex) + m.submeshes.capacity() * sizeof(SubMesh);
                },
                mesh);
            AssetLoaderOptions texture;
            texture.importedExtension = ".tex";
            texture.kind = AssetType::Texture;
            texture.optional = true;
            texture.budget = size_t{64} << 20;
            texture.label = "texture";
            manager.registerLoader<TextureData>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<TextureData> {
                    auto data = std::make_shared<TextureData>();
                    return readTexture(file, *data, error) ? data : nullptr;
                },
                [](const TextureData& t) {
                    size_t bytes = sizeof(TextureData);
                    for (const auto& mip : t.mips) bytes += mip.capacity();
                    return bytes;
                },
                texture);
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
            manager.unregisterLoader<VolumeProfile>();
            manager.unregisterLoader<MeshData>();
            manager.unregisterLoader<TextureData>();
            manager.unregisterLoader<MaterialFile>();
            manager.unregisterLoader<CompiledShader>();
            manager.unregisterLoader<vfx::CompiledEffect>();
        });
    return set;
}

}  // namespace

void registerRenderingAssetLoaders() { loaders().ensure(); }
void unregisterRenderingAssetLoaders() { loaders().remove(); }

std::shared_ptr<const FoliageAsset> foliageAsset(uint64_t id) {
    if (id == 0) return nullptr;
    loaders().ensure();
    return AssetManager::instance().get<FoliageAsset>(id);
}

}  // namespace me
