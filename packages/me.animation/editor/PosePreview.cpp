#include "PosePreview.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/render/AppWindow.h"
#include "me/render/WorldView.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/RenderComponents.h"

namespace me::editor {
using namespace me::anim;

std::string PreviewMotion::label() const {
    const AssetDatabase* db = activeAssets();
    std::string file = db ? db->displayName(asset) : AssetDatabase::idToString(asset);
    return clip.empty() ? file : clip + "  (" + file + ")";
}

// ============================================================================ sampling without a world

void MotionSampler::bind(const PreviewMotion& motion, std::shared_ptr<const Skeleton> skeleton) {
    AnimationAssets& assets = AnimationAssets::instance();
    motion_ = motion;
    skeleton_ = std::move(skeleton);
    generation_ = assets.generation();
    clip_ = nullptr;
    set_.reset();
    tree_.reset();
    parts_.clear();
    partSets_.clear();
    partMaps_.clear();
    if (!motion.valid()) return;
    auto clipOf = [&](uint64_t asset, const std::string& name, std::shared_ptr<const AnimationClipSet>& set) -> const AnimationClip* {
        set = assets.clips(asset, ClipLoad::All);
        if (!set || set->clips.empty()) return nullptr;
        return name.empty() ? &set->clips.front() : set->find(name);
    };
    if ((tree_ = assets.blendTree(motion.asset))) {
        for (const BlendMotion& m : tree_->motions) {
            partSets_.emplace_back();
            parts_.push_back(clipOf(m.model, m.clip, partSets_.back()));
            partMaps_.push_back(parts_.back() && skeleton_ ? mapTracks(*parts_.back(), *skeleton_) : std::vector<int>{});
        }
        return;
    }
    clip_ = clipOf(motion.asset, motion.clip, set_);
    if (clip_ && skeleton_) map_ = mapTracks(*clip_, *skeleton_);
}

float MotionSampler::length() const {
    if (clip_) return clip_->duration;
    if (!tree_) return 0.0f;
    std::vector<float> w;
    blendWeights(*tree_, motion_.x, motion_.y, w);
    float cycle = 0.0f, used = 0.0f;
    for (size_t i = 0; i < parts_.size() && i < w.size(); ++i) {
        if (!parts_[i] || w[i] <= 0.0f) continue;
        cycle += w[i] * parts_[i]->duration / std::max(std::fabs(tree_->motions[i].speed), 0.01f);
        used += w[i];
    }
    return used > 0.0f ? cycle / used : 0.0f;
}

void MotionSampler::sample(float time, std::vector<BoneTransform>& pose) {
    if (AnimationAssets::instance().generation() != generation_) bind(motion_, skeleton_);  // a file changed (a saved .clip)
    if (!skeleton_) return;
    if (clip_) {
        sampleClip(*clip_, map_, *skeleton_, time, true, pose);
        return;
    }
    pose.resize(skeleton_->bones.size());
    for (size_t b = 0; b < pose.size(); ++b) pose[b] = skeleton_->bones[b].rest;
    if (!tree_) return;
    blendWeights(*tree_, motion_.x, motion_.y, weights_);
    const float cycle = length();
    const float phase = cycle > 0.0f ? time / cycle - std::floor(time / cycle) : 0.0f;
    float accumulated = 0.0f;
    for (size_t i = 0; i < parts_.size() && i < weights_.size(); ++i) {
        const float w = weights_[i];
        if (!parts_[i] || w <= 1e-4f) continue;
        const float p = tree_->motions[i].speed < 0.0f ? 1.0f - phase : phase;
        sampleClip(*parts_[i], partMaps_[i], *skeleton_, p * parts_[i]->duration, true, accumulated > 0.0f ? scratch_ : pose);
        if (accumulated > 0.0f) {
            const float t = w / (accumulated + w);
            for (size_t b = 0; b < pose.size(); ++b) pose[b] = blend(pose[b], scratch_[b], t);
        }
        accumulated += w;
    }
}

void clipShapes(const AnimationClip& clip, float time, bool loop, PreviewShapes& out) {
    out.clear();
    const ClipFrame frame = clipFrame(clip, time, loop);
    for (const PropertyTrack& t : clip.properties) {
        if (t.target != 0 || t.type != PropertyType::Float || t.component != kBlendShapesName) continue;
        float v[4] = {};
        sampleProperty(t, frame, v);
        out.emplace_back(blendShapeHash(t.field), v[0]);
    }
}

void MotionSampler::sampleShapes(float time, PreviewShapes& out) const {
    out.clear();
    if (clip_) {
        clipShapes(*clip_, time, true, out);
        return;
    }
    if (!tree_) return;
    const float cycle = length();
    const float phase = cycle > 0.0f ? time / cycle - std::floor(time / cycle) : 0.0f;
    std::vector<float> weights;
    blendWeights(*tree_, motion_.x, motion_.y, weights);
    std::vector<std::pair<uint32_t, float>> shares;  // how much of each comes from the motions that move it
    PreviewShapes part;
    for (size_t i = 0; i < parts_.size() && i < weights.size(); ++i) {
        if (!parts_[i] || weights[i] <= 1e-4f) continue;
        const float p = tree_->motions[i].speed < 0.0f ? 1.0f - phase : phase;
        clipShapes(*parts_[i], p * parts_[i]->duration, true, part);
        for (const auto& [shape, weight] : part) {
            size_t at = 0;
            while (at < out.size() && out[at].first != shape) ++at;
            if (at == out.size()) out.emplace_back(shape, 0.0f), shares.emplace_back(shape, 0.0f);
            out[at].second += weight * weights[i];
            shares[at].second += weights[i];
        }
    }
    for (size_t i = 0; i < out.size(); ++i) out[i].second /= shares[i].second;
}

// ============================================================================ the renderer

PosePreview::~PosePreview() { shutdown(); }

bool PosePreview::init(rhi::Device& device, render::AssetLoader loader, const char* label) {
    shutdown();
    device_ = &device;
    renderer_ = std::make_unique<render::SceneRenderer>();
#ifdef ME_SHADER_DIR
    std::string shaderDir = ME_SHADER_DIR;
#else
    std::string shaderDir = "shaders";
#endif
    if (const auto installed = installedEngineDir(); !installed.empty()) shaderDir = pathToUtf8(installed / "bin" / "shaders");
    std::string error;
    if (!renderer_->init(device, shaderDir, &error, 256)) {
        logError("animation preview: {}", error);
        renderer_.reset();
        return false;
    }
    renderer_->setLabel(label);
    renderer_->setAssetLoader(std::move(loader));
    plane_ = renderer_->addMesh(makePlaneMesh(40.0f));
    return true;
}

void PosePreview::shutdown() {
    if (!renderer_) return;
    if (texture_) {
        const uint64_t old = texture_;
        me::render::uiRemoveTexture(old);
        texture_ = 0;
    }
    renderer_->shutdown();
    renderer_.reset();
    width_ = height_ = 0;
}

void PosePreview::invalidateAsset(uint64_t asset) {
    if (renderer_) renderer_->invalidateAsset(asset);
}

void PosePreview::frame(Vec3 center, float radius) {
    target_ = center;
    distance_ = std::clamp(radius * 2.6f, 0.1f, 200.0f);
}

bool PosePreview::modelBounds(uint64_t model, Vec3& min, Vec3& max) {
    if (!renderer_ || !model) return false;
    const render::MeshHandle mesh = renderer_->meshFor(model);
    if (renderer_->isErrorMesh(mesh)) return false;
    renderer_->meshBounds(mesh, min, max);
    const Vec3 size = max - min;
    return size.x * size.x + size.y * size.y + size.z * size.z > 1e-10f;
}

render::SceneView PosePreview::makeView() const {
    render::SceneView view;
    const Vec3 eye = target_ + Vec3{std::sin(yaw_) * std::cos(pitch_) * distance_, -std::sin(pitch_) * distance_, std::cos(yaw_) * std::cos(pitch_) * distance_};
    view.view = lookAt(eye, target_, {0, 1, 0});
    view.fovY = 0.8f;
    view.nearPlane = 0.03f;
    view.farPlane = 400.0f;
    view.projection = perspective(view.fovY, static_cast<float>(std::max(width_, 1u)) / static_cast<float>(std::max(height_, 1u)), view.nearPlane, view.farPlane);
    view.cameraPosition = eye;
    view.drawGrid = grid;
    view.clearColor[0] = view.clearColor[1] = view.clearColor[2] = 0.17f;
    return view;
}

void PosePreview::draw(ImVec2 size) {
    if (!renderer_) {
        ImGui::Dummy(size);
        return;
    }
    const uint32_t w = static_cast<uint32_t>(std::max(16.0f, size.x)), h = static_cast<uint32_t>(std::max(16.0f, size.y));
    if (renderer_->ensureTarget(w, h) || !texture_) {
        if (texture_) {
            const uint64_t old = texture_;
            me::render::uiRemoveTexture(old);
        }
        texture_ = me::render::uiAddTexture(renderer_->colorView());
    }
    width_ = w;
    height_ = h;
    imageMin_ = ImGui::GetCursorScreenPos();
    imageSize_ = ImVec2(static_cast<float>(w), static_cast<float>(h));
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(texture_)), imageSize_);
    // a button over the picture takes the left mouse button: a drag in it would move a floating window along
    ImGui::SetCursorScreenPos(imageMin_);
    ImGui::PushID(this);
    ImGui::InvisibleButton("##preview", imageSize_);
    ImGui::PopID();
    hovered_ = ImGui::IsItemHovered();
    if (hovered_) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.MouseWheel != 0) distance_ = std::clamp(distance_ * (io.MouseWheel > 0 ? 0.9f : 1.0f / 0.9f), 0.3f, 300.0f);
        const bool leftOrbits = leftDragOrbits || io.KeyAlt;
        if ((leftOrbits && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0)) || ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0)) {
            yaw_ -= io.MouseDelta.x * 0.01f;
            pitch_ = std::clamp(pitch_ - io.MouseDelta.y * 0.01f, -1.5f, 1.5f);
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) target_.y += io.MouseDelta.y * 0.002f * distance_;
        if (leftDragOrbits) ImGui::SetItemTooltip("%s", tr("Drag: rotate   Wheel: zoom   Middle drag: up / down"));
    }
    wanted_ = true;
}

