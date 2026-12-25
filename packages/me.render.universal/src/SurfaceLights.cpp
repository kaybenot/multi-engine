// The base light objects bring along (DrawItem::light, docs/design/base-light.md): their records in the buffer of frame set
// binding 25, the pass that puts them on the screen, and the debug view of where every surface takes its light from.
// The shaders' side: shaders/lib/me_baselight.slang, shaders/surfacelight.slang.
#include <algorithm>
#include <bit>

#include "SceneRendererInternal.h"

namespace me::render {

namespace {
constexpr uint32_t kWaitsForBake = 0x80000000u;  // ME_BASE_WAITS
constexpr uint32_t kMaxRecord = 0x7FFFFu;         // ME_BASE_RECORD: rows the pass Surface Lights can point to
constexpr uint32_t kMaxPlaces = 4;               // of a lightmap record
}  // namespace

// ================================================================================== records

// (and the layers decals ask for: what else an instance is given only for being drawn)
void SceneRenderer::collectLightRecords(size_t firstRow) {
    lightRecords_.clear();
    for (DrawItem& item : sorted_) {
        item.instance.layers = item.layers;
        item.instance.light = item.waitsForBake ? kWaitsForBake : 0u;
        if (!item.light) continue;
        auto [it, added] = lightRecords_.try_emplace(item.light, 0u);
        if (added) {
            const SurfaceLight& l = *item.light;
            const size_t record = firstRow + valueData_.size() / 4 + 1;
            if (record > kMaxRecord) continue;  // (8 MB of values and records in one view: the rest gets the light of the place)
            it->second = static_cast<uint32_t>(record);
            const bool lightmap = l.source == SurfaceLightSource::Lightmap;
            const uint32_t places = lightmap ? std::min(l.mapCount, kMaxPlaces) : 0;
            float rows[1 + 2 * kMaxPlaces][4] = {{static_cast<float>(l.source), l.complete ? 1.0f : 0.0f, l.strength, static_cast<float>(places)}};
            size_t count = 5;
            if (lightmap) {
                for (uint32_t k = 0; k < places; ++k) {
                    const LightmapPlace& m = l.maps[k];
                    const float place[4] = {m.scale[0], m.scale[1], m.offset[0], m.offset[1]};
                    const float layers[4] = {static_cast<float>(m.light), static_cast<float>(m.direction), static_cast<float>(m.mask), m.weight};
                    std::copy(place, place + 4, rows[1 + 2 * k]);
                    std::copy(layers, layers + 4, rows[2 + 2 * k]);
                }
                count = 1 + 2 * places;
            } else {
                for (int k = 0; k < 4; ++k)
                    for (int c = 0; c < 3; ++c) rows[1 + k][c] = l.harmonics[k][c];
            }
            valueData_.insert(valueData_.end(), &rows[0][0], &rows[0][0] + count * 4);
        }
        item.instance.light |= it->second;
    }
}

// ================================================================================== the pass Surface Lights

RGTexture SceneRenderer::recordSurfaceLights(RGTexture depth, uint32_t samples) {
    if (surfaceLightSpirv_.empty()) return {};
    const RGTextureDesc size = graph_.desc(depth);
    const RGTexture lights =
        graph_.createTexture(samples > 1 ? "Surface Lights (MSAA)" : "Surface Lights", {size.width, size.height, kSurfaceLightFormat, 1, 1, samples});
    graph_.addPass("Surface Lights", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.setColor(0, lights, RGLoad::Clear, {0, 0, 0, 0});
        b.setDepth(depth, RGLoad::Load, kFarDepth, false);
        return [this](RGContext& c) { drawSurfaceLights(c); };
    });
    build_.surfaceLightsDrawn = true;
    return lights;
}

void SceneRenderer::drawSurfaceLights(RGContext& c) {
    const size_t end = build_.opaqueCount;
    rhi::CommandList& cmd = c.cmd;
    if (build_.gpuCulling) {  // (after the occlusion culling the camera's view has everything visible)
        drawCulled(cmd, 0, CulledPass::SurfaceLights, 0, end, {}, c.depthFormat, c.samples, build_.frameSet, build_.frameOffset);
        return;
    }
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    BoundMaterial bound;
    BoundMesh boundMesh;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    for (size_t first = 0, last; first < end; first = last) {
        last = first + 1;
        bool lit = sorted_[first].instance.light != 0;
        if (!skinnedItem(first))
            for (; last < end && sameDraw(first, last); ++last) lit |= sorted_[last].instance.light != 0;
        if (!lit) continue;  // (the clear value says the same)
        const MaterialHandle mat = sorted_[first].material;
        const MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const auto [firstIndex, indexCount] = itemIndices(sorted_[first]);
        const rhi::Pipeline pipeline = materials_[mat].textures ? surfaceLightPipelineFor(materials_[mat].shader, c.samples, backgroundFor(mat)) : rhi::Pipeline{};
        if (!pipeline || (skipsMissing(mat) && !rhi::pipelineReady(pipeline))) continue;
        bindMaterial(cmd, pipeline, mat, build_.frameSet, build_.frameOffset, bound);
        const int32_t firstVertex = bindMesh(cmd, first, mesh, mat, boundMesh);
        cmd.drawIndexed(indexCount, static_cast<uint32_t>(last - first), mesh.firstIndex + firstIndex, firstVertex, static_cast<uint32_t>(first));
    }
}

