#include "ModelImporter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#include <assimp/Importer.hpp>
#include <assimp/config.h>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using anim::BoneTransform;
using anim::Mat34;
using anim::Quat;

namespace {
fs::path metaOf(const fs::path& file) {
    fs::path m = file;
    m += ".meta";
    return m;
}

constexpr float kClipSampleRate = 30.0f;  // clips are resampled to this many frames per second

// What the import settings put on the model's root: rotation around Y, then a uniform scale.
struct RootTransform {
    float scale = 1.0f;
    Quat rotation;
    Mat34 matrix() const { return anim::toMatrix({{}, rotation, {scale, scale, scale}}); }
    BoneTransform apply(const BoneTransform& t) const {
        return {anim::rotate(rotation, t.translation * scale), anim::normalize(rotation * t.rotation), t.scale * scale};
    }
};

Mat34 toMat34(const aiMatrix4x4& a) {
    Mat34 r;
    const float rows[3][4] = {{a.a1, a.a2, a.a3, a.a4}, {a.b1, a.b2, a.b3, a.b4}, {a.c1, a.c2, a.c3, a.c4}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j) r.m[i][j] = rows[i][j];
    return r;
}

// Normals move with the inverse transpose of a matrix's 3x3 part.
Vec3 transformNormal(const Mat34& inverseOfM, Vec3 n) {
    const Vec3 r{inverseOfM.m[0][0] * n.x + inverseOfM.m[1][0] * n.y + inverseOfM.m[2][0] * n.z,
                 inverseOfM.m[0][1] * n.x + inverseOfM.m[1][1] * n.y + inverseOfM.m[2][1] * n.z,
                 inverseOfM.m[0][2] * n.x + inverseOfM.m[1][2] * n.y + inverseOfM.m[2][2] * n.z};
    return normalize(r);
}

// The color of a mesh's material (baked into its vertices for now).
aiColor4D baseColor(const aiScene* scene, const aiMesh* mesh) {
    aiColor4D base(1, 1, 1, 1);
    if (mesh->mMaterialIndex < scene->mNumMaterials) {
        const aiMaterial* mat = scene->mMaterials[mesh->mMaterialIndex];
        if (mat->Get(AI_MATKEY_BASE_COLOR, base) != AI_SUCCESS) mat->Get(AI_MATKEY_COLOR_DIFFUSE, base);
    }
    return base;
}

// The vertex attributes every path shares (position / normal given in the mesh's final space).
MeshVertex makeVertex(const aiColor4D& base, const aiMesh* mesh, unsigned i, Vec3 position, Vec3 normal) {
    MeshVertex v{};
    v.position[0] = position.x;
    v.position[1] = position.y;
    v.position[2] = position.z;
    v.normal[0] = normal.x;
    v.normal[1] = normal.y;
    v.normal[2] = normal.z;
    aiColor4D c = base;
    if (mesh->HasVertexColors(0)) {
        const aiColor4D& vc = mesh->mColors[0][i];
        c = aiColor4D(c.r * vc.r, c.g * vc.g, c.b * vc.b, c.a * vc.a);
    }
    v.color = packColor(c.r, c.g, c.b, c.a);
    if (mesh->HasTextureCoords(0)) {
        v.uv[0] = mesh->mTextureCoords[0][i].x;
        v.uv[1] = mesh->mTextureCoords[0][i].y;
    }
    return v;
}

void appendFaces(const aiMesh* mesh, uint32_t first, std::vector<uint32_t>& indices) {
    for (unsigned f = 0; f < mesh->mNumFaces; ++f) {
        const aiFace& face = mesh->mFaces[f];
        if (face.mNumIndices != 3) continue;
        for (int k = 0; k < 3; ++k) indices.push_back(first + face.mIndices[k]);
    }
}

// ---- static models: the whole node hierarchy is baked into the vertices (assimp does it)
bool importStatic(const aiScene* scene, const RootTransform& root, MeshData& out, std::string* error) {
    out = MeshData{};
    for (unsigned m = 0; m < scene->mNumMeshes; ++m) {
        const aiMesh* mesh = scene->mMeshes[m];
        if (!(mesh->mPrimitiveTypes & aiPrimitiveType_TRIANGLE)) continue;
        const uint32_t first = static_cast<uint32_t>(out.vertices.size());
        const aiColor4D base = baseColor(scene, mesh);
        for (unsigned i = 0; i < mesh->mNumVertices; ++i) {
            const aiVector3D& p = mesh->mVertices[i];
            const Vec3 n = mesh->HasNormals() ? Vec3{mesh->mNormals[i].x, mesh->mNormals[i].y, mesh->mNormals[i].z} : Vec3{0, 1, 0};
            out.vertices.push_back(makeVertex(base, mesh, i, anim::rotate(root.rotation, Vec3{p.x, p.y, p.z} * root.scale), anim::rotate(root.rotation, n)));
        }
        appendFaces(mesh, first, out.indices);
    }
    if (out.indices.empty()) {
        if (error) *error = "no triangles in file";
        return false;
    }
    computeBounds(out);
    return true;
}

// ---- skinned / animated models
struct NodeInfo {
    const aiNode* node = nullptr;
    int parent = -1;
    Mat34 global;  // in the file's units (before the import scale)
};

// Interpolated key of an assimp channel at `ticks`.
Vec3 sampleVec(const aiVectorKey* keys, unsigned count, double ticks) {
    if (count == 1 || ticks <= keys[0].mTime) return {keys[0].mValue.x, keys[0].mValue.y, keys[0].mValue.z};
    for (unsigned i = 0; i + 1 < count; ++i) {
        if (ticks < keys[i + 1].mTime) {
            const double span = keys[i + 1].mTime - keys[i].mTime;
            const float t = span > 0 ? static_cast<float>((ticks - keys[i].mTime) / span) : 0.0f;
            const aiVector3D& a = keys[i].mValue;
            const aiVector3D& b = keys[i + 1].mValue;
            return lerp(Vec3{a.x, a.y, a.z}, Vec3{b.x, b.y, b.z}, t);
        }
    }
    const aiVector3D& l = keys[count - 1].mValue;
    return {l.x, l.y, l.z};
}

Quat sampleQuat(const aiQuatKey* keys, unsigned count, double ticks) {
    auto q = [](const aiQuaternion& v) { return anim::normalize(Quat{v.x, v.y, v.z, v.w}); };
    if (count == 1 || ticks <= keys[0].mTime) return q(keys[0].mValue);
    for (unsigned i = 0; i + 1 < count; ++i) {
        if (ticks < keys[i + 1].mTime) {
            const double span = keys[i + 1].mTime - keys[i].mTime;
            const float t = span > 0 ? static_cast<float>((ticks - keys[i].mTime) / span) : 0.0f;
            return anim::normalize(anim::slerp(q(keys[i].mValue), q(keys[i + 1].mValue), t));
        }
    }
    return q(keys[count - 1].mValue);
}

template <class T, class Same>
void collapseIfConstant(std::vector<T>& keys, Same same) {
    for (size_t i = 1; i < keys.size(); ++i)
        if (!same(keys[0], keys[i])) return;
    keys.resize(1);
}

// Names exporters give every take ("mixamo.com", "Take 001"): such clips are named after the file.
bool genericClipName(std::string name) {
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const char* generic[] = {"", "mixamo.com", "take 001", "take 01", "take 1", "take001", "default take", "unreal take", "animation", "scene",
                                    "anim", "action", "armatureaction"};
    for (const char* g : generic)
        if (name == g) return true;
    return false;
}

std::string clipName(const aiAnimation* a, size_t index, const std::string& fileStem) {
    std::string name = a->mName.C_Str();
    const size_t bar = name.find_last_of('|');  // Blender: "Armature|Run"
    if (bar != std::string::npos) name = name.substr(bar + 1);
    if (genericClipName(name)) name = fileStem;
    if (name.empty()) name = "Take " + std::to_string(index + 1);
    if (name.size() > 63) name.resize(63);  // fits AnimationPlayer.Clip
    return name;
}

// Clips that walk away from their entity: the horizontal movement of the motion bone (the
// shallowest bone with animated translation, e.g. the hips) is taken out of every frame and kept
// as the clip's average velocity. Vertical movement (bobbing, jumps) stays.
void makeInPlace(const anim::Skeleton& skeleton, anim::AnimationClip& clip) {
    int motionTrack = -1, bestDepth = 1 << 30;
    for (size_t k = 0; k < clip.tracks.size(); ++k) {
        if (clip.tracks[k].translations.size() < 2) continue;
        const int bone = skeleton.findHash(clip.tracks[k].boneHash);
        if (bone < 0) continue;
        int depth = 0;
        for (int b = bone; skeleton.bones[static_cast<size_t>(b)].parent >= 0; b = skeleton.bones[static_cast<size_t>(b)].parent) ++depth;
        if (depth < bestDepth) bestDepth = depth, motionTrack = static_cast<int>(k);
    }
    if (motionTrack < 0 || clip.frameCount < 2) return;
    const int bone = skeleton.findHash(clip.tracks[static_cast<size_t>(motionTrack)].boneHash);
    const int parent = skeleton.bones[static_cast<size_t>(bone)].parent;
    const std::vector<int> map = anim::mapTracks(clip, skeleton);
    std::vector<BoneTransform> pose;
    std::vector<Mat34> model;
    std::vector<Vec3> positions(clip.frameCount);
    std::vector<Mat34> parents(clip.frameCount);
    for (uint32_t f = 0; f < clip.frameCount; ++f) {
        anim::sampleClip(clip, map, skeleton, static_cast<float>(f) / clip.sampleRate, false, pose);
        anim::localToModel(skeleton, pose, model);
        positions[f] = model[static_cast<size_t>(bone)].translation();
        parents[f] = parent >= 0 ? model[static_cast<size_t>(parent)] : Mat34{};
    }
    const Vec3 start = positions.front(), end = positions.back();
    if (clip.duration > 0) clip.rootVelocity = Vec3{end.x - start.x, 0, end.z - start.z} * (1.0f / clip.duration);
    std::vector<Vec3>& keys = clip.tracks[static_cast<size_t>(motionTrack)].translations;
    for (uint32_t f = 0; f < clip.frameCount; ++f) {
        const Vec3 p{start.x, positions[f].y, start.z};  // stays above where it started
        keys[f] = anim::inverse(parents[f]).point(p);
    }
}

bool importSkinned(const aiScene* scene, const RootTransform& root, const ImportSettings& settings, const std::string& fileStem, ModelImport& out,
                   std::string* error) {
    out = ModelImport{};
    const Mat34 S = root.matrix(), invS = anim::inverse(S);

    // which nodes become bones: bones of meshes, animated nodes, nodes holding meshes, and every
    // ancestor of those (so the hierarchy stays whole)
    std::unordered_set<std::string> boneNames;
    std::unordered_map<std::string, aiMatrix4x4> offsets;   // bone name -> mesh space -> bone space
    std::unordered_map<std::string, unsigned> offsetMesh;   // ... of which mesh
    for (unsigned m = 0; m < scene->mNumMeshes; ++m) {
        const aiMesh* mesh = scene->mMeshes[m];
        for (unsigned b = 0; b < mesh->mNumBones; ++b) {
            const std::string name = mesh->mBones[b]->mName.C_Str();
            boneNames.insert(name);
            if (!offsets.count(name)) {
                offsets[name] = mesh->mBones[b]->mOffsetMatrix;
                offsetMesh[name] = m;
            }
        }
    }
    std::unordered_set<std::string> animated;
    for (unsigned a = 0; a < scene->mNumAnimations; ++a)
        for (unsigned c = 0; c < scene->mAnimations[a]->mNumChannels; ++c) animated.insert(scene->mAnimations[a]->mChannels[c]->mNodeName.C_Str());

    std::vector<NodeInfo> nodes;  // every node, depth first (parents before children)
    std::vector<bool> needed;
    std::unordered_map<const aiNode*, int> nodeIndex;
    auto walk = [&](auto& self, const aiNode* node, int parent) -> void {
        NodeInfo info;
        info.node = node;
        info.parent = parent;
        const Mat34 local = toMat34(node->mTransformation);
        info.global = parent >= 0 ? nodes[static_cast<size_t>(parent)].global * local : local;
        const int index = static_cast<int>(nodes.size());
        nodes.push_back(info);
        nodeIndex[node] = index;
        const std::string name = node->mName.C_Str();
        needed.push_back(boneNames.count(name) || animated.count(name) || node->mNumMeshes > 0);
        for (unsigned c = 0; c < node->mNumChildren; ++c) self(self, node->mChildren[c], index);
    };
    walk(walk, scene->mRootNode, -1);
    for (size_t i = nodes.size(); i-- > 0;)  // children come after parents: mark ancestors bottom-up
        if (needed[i] && nodes[i].parent >= 0) needed[static_cast<size_t>(nodes[i].parent)] = true;

    std::vector<int> jointOf(nodes.size(), -1);
    std::vector<size_t> nodeOfJoint;
    std::unordered_map<std::string, int> jointByName;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (!needed[i]) continue;
        if (out.skeleton.bones.size() >= 65535) {
            if (error) *error = "too many nodes for a skeleton";
            return false;
        }
        anim::Bone bone;
        bone.name = nodes[i].node->mName.C_Str();
        if (bone.name.empty()) bone.name = "node" + std::to_string(i);
        bone.nameHash = anim::nameHash(bone.name);
        bone.parent = nodes[i].parent >= 0 ? jointOf[static_cast<size_t>(nodes[i].parent)] : -1;
        Mat34 local = toMat34(nodes[i].node->mTransformation);
        if (bone.parent < 0) local = S * local;  // the import scale sits on the root
        bone.rest = anim::decompose(local);
        const auto off = offsets.find(bone.name);
        if (off != offsets.end()) {
            // the file's bind pose: mesh space -> bone space, made relative to model space
            const aiNode* meshNode = nullptr;
            for (size_t k = 0; k < nodes.size() && !meshNode; ++k)
                for (unsigned mm = 0; mm < nodes[k].node->mNumMeshes; ++mm)
                    if (nodes[k].node->mMeshes[mm] == offsetMesh[bone.name]) meshNode = nodes[k].node;
            const Mat34 meshGlobal = meshNode ? nodes[static_cast<size_t>(nodeIndex[meshNode])].global : Mat34{};
            bone.inverseBind = toMat34(off->second) * anim::inverse(meshGlobal) * invS;
        } else {
            bone.inverseBind = anim::inverse(S * nodes[i].global);
        }
        jointOf[i] = static_cast<int>(out.skeleton.bones.size());
        nodeOfJoint.push_back(i);
        jointByName.emplace(bone.name, jointOf[i]);
        out.skeleton.bones.push_back(std::move(bone));
    }