Vec3 PosePreview::cameraPosition() const { return makeView().cameraPosition; }

bool PosePreview::ray(ImVec2 screen, Vec3& origin, Vec3& direction) const {
    if (imageSize_.x <= 0 || imageSize_.y <= 0) return false;
    const float sx = (screen.x - imageMin_.x) / imageSize_.x, sy = (screen.y - imageMin_.y) / imageSize_.y;
    if (sx < 0 || sx > 1 || sy < 0 || sy > 1) return false;
    const render::SceneView view = makeView();
    const Mat4 inv = inverse(view.viewProj());
    // a point far along the ray, in clip space (the inverse of projectToScreen: x, y in -1..1, depth 0..1)
    const float x = sx * 2.0f - 1.0f, y = sy * 2.0f - 1.0f, z = 1.0f;
    const float wx = inv.m[0][0] * x + inv.m[1][0] * y + inv.m[2][0] * z + inv.m[3][0];
    const float wy = inv.m[0][1] * x + inv.m[1][1] * y + inv.m[2][1] * z + inv.m[3][1];
    const float wz = inv.m[0][2] * x + inv.m[1][2] * y + inv.m[2][2] * z + inv.m[3][2];
    const float ww = inv.m[0][3] * x + inv.m[1][3] * y + inv.m[2][3] * z + inv.m[3][3];
    if (std::fabs(ww) < 1e-12f) return false;
    origin = view.cameraPosition;
    const Vec3 far{wx / ww, wy / ww, wz / ww};
    const Vec3 d = far - origin;
    const float l = std::sqrt(lengthSq(d));
    if (l < 1e-9f) return false;
    direction = d * (1.0f / l);
    return true;
}

