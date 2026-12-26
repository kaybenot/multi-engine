#pragma once
// Editor-only model import: FBX / glTF / OBJ / DAE / 3DS / PLY / STL via assimp, converted into
// the engine's own formats in Library/Imported. Games never link assimp.
//   <id>.mesh   vertices + indices (+ skin weights for skinned models)
//   <id>.skel   the skeleton (models with bones or animated nodes), package me.animation
//   <id>.anim   the animation clips of the file, package me.animation
#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "me/animation/AnimationClip.h"
#include "me/animation/Skeleton.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "MeshUnwrap.h"
#include "me/assets/MeshLods.h"

namespace me::editor {

enum class RootMotion : uint8_t {
    InPlace,  // the clips' horizontal movement of the root bone is removed (kept as AnimationClip::rootVelocity)
    Keep,     // clips move the model away from its entity, as authored
};

// Stored in the model's .meta file.
struct ImportSettings {
    float scale = 1.0f;          // "importScale": multiplies everything
    bool convertUnits = true;    // "convertUnits": the file's unit -> meters (FBX in centimeters: x 0.01)
    float rotateY = 0.0f;        // "rotateY", degrees: Mixamo / glTF characters face +Z, the engine's forward is -Z (use 180)
    RootMotion rootMotion = RootMotion::InPlace;  // "rootMotion": "inPlace" / "keep"
    // "excludeNodes": nodes whose meshes are left out (and their children's), by name, * and ? match any text /
    // one character. Packs often put every variant in one file (all weapons in the hand, all helmets): keep one.
    std::vector<std::string> excludeNodes;
    // "restFrame", BVH motion capture: the frame of the motion that is the skeleton's rest pose (-1: the file's
    // offsets without rotation; many captures stand in a T-pose at frame 0)
    int restFrame = -1;
    // "animation": {"convert": false} turns off converting the takes to Studio clips (on by default, existing projects
    // included: docs/design/animation-studio.md)
    bool convertClips = true;
    // "lods": {"enabled": true, "count": 6, "reduction": 0.5, "minTriangles": 64, "maxError": 0.1, "thinLeaves": true, "extraVertices": 1, "checkPictures": true}: simplified copies for
    // drawing the model far away (docs/design/mesh-lod.md); only what differs from the defaults is written
    MeshLodSettings lods;
    UnwrapSettings lightmap;  // "lightmap" (MeshUnwrap.h): places in a lightmap for its triangles
};

// A model file this package imports: AssetType::Model but not the modeler's .polymesh.
bool isAssimpModel(const std::filesystem::path& file);

ImportSettings readImportSettings(const std::filesystem::path& modelFile);
void writeImportSettings(const std::filesystem::path& modelFile, const ImportSettings& settings);

// A texture of the model file: embedded in it (FBX from Mixamo) or a file next to it.
struct ImportedTexture {
    enum class Kind : uint8_t { Color, Normal, Data };
    std::string name;               // file name to write, e.g. "Paladin_diffuse.png"
    std::vector<uint8_t> data;      // embedded: the image file's bytes
    std::filesystem::path file;     // external: the file on disk
    Kind kind = Kind::Color;
};

// One channel of a texture (a map in greys has the same in all of them).
struct ImportedChannel {
    int texture = -1;     // into ModelImport::textures (-1: none)
    int channel = 0;      // 0-3: red, green, blue, alpha
    bool invert = false;  // smoothness (gloss) where roughness is wanted
};

// A material of the model file. Written as "<model> Materials/<name>.mat" on the Standard Lit
// shader graph; an existing .mat is kept when it has been edited. docs/design/material-maps.md
struct ImportedMaterial {
    std::string name;
    std::array<float, 4> baseColor{1, 1, 1, 1};  // sRGB
    float metallic = 0.0f;    // multiplies the metallic map
    float smoothness = 0.3f;  // roughness = 1 - smoothness multiplies the roughness map
    float normalStrength = 1.0f;
    float occlusionStrength = 1.0f;
    std::array<float, 3> emission{0, 0, 0};  // linear, may exceed 1; multiplies the emission map
    int baseMap = -1;    // into ModelImport::textures
    int normalMap = -1;
    int emissionMap = -1;
    // Where occlusion, roughness and metallic come from. One texture that holds them the way Standard Lit reads them
    // (red, green, blue: glTF) is used as it is, everything else is packed into "<name>_ORM.png".
    ImportedChannel occlusion, roughness, metal;
    float fileMetallic = 0.0f, fileSmoothness = 0.3f;  // what the file's numbers say, maps or not
    // Clear coat, sheen and glass of glTF files (KHR_materials_*): the material's type, and the values and maps it adds
    // to those of Standard Lit, by property.
    SurfaceType surface = SurfaceType::Standard;
    std::map<std::string, std::array<float, 4>> typeValues;
    std::map<std::string, int> typeMaps;

    bool hasOrm() const { return occlusion.texture >= 0 || roughness.texture >= 0 || metal.texture >= 0; }
    // The texture that already is an ORM map for this material, or -1. (Its red channel may not be occlusion: then
    // occlusionStrength is 0.)
    int readyOrm() const;
};

struct ModelImport {
    MeshLodSettings lods;           // how writeModelImport() simplifies the mesh (from the import settings)
    UnwrapSettings lightmap;        // the same for its places in a lightmap
    MeshData mesh;                  // skinned (mesh.skin) when the skeleton is not empty
    anim::Skeleton skeleton;        // empty: a static model (its node transforms are baked in)
    anim::AnimationClipSet clips;
    float fileScale = 1.0f;         // the file's unit in meters (FBX in centimeters: 0.01)
    // Models with textures: a material per part (mesh.submeshes[i] uses materials[i]). Models
    // without textures keep their colors in the vertices and need no materials.
    std::vector<ImportedTexture> textures;
    std::vector<ImportedMaterial> materials;
    // Nodes of the file that hold meshes (in file order), and whether ImportSettings::excludeNodes left them out.
    struct MeshNode {
        std::string name;
        bool excluded = false;
    };
    std::vector<MeshNode> meshNodes;
};

// Skinned / animated files keep their node hierarchy as a skeleton; parts that are not skinned
// but hang under a node (a sword under a hand) follow that node rigidly.
bool importModel(const std::filesystem::path& source, const ImportSettings& settings, ModelImport& out, std::string* error);
// Writes <id>.mesh (+ .skel and .anim, or removes stale ones), and for models with textures the
// textures and materials next to the model (plus Assets/Shaders/Standard Lit.shadergraph).
bool writeModelImport(AssetDatabase& assets, AssetId id, ModelImport& model, std::string* error);
// True once after an import created files in Assets (textures, materials): they need importing too.
bool takeCreatedAssets();

// Imports every model whose .mesh is missing, older than the source / its .meta, or written by an
// older importer. Returns the ids that were (re)imported.
std::vector<AssetId> importOutdatedModels(AssetDatabase& assets, bool force = false);

}  // namespace me::editor