    // vertices: every mesh where its node puts it (model space), skinned to its bones, or rigidly
    // to its node
    MeshData& md = out.mesh;
    std::vector<Vec3> boundsMin(out.skeleton.bones.size(), Vec3{1e30f, 1e30f, 1e30f});
    std::vector<Vec3> boundsMax(out.skeleton.bones.size(), Vec3{-1e30f, -1e30f, -1e30f});
    for (size_t ni = 0; ni < nodes.size(); ++ni) {
        const aiNode* node = nodes[ni].node;
        for (unsigned mm = 0; mm < node->mNumMeshes; ++mm) {
            const aiMesh* mesh = scene->mMeshes[node->mMeshes[mm]];
            if (!(mesh->mPrimitiveTypes & aiPrimitiveType_TRIANGLE)) continue;
            const Mat34 X = S * nodes[ni].global;
            const Mat34 invX = anim::inverse(X);
            // influences per vertex, strongest first
            std::vector<std::vector<std::pair<float, int>>> influences(mesh->mNumVertices);
            for (unsigned b = 0; b < mesh->mNumBones; ++b) {
                const aiBone* bone = mesh->mBones[b];
                const auto j = jointByName.find(bone->mName.C_Str());
                if (j == jointByName.end()) continue;
                for (unsigned w = 0; w < bone->mNumWeights; ++w) {
                    const aiVertexWeight& vw = bone->mWeights[w];
                    if (vw.mVertexId < mesh->mNumVertices && vw.mWeight > 0.0f) influences[vw.mVertexId].push_back({vw.mWeight, j->second});
                }
            }
            const uint32_t first = static_cast<uint32_t>(md.vertices.size());
            const aiColor4D base = baseColor(scene, mesh);
            for (unsigned i = 0; i < mesh->mNumVertices; ++i) {
                const aiVector3D& p = mesh->mVertices[i];
                const Vec3 n = mesh->HasNormals() ? Vec3{mesh->mNormals[i].x, mesh->mNormals[i].y, mesh->mNormals[i].z} : Vec3{0, 1, 0};
                const Vec3 position = X.point({p.x, p.y, p.z});
                md.vertices.push_back(makeVertex(base, mesh, i, position, transformNormal(invX, n)));

                auto& inf = influences[i];
                if (inf.empty()) inf.push_back({1.0f, jointOf[ni]});  // not skinned: follows its node
                std::sort(inf.begin(), inf.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                if (inf.size() > 4) inf.resize(4);
                float total = 0;
                for (const auto& [w, j] : inf) total += w;
                SkinVertex sv{};
                uint32_t sum = 0;
                for (size_t k = 0; k < inf.size(); ++k) {
                    sv.joints[k] = static_cast<uint16_t>(inf[k].second);
                    sv.weights[k] = static_cast<uint16_t>(std::lround(inf[k].first / total * 65535.0f));
                    sum += sv.weights[k];
                }
                sv.weights[0] = static_cast<uint16_t>(static_cast<int>(sv.weights[0]) + 65535 - static_cast<int>(sum));  // exactly 1
                md.skin.push_back(sv);
                // every bone that moves the vertex gets it in its box (bone space)
                for (size_t k = 0; k < inf.size(); ++k) {
                    if (sv.weights[k] == 0) continue;
                    const size_t j = sv.joints[k];
                    const Vec3 b = out.skeleton.bones[j].inverseBind.point(position);
                    boundsMin[j] = {std::min(boundsMin[j].x, b.x), std::min(boundsMin[j].y, b.y), std::min(boundsMin[j].z, b.z)};
                    boundsMax[j] = {std::max(boundsMax[j].x, b.x), std::max(boundsMax[j].y, b.y), std::max(boundsMax[j].z, b.z)};
                }
            }
            appendFaces(mesh, first, md.indices);
        }
    }
    for (size_t j = 0; j < out.skeleton.bones.size(); ++j)
        if (boundsMin[j].x <= boundsMax[j].x) {
            out.skeleton.bones[j].boundsMin = boundsMin[j];
            out.skeleton.bones[j].boundsMax = boundsMax[j];
        }
    md.boneCount = static_cast<uint32_t>(out.skeleton.bones.size());
    if (md.indices.empty()) {  // an animation-only file: no mesh, the skeleton and clips still count
        md.vertices.clear();
        md.skin.clear();
        md.boneCount = 0;
    }
    computeBounds(md);

    // clips, resampled at a fixed rate
    for (unsigned a = 0; a < scene->mNumAnimations; ++a) {
        const aiAnimation* src = scene->mAnimations[a];
        const double tps = src->mTicksPerSecond > 0 ? src->mTicksPerSecond : 25.0;
        anim::AnimationClip clip;
        clip.name = clipName(src, a, fileStem);
        for (int n = 2; out.clips.find(clip.name); ++n) clip.name = clipName(src, a, fileStem) + " " + std::to_string(n);
        clip.nameHash = anim::nameHash(clip.name);
        clip.duration = static_cast<float>(src->mDuration / tps);
        clip.frameCount = std::max<uint32_t>(2, static_cast<uint32_t>(std::ceil(clip.duration * kClipSampleRate - 1e-3f)) + 1);
        clip.sampleRate = clip.duration > 0 ? static_cast<float>(clip.frameCount - 1) / clip.duration : kClipSampleRate;
        clip.flags = anim::kClipLoop;
        for (unsigned c = 0; c < src->mNumChannels; ++c) {
            const aiNodeAnim* ch = src->mChannels[c];
            const auto j = jointByName.find(ch->mNodeName.C_Str());
            if (j == jointByName.end()) continue;
            const anim::Bone& bone = out.skeleton.bones[static_cast<size_t>(j->second)];
            // the node's own transform (channels replace it); the root transform goes on top of root bones
            const bool isRoot = bone.parent < 0;
            const BoneTransform rest = anim::decompose(toMat34(nodes[static_cast<size_t>(nodeOfJoint[static_cast<size_t>(j->second)])].node->mTransformation));
            anim::AnimationTrack track;
            track.bone = bone.name;
            track.boneHash = bone.nameHash;
            for (uint32_t f = 0; f < clip.frameCount; ++f) {
                const double ticks = (clip.duration > 0 ? static_cast<double>(f) / clip.sampleRate : 0.0) * tps;
                BoneTransform key;
                key.translation = ch->mNumPositionKeys ? sampleVec(ch->mPositionKeys, ch->mNumPositionKeys, ticks) : rest.translation;
                key.rotation = ch->mNumRotationKeys ? sampleQuat(ch->mRotationKeys, ch->mNumRotationKeys, ticks) : rest.rotation;
                key.scale = ch->mNumScalingKeys ? sampleVec(ch->mScalingKeys, ch->mNumScalingKeys, ticks) : rest.scale;
                if (isRoot) key = root.apply(key);
                track.translations.push_back(key.translation);
                track.rotations.push_back(key.rotation);
                track.scales.push_back(key.scale);
            }
            clip.tracks.push_back(std::move(track));
        }
        if (settings.rootMotion == RootMotion::InPlace) makeInPlace(out.skeleton, clip);
        const auto sameVec = [](Vec3 a, Vec3 b) { return distanceSq(a, b) < 1e-12f; };
        for (anim::AnimationTrack& track : clip.tracks) {
            collapseIfConstant(track.translations, sameVec);
            collapseIfConstant(track.scales, sameVec);
            collapseIfConstant(track.rotations, [](const Quat& a, const Quat& b) { return std::fabs(anim::dot(a, b)) > 0.9999999f; });
        }
        out.clips.clips.push_back(std::move(clip));
    }
    if (md.indices.empty() && out.clips.clips.empty()) {
        if (error) *error = "no triangles in file";
        return false;
    }
    return true;
}

}  // namespace