bool PosePreview::project(Vec3 p, ImVec2& out) const {
    float sx, sy, depth;
    if (!projectToScreen(makeView().viewProj(), p, sx, sy, depth)) return false;
    out = ImVec2(imageMin_.x + sx * imageSize_.x, imageMin_.y + sy * imageSize_.y);
    return true;
}

void PosePreview::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) {
    if (!renderer_ || !wanted_) return;  // not drawn this frame (hidden): nothing rendered
    wanted_ = false;
    const auto start = std::chrono::steady_clock::now();
    const render::SceneView view = makeView();
    std::vector<render::DrawItem> items;
    if (ground) {
        render::DrawItem item;
        item.mesh = plane_;
        item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 1.0f;
        item.instance.tint = render::packTint(0.5f, 0.5f, 0.5f);
        items.push_back(item);
    }
    palettes_.resize(figures.size());
    for (size_t i = 0; i < figures.size(); ++i) {
        const Figure& f = figures[i];
        if (!f.model) continue;
        render::DrawItem item;
        item.entity = static_cast<uint32_t>(i + 1);  // its own skinning and motion vectors
        item.mesh = renderer_->meshFor(f.model);
        if (renderer_->isErrorMesh(item.mesh)) continue;  // an animation-only file (BVH): its bones are drawn on top instead
        item.instance.position[0] = f.offset.x;
        item.instance.position[1] = f.offset.y;
        item.instance.position[2] = f.offset.z;
        item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 1.0f;
        if (f.tinted) {
            item.instance.tint = render::packTint(0.55f, 0.8f, 1.0f);
            item.instance.highlight = 0.6f;
        }
        if (f.skeleton && f.pose.size() == f.skeleton->bones.size()) {
            std::vector<Mat34> model;
            localToModel(*f.skeleton, f.pose, model);
            std::vector<float>& palette = palettes_[i];
            palette.resize(model.size() * 12);
            for (size_t b = 0; b < model.size(); ++b) {
                const Mat34 skin = model[b] * f.skeleton->bones[b].inverseBind;
                std::memcpy(&palette[b * 12], skin.m, sizeof(skin.m));
            }
            Vec3 mn, mx;
            if (posedBounds(*f.skeleton, model, mn, mx)) {
                item.bones = palette.data();
                item.boneCount = static_cast<uint32_t>(model.size());
                item.boundsMin = mn;
                item.boundsMax = mx;
            }
        }
        if (const auto* shapes = renderer_->meshShapes(item.mesh)) {
            std::vector<float> weights = shapes->set->defaults;
            for (const auto& [shape, weight] : f.shapes)
                if (const int s = shapes->set->find(shape); s >= 0) weights[static_cast<size_t>(s)] = weight;
            std::vector<ActiveBlendShape> active;
            for (size_t s = 0; s < weights.size(); ++s)
                if (std::fabs(weights[s]) > 1e-4f) active.push_back({static_cast<uint32_t>(s), weights[s]});
            renderer_->setBlendShapes(item, active);
        }
        if (f.ghost > 0.0f) {
            item.instance.tint = render::packTint(f.ghostColor.x, f.ghostColor.y, f.ghostColor.z, f.ghost);
            item.instance.highlight = 0.0f;
            item.castShadows = false;
            if (const render::MaterialHandle ghost = renderer_->ghostMaterial()) {
                item.material = ghost;
                const std::vector<SubMesh>& parts = renderer_->submeshes(item.mesh);
                if (parts.empty()) items.push_back(item);
                for (const SubMesh& part : parts) {
                    render::DrawItem p = item;
                    p.firstIndex = part.firstIndex;
                    p.indexCount = part.indexCount;
                    items.push_back(p);
                }
                continue;
            }
        }
        Model m;
        m.mesh = f.model;
        m.material = static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        item.material = renderer_->materialFor(m.material);
        render::appendModelItems(*renderer_, item, &m, items);
    }
    for (size_t i = 0; i < props.size(); ++i) {
        const Prop& p = props[i];
        if (!p.model) continue;
        render::DrawItem item;
        item.entity = static_cast<uint32_t>(figures.size() + i + 1);
        item.mesh = renderer_->meshFor(p.model);
        if (renderer_->isErrorMesh(item.mesh)) continue;
        // position, scale (the columns' lengths) and rotation (the rest) of its transform
        float r[3][3];
        for (int col = 0; col < 3; ++col) {
            const float len = std::sqrt(p.transform.m[0][col] * p.transform.m[0][col] + p.transform.m[1][col] * p.transform.m[1][col] +
                                        p.transform.m[2][col] * p.transform.m[2][col]);
            item.instance.scale[col] = len;
            for (int row = 0; row < 3; ++row) r[row][col] = len > 1e-8f ? p.transform.m[row][col] / len : (row == col ? 1.0f : 0.0f);
        }
        toYawPitchRoll(quatFromMatrix(r), item.instance.yaw, item.instance.pitch, item.instance.roll);
        item.instance.position[0] = p.transform.m[0][3];
        item.instance.position[1] = p.transform.m[1][3];
        item.instance.position[2] = p.transform.m[2][3];
        Model m;
        m.mesh = p.model;
        m.material = p.material ? p.material : static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        item.material = renderer_->materialFor(m.material);
        render::appendModelItems(*renderer_, item, &m, items);
    }
    renderer_->render(cmd, frameIndex, view, items);
    renderMs_ = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++renders_;
}