rhi::TextureView SceneRenderer::noSurfaceLights(uint32_t samples) {
    Image& image = noSurfaceLights_[std::min(std::countr_zero(std::max(samples, 1u)), 3)];
    if (image.view) return image.view;
    rhi::TextureDesc td;
    td.name = "Surface Lights: none";
    td.format = kSurfaceLightFormat;
    td.width = td.height = 1;
    td.mips = td.layers = 1;
    td.samples = samples;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst | rhi::texture_usage::ColorAttachment;
    if (!(image.image = ctx_->createTexture(td)) || !(image.view = ctx_->createView(image.image, rhi::ViewDesc{}))) return {};
    const rhi::Texture handle = image.image;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, handle, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::Clear,
                          rhi::access::TransferWrite);
        const float zero[4] = {0, 0, 0, 0};
        cmd.clearColor(handle, rhi::Layout::TransferDst, zero, 0, 1, 0, 1);
        rhi::imageBarrier(cmd, handle, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear,
                          rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::ShaderSampledRead);
    });
    return image.view;
}

// ================================================================================== the Light Sources view

void SceneRenderer::recordLightSourcesView(uint32_t frameIndex, RGTexture lights) {
    if (!effects_ || !effects_->screenSetLayout()) return;
    if (!lightSourcesPipeline_ && !lightSourcesLayout_) {
        const rhi::ResourceSetLayout sets[2] = {frameSetLayout_, effects_->screenSetLayout()};
        lightSourcesLayout_ = ctx_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
        if (const rhi::ShaderModule m = effects_->shaderModule("surfacelight.csLightSources"); m && lightSourcesLayout_)
            lightSourcesPipeline_ = ctx_->createComputePipeline(rhi::ComputePipelineDesc{m, "csLightSources", lightSourcesLayout_});
    }
    if (!lightSourcesPipeline_) return;
    ScreenEffects::ScreenBindings params;
    const float unused[4] = {};
    if (!effects_->uploadParams(frameIndex, unused, sizeof(unused), params.uniform, params.uniformOffset)) return;
    params.uniformSize = sizeof(unused);
    const RGTexture color = build_.color, depth = build_.depth;
    const rhi::TextureView none = noSurfaceLights(1);
    const uint32_t width = graph_.desc(color).width, height = graph_.desc(color).height;
    const RGTexture out = graph_.createTexture("Light Sources", {width, height, rhi::Format::RGBA16Float, 1, 1, 1, rhi::VisualizeHint::HdrColor});
    graph_.addPass("Light Sources", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(depth);
        if (lights) b.read(lights);
        b.write(out, RGUsage::StorageWrite);
        return [this, params, color, depth, lights, none, out, frameIndex, width, height](RGContext& c) {
            ScreenEffects::ScreenBindings sb = params;
            sb.textures[0] = c.view(color);
            sb.textures[1] = c.view(depth);
            sb.textures[2] = lights ? c.view(lights) : none;
            sb.storage[0] = c.view(out);
            const rhi::ResourceSet set = effects_->screenSet(frameIndex, sb);
            if (!set || !build_.frameSet) return;
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), 0};
            const rhi::ResourceSet sets[2] = {build_.frameSet, set};
            c.cmd.bindPipeline(rhi::BindPoint::Compute, lightSourcesPipeline_);
            c.cmd.bindSets(rhi::BindPoint::Compute, lightSourcesLayout_, 0, std::span<const rhi::ResourceSet>(sets, 2),
                           std::span<const uint32_t>(dynamicOffsets, 2));
            c.cmd.dispatch((width + 7) / 8, (height + 7) / 8, 1);
        };
    });
    // what is drawn after this goes on with it
    build_.color = out;
    graph_.setTexture("CameraColor", out);
}

void SceneRenderer::destroySurfaceLights() {
    for (Image& image : noSurfaceLights_) {
        if (image.view) ctx_->destroyView(image.view);
        if (image.image) ctx_->destroyTexture(image.image);
        image = {};
    }
    if (lightSourcesPipeline_) ctx_->destroyPipeline(lightSourcesPipeline_);
    if (lightSourcesLayout_) ctx_->destroyPipelineLayout(lightSourcesLayout_);
    lightSourcesPipeline_ = {};
    lightSourcesLayout_ = {};
}

}  // namespace me::render