ImportSettings readImportSettings(const fs::path& modelFile) {
    ImportSettings s;
    nlohmann::json j;
    if (scene::readJson(metaOf(modelFile), j)) {
        s.scale = j.value("importScale", 1.0f);
        // .meta files written before unit conversion existed keep their (hand-set) scale as it was
        s.convertUnits = j.value("convertUnits", !j.contains("importScale"));
        s.rotateY = j.value("rotateY", 0.0f);
        s.rootMotion = j.value("rootMotion", std::string("inPlace")) == "keep" ? RootMotion::Keep : RootMotion::InPlace;
    }
    if (!(s.scale > 0)) s.scale = 1.0f;
    return s;
}

void writeImportSettings(const fs::path& modelFile, const ImportSettings& settings) {
    nlohmann::json j;
    scene::readJson(metaOf(modelFile), j);  // keep the guid
    j["importScale"] = settings.scale;
    j["convertUnits"] = settings.convertUnits;
    j["rotateY"] = settings.rotateY;
    j["rootMotion"] = settings.rootMotion == RootMotion::Keep ? "keep" : "inPlace";
    scene::writeJson(metaOf(modelFile), j);
}

bool importModel(const fs::path& source, const ImportSettings& settings, ModelImport& out, std::string* error) {
    Assimp::Importer importer;
    importer.SetPropertyInteger(AI_CONFIG_PP_SBP_REMOVE, aiPrimitiveType_POINT | aiPrimitiveType_LINE);
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, false);  // no $AssimpFbx$ helper nodes in skeletons
    const unsigned flags = aiProcess_Triangulate | aiProcess_JoinIdenticalVertices | aiProcess_GenNormals | aiProcess_SortByPType |
                           aiProcess_ImproveCacheLocality | aiProcess_RemoveRedundantMaterials | aiProcess_FindInvalidData |
                           aiProcess_LimitBoneWeights | aiProcess_ValidateDataStructure;
    const std::u8string utf8 = source.u8string();
    const aiScene* scene = importer.ReadFile(reinterpret_cast<const char*>(utf8.c_str()), flags);
    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || (scene->mNumMeshes == 0 && scene->mNumAnimations == 0)) {
        if (error) *error = importer.GetErrorString()[0] ? importer.GetErrorString() : "no meshes in file";
        return false;
    }
    // the file's unit (assimp: FBX in centimeters -> 0.01), the import scale and rotation
    const float fileScale = importer.GetPropertyFloat(AI_CONFIG_APP_SCALE_KEY, 1.0f);
    RootTransform root;
    root.scale = settings.scale * (settings.convertUnits && fileScale > 0 ? fileScale : 1.0f);
    root.rotation = anim::axisAngle({0, 1, 0}, settings.rotateY * 3.14159265f / 180.0f);
    bool bones = false;
    for (unsigned m = 0; m < scene->mNumMeshes; ++m) bones = bones || scene->mMeshes[m]->HasBones();
    if (bones || scene->mNumAnimations > 0) {
        const bool ok = importSkinned(scene, root, settings, pathToUtf8(source.stem()), out, error);
        out.fileScale = fileScale;
        return ok;
    }

    scene = importer.ApplyPostProcessing(aiProcess_PreTransformVertices);  // static: bake the hierarchy
    if (!scene) {
        if (error) *error = importer.GetErrorString();
        return false;
    }
    out = ModelImport{};
    out.fileScale = fileScale;
    return importStatic(scene, root, out.mesh, error);
}