bool PosePreview::readPixels(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height, bool transparent) {
    if (!renderer_ || !device_ || renders_ == 0) return false;
    width = renderer_->width();
    height = renderer_->height();
    const rhi::Texture image = renderer_->colorImage();
    if (!image || width == 0 || height == 0) return false;
    // the depth tells where something was drawn (1: the cleared background)
    const render::SceneRenderer::DepthImage depth = renderer_->depthImage();
    const bool withDepth = transparent && depth.image && depth.width > 0 && depth.height > 0 && depth.state.layout != rhi::Layout::Undefined;
    if (transparent && !withDepth) logWarn("animation preview: no depth to make the picture transparent; it is saved opaque");
    // GPU -> CPU copy (the color image is SHADER_READ_ONLY after render(), the depth where the last pass left it)
    const uint64_t bytes = uint64_t{width} * height * 4;
    const uint64_t depthBytes = withDepth ? uint64_t{depth.width} * depth.height * 4 : 0;  // D32Float
    const rhi::Buffer buffer = device_->createBuffer({bytes + depthBytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Animation preview readback"});
    if (!buffer) return false;
    device_->immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, rhi::stage::AllCommands,
                          rhi::access::ColorAttachmentWrite | rhi::access::ShaderWrite, rhi::stage::Copy, rhi::access::TransferRead);
        rhi::BufferTextureCopy copy{};
        copy.texture.aspect = rhi::aspect::Color;
        copy.texture.mip = 0;
        copy.texture.baseLayer = 0;
        copy.texture.layerCount = 1;
        copy.texture.width = width;
        copy.texture.height = height;
        copy.texture.depth = 1;
        cmd.copyTextureToBuffer(image, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::TransferSrc, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, 0,
                          rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
        if (!withDepth) return;
        rhi::imageBarrier(cmd, depth.image, rhi::aspect::Depth, depth.state.layout, rhi::Layout::TransferSrc, rhi::stage::AllCommands,
                          rhi::access::DepthStencilAttachmentWrite, rhi::stage::Copy, rhi::access::TransferRead);
        rhi::BufferTextureCopy depthCopy = copy;
        depthCopy.bufferOffset = bytes;
        depthCopy.texture.aspect = rhi::aspect::Depth;
        depthCopy.texture.width = depth.width;
        depthCopy.texture.height = depth.height;
        cmd.copyTextureToBuffer(depth.image, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&depthCopy, 1));
        rhi::imageBarrier(cmd, depth.image, rhi::aspect::Depth, rhi::Layout::TransferSrc, depth.state.layout, rhi::stage::Copy, 0,
                          depth.state.stages, depth.state.access);
    });
    device_->invalidate(buffer, 0, bytes + depthBytes);
    const auto* mapped = static_cast<const uint8_t*>(device_->mapped(buffer));
    if (!mapped) {
        device_->destroyBuffer(buffer);
        return false;
    }
    rgba.assign(mapped, mapped + bytes);
    if (withDepth) {
        // a pixel is opaque where something is nearer than the far plane (the depth may be at a lower render
        // resolution: the nearest depth texel)
        const auto* z = reinterpret_cast<const float*>(mapped + bytes);
        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t dy = std::min(depth.height - 1, static_cast<uint32_t>(uint64_t{y} * depth.height / height));
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t dx = std::min(depth.width - 1, static_cast<uint32_t>(uint64_t{x} * depth.width / width));
                rgba[(size_t{y} * width + x) * 4 + 3] = z[size_t{dy} * depth.width + dx] < 1.0f ? 255 : 0;
            }
        }
    } else {
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;  // an opaque picture
    }
    device_->destroyBuffer(buffer);
    return true;
}

}  // namespace me::editor