bool writeModelImport(const AssetDatabase& assets, AssetId id, const ModelImport& model, std::string* error) {
    if (!writeMesh(assets.importedPath(id, ".mesh"), model.mesh, error)) return false;
    const fs::path skel = assets.importedPath(id, ".skel"), clips = assets.importedPath(id, ".anim");
    std::error_code ec;
    if (model.skeleton.bones.empty()) {
        fs::remove(skel, ec);
        fs::remove(clips, ec);
        return true;
    }
    if (!anim::writeSkeleton(skel, model.skeleton, error)) return false;
    if (model.clips.clips.empty()) {
        fs::remove(clips, ec);
        return true;
    }
    return anim::writeClips(clips, model.clips, error);
}

std::vector<AssetId> importOutdatedModels(AssetDatabase& assets, bool force) {
    std::vector<AssetId> imported;
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::Model) continue;
        fs::path target = assets.importedPath(info->id, ".mesh");
        std::error_code ec;
        const fs::path clips = assets.importedPath(info->id, ".anim");
        bool outdated = force || !fs::exists(target, ec) || meshFileVersion(target) < kMeshFileVersion ||
                        (fs::exists(clips, ec) && anim::clipFileVersion(clips) < anim::kClipFileVersion);
        if (!outdated) {
            auto built = fs::last_write_time(target, ec);
            outdated = fs::last_write_time(info->path, ec) > built || fs::last_write_time(metaOf(info->path), ec) > built;
        }
        if (!outdated) continue;
        ModelImport model;
        std::string error;
        if (importModel(info->path, readImportSettings(info->path), model, &error) && writeModelImport(assets, info->id, model, &error)) {
            if (model.skeleton.bones.empty())
                logInfo("import: {} ({} vertices, {} triangles)", info->relative, model.mesh.vertices.size(), model.mesh.indices.size() / 3);
            else
                logInfo("import: {} ({} vertices, {} triangles, {} bones, {} clips)", info->relative, model.mesh.vertices.size(),
                        model.mesh.indices.size() / 3, model.skeleton.bones.size(), model.clips.clips.size());
            imported.push_back(info->id);
        } else {
            logError("import: {}: {}", info->relative, error);
        }
    }
    return imported;
}

}  // namespace me::editor
