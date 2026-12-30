#pragma once
// Screen-space effects (shaders/screenfx.slang): ambient occlusion (GTAO) and reflections from
// the depth + normals prepass, read by materials through the frame set (bindings 16, 17); depth
// of field and motion blur on the HDR image before post-processing. Built on PostProcess's
// descriptor layout and per-frame resources.
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/PostProcess.h"
#include "me/render/Shadows.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class ScreenEffects {
public:
    // The shader warm-up (inside rhi::AsyncPipelines, docs/design/pipeline-cache.md): the effects'
    // pipelines for these targets (MSAA resolves only with samples > 1).
    void prewarm(rhi::Format color, rhi::Format depth, uint32_t samples);
    static constexpr rhi::Format kNormalFormat = rhi::Format::RGBA16Float;

    // Placeholders (no occlusion, no reflections) are made even without post-processing.
    bool init(rhi::Device& context, PostProcess* post, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    struct Camera {
        Mat4 invViewProj, viewProj, prevViewProj, view;  // viewProj / invViewProj: jittered (what drew the depth)
        Vec3 position;
        float focalPixels = 1.0f;  // projection[1][1] x height / 2
        float nearPlane = 0.1f, farPlane = 1000.0f;
    };
    // Which effects this frame uses (the volumes, the quality level, the prepass is possible).
    bool wantsAO(const EnvironmentSettings& env, const QualityLevel& q) const;
    bool wantsSSR(const EnvironmentSettings& env, const QualityLevel& q) const;

    // After the prepass: the AO and SSR images of this target for materials (persistent: their
    // views go into the frame set). depth / normals at render resolution. temporal: TAA averages frames, so
    // the AO noise turns every frame; without it the noise is a fixed 4 x 4 tile that the blur averages out
    // (one noise across frames and the screen would show as diagonal stripes). detail, detailByDepth: how far it reaches at most
    // beside light that knows about everything larger (ExtensionTracing::detail; 0: the map's radius). normalMaps: the normals have them in
    // (a G-buffer's), so each pixel takes the mean of a few around it.
    void recordOcclusion(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam, RGTexture depth,
                         RGTexture normals, bool temporal = true, float detail = 0.0f, float detailByDepth = 0.0f, bool normalMaps = true);
    void recordReflections(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam, RGTexture depth,
                           RGTexture normals, float preExposure, const std::function<bool(RGTexture screen, RGTexture out)>& traced = {}, bool screen = true,
                           float minSmoothness = 0.0f, bool temporal = false, bool gbuffer = false, RGTexture motion = {}, bool cut = false, uint32_t quality = 3,
                           bool normalMaps = true);
    // traced: fills `out` with `screen` (this frame's SSR, may be none) and what rays found in addition
    // (RendererExtension::recordTracedReflections). screen: false: no screen-space reflections, only traced ones. minSmoothness: of the surfaces
    // that show reflections (the G-buffer's normals know it: the others get no ray). temporal: the frames are averaged later (TAA, an upscaler), so
    // the noise of the rays is another one in every frame. gbuffer: the normals have the smoothness beside them, so the rays of rough surfaces
    // are averaged here (shaders/reflections.slang), over frames too: motion (this frame's motion vectors, may be none), cut (the camera jumped).
    // normalMaps: the normals have them in, so the rays stand on the mean of a few (the prepass's are the surface's own already).
    // ---- shared screen-space resources (docs/design/ssgi.md §3), per target
    // Starts a view: forgets the graph handles of the last one (call before recording its passes).
    // quality: QualityLevel::ssrQuality.
    //
    // How smooth the surfaces are that no G-buffer holds (Clustered Forward, and what a lighting path leaves to it): their shaders write it into the
    // alpha of the color (me_core.slang: meOpaqueAlpha), recordSmoothness keeps it for the next frame, and knownNormals returns that frame's
    // normals with it, as in a G-buffer (alpha = 1 + smoothness), or none when the last frame kept nothing.
    // divisor: one normal for each texel of the reflections (of divisor x divisor pixels the one they are looked up for): that is all recordReflections
    // reads of them. 1: every pixel.
    RGTexture knownNormals(RenderGraph& g, uint32_t target, uint32_t frameIndex, const Camera& cam, RGTexture depth, RGTexture normals, RGTexture motion, bool cut,
                           uint32_t divisor = 1);
    // How many pixels wide a texel of the screen-space reflections is at a QualityLevel::ssrQuality.
    static uint32_t reflectionDivisor(uint32_t quality) { return quality >= 4 ? 1 : quality <= 1 ? 4 : 2; }
    void recordSmoothness(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture color);
    void beginView();
    // The depth pyramid (linear view depth, minimum mips) after the prepass, for SSR and SSGI.
    // invProj: the (jittered) projection the depth was drawn with. Returns the imported texture.
    RGTexture recordDepthPyramid(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& invProj);
    RGTexture depthPyramid() const { return framePyramid_; }
    // ---- the occlusion pyramid (shaders/occlusion.slang, docs/design/gpu-driven.md): the farthest raw depth per block of
    // pixels, for culling hidden instances on the GPU. Kept between frames: the next frame's first test uses it.
    struct OcclusionPyramid {
        rhi::TextureView view = {};  // every mip, SHADER_READ_ONLY outside its own pass
        Mat4 viewProj;               // what the depth was drawn with
        uint32_t width = 0, height = 0, mips = 0;  // width, height: of the depth buffer
        bool valid = false;          // an earlier frame of this size wrote it
    };
    // Makes the target's pyramid for a depth buffer of this size (before the frame's passes are recorded). False: no memory.
    bool prepareOcclusionPyramid(uint32_t target, uint32_t width, uint32_t height);
    OcclusionPyramid occlusionPyramid(uint32_t target) const;
    // The pyramid in this frame's graph (imported once per view), for the passes that test against it.
    RGTexture occlusionPyramidTexture(RenderGraph& g, uint32_t target);
    // Fills it from the depth drawn so far (multisampled too: the farthest sample).
    bool recordOcclusionPyramid(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& viewProj);
    // The same for the main light's cascades, seen from the light: one texture with a square part per cascade, as reversed
    // depth (1 at the light), at a quarter of the shadow maps' size. Like those there is one for all render targets.
    static constexpr uint32_t kShadowPyramidCascades = 4;
    struct ShadowPyramid {
        rhi::TextureView view = {};
        float size = 0.0f;                       // of a part, in pixels as the culling counts them (a texel of mip k covers 2^(k+1))
        uint32_t mips = 0;
        uint32_t place[kShadowPyramidCascades][2] = {};  // where the parts start, in those pixels
        Mat4 viewProj[kShadowPyramidCascades];   // what each was drawn with (not reversed)
        bool valid[kShadowPyramidCascades] = {};
    };
    // Before the frame's passes are recorded. origin: the render origin the cascades are in (another one: nothing is valid).
    bool prepareShadowPyramid(uint32_t resolution, uint32_t cascades, Vec3 origin);
    const ShadowPyramid& shadowPyramid() const { return shadowPyramid_; }
    RGTexture shadowPyramidTexture(RenderGraph& g);
    // Fills the parts of `layers` from the shadow maps as they are now.
    struct ShadowLayer {
        uint32_t cascade = 0;
        rhi::TextureView view = {};  // of the shadow map's layer
        Mat4 viewProj;
    };
    bool recordShadowPyramid(RenderGraph& g, uint32_t frameIndex, RGTexture cascades, std::span<const ShadowLayer> layers);
    // And for the local lights' atlas: a quarter of its size, with its layout. A tile (a power of two in size, at a multiple of
    // it) covers whole texels of its own mips and no others. Which tiles it holds from which frame is the planner's to know.
    struct AtlasPyramid {
        rhi::TextureView view = {};
        bool filled = false;  // some tile was written: the texture can be read
    };
    static uint32_t atlasTileMips(uint32_t size);
    // `lost`: what it held before cannot be used (a new texture, another render origin). False: no memory.
    bool prepareAtlasPyramid(uint32_t atlasSize, Vec3 origin, bool& lost);
    AtlasPyramid atlasPyramid() const { return {atlasPyramidImage_.view, atlasPyramidImage_.valid}; }
    RGTexture atlasPyramidTexture(RenderGraph& g);
    struct AtlasTile {
        uint32_t x = 0, y = 0, size = 0;
    };
    bool recordAtlasPyramid(RenderGraph& g, uint32_t frameIndex, RGTexture atlas, rhi::TextureView atlasView, std::span<const AtlasTile> tiles);
    // This frame's opaque scene + sky (before the air, fog, water and transparent surfaces) with the
    // linear depth in alpha and the prefiltered mips (SSGI's far samples, SSR on rough surfaces), for the next
    // frame's SSR and SSGI. Needs this frame's depth pyramid. Returns that image (invalid: not made).
    RGTexture recordColorHistory(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture color, float preExposure);
    // The camera's picture as it is now, with the linear depth in alpha and mips: what shows through glass drawn after it
    // (shaders/lib/me_surface_types.slang). One image per target: `behind` = what an earlier call of this view returned
    // is made again. Invalid: not possible.
    RGTexture recordSceneBehind(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture color, RGTexture depth, const Mat4& invProj, RGTexture behind);
    // The last frame's color history in this frame's graph (imported once per view), invalid when
    // there is none yet. Its rgb was pre-exposed with colorHistoryExposure().
    RGTexture colorHistory(RenderGraph& g, uint32_t target);
    float colorHistoryExposure(uint32_t target) const;
    bool colorHistoryHasMips(uint32_t target) const;
    // The view ray of a screen uv (me_screen.slang: meScreenViewRay) and raw depth -> view depth, from
    // the inverse of the projection the depth was drawn with.
    static void uvToView(const Mat4& invProj, float out[4]);
    static void depthToEye(const Mat4& invProj, float out[4]);

    // ---- screen passes: the effects' own descriptor layout (shaders/screen*.slang, ssgi.slang):
    // binding 0 parameters, 1-8 textures (separate, no sampler), 9 linear and 10 point samplers
    // (clamped, mipmapped), 11-14 storage images (WebGPU allows 4 per stage).
    static constexpr uint32_t kScreenTextures = 8, kScreenStorage = 4;
    struct ScreenBindings {
        rhi::Buffer uniform = {};
        uint64_t uniformOffset = 0, uniformSize = 0;
        rhi::TextureView textures[kScreenTextures] = {};  // {}: a 1x1 placeholder
        rhi::Layout layouts[kScreenTextures] = {};        // Undefined: SHADER_READ_ONLY (General: also written in the pass)
        rhi::TextureView storage[kScreenStorage] = {};      // {}: a placeholder of storageFormat
        rhi::Format storageFormat = rhi::Format::RGBA16Float;  // what the shader writes (or R32Float: the depth pyramids)
    };
    rhi::Pipeline screenPipeline(const std::string& entry);  // "screenpyramid.csDepthPyramid0"
    rhi::ResourceSet screenSet(uint32_t frameIndex, const ScreenBindings& b);  // allocated + written for this frame
    bool uploadParams(uint32_t frameIndex, const void* data, size_t bytes, rhi::Buffer& buffer, uint64_t& offset);
    void screenDispatch(rhi::CommandList& cmd, rhi::Pipeline pipeline, rhi::ResourceSet set, uint32_t gx, uint32_t gy, uint32_t gz = 1);
    rhi::ResourceSetLayout screenSetLayout() const { return screenSetLayout_; }
    rhi::ShaderModule shaderModule(const std::string& entry, uint32_t without = 0) { return post_ ? post_->module(entry, without) : rhi::ShaderModule{}; }
    PostProcess* postProcess() const { return post_; }
    // The depth pyramid's mip count of a target (0 before the first one).
    uint32_t depthPyramidMips(uint32_t target) const;
    // Frame set bindings 16 / 17 and their graph handles (reads of the passes that shade).
    rhi::TextureView occlusionView(uint32_t target) const;
    rhi::TextureView reflectionsView(uint32_t target) const;
    RGTexture occlusionTexture() const { return frameAO_; }
    RGTexture reflectionsTexture() const { return frameSSR_; }
    // Frame set binding 24: last frame's color history with its mips, read by materials to resolve the screen-space
    // reflections at their roughness (a 1x1 placeholder while SSR is not active), and its graph handle this frame.
    rhi::TextureView reflectionHistoryView(uint32_t target) const;
    RGTexture reflectionHistoryTexture() const { return frameSSR_ ? frameHistory_ : RGTexture{}; }
    uint32_t colorHistoryMips(uint32_t target) const;
    float reflectionsExposureRatio(uint32_t target) const;  // what the reflected history's color is multiplied by

    // On the HDR image (any resolution; depth at render resolution). Return the new image, or `color`.
    // The last three are for the automatic focus, which every target has of its own. cut: the picture jumped, the focus too.
    RGTexture recordDepthOfField(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                 RGTexture color, RGTexture depth, uint32_t target = 0, float deltaTime = 0.0f, bool cut = false);
    // Where the automatic focus of a target is now (m), 0 when it has none.
    float focusDistance(uint32_t target) const;
    // Motion blur (docs/design/motion-blur.md): what moves is seen all along its way while the shutter is open.
    RGTexture recordMotionBlur(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const CameraShutter& shutter,
                               const Mat4& invProj, RGTexture color, RGTexture depth, RGTexture motion);

    // ---- main light shadows (shaders/shadowfx.slang, docs/design/shadows-gi.md §3)
    // The depth range the camera sees, for cascades fitted to it: reduced on the GPU after the
    // opaque objects (depth at render resolution, any time its content is final), copied for the CPU.
    // invProj: the projection the depth was drawn with (its eye depths are worked out on the CPU).
    // nearPlane .. shadowDistance: the range of the pixel histogram (eye depth, m).
    void recordDepthRange(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& invProj, float nearPlane,
                          float shadowDistance);
    // What the frame that last used this frame slot measured (call before recording into the slot,
    // after its fence: the copy is done). Invalid when nothing was measured or after resetDepthRange.
    DepthFit depthRange(uint32_t target, uint32_t frameIndex);
    void resetDepthRange(uint32_t target);
    // Contact shadows from the prepass depth; materials read them through the frame set (binding 20).
    // towardsSun: world space, unit. temporal: TAA averages frames, so the start offsets turn every frame.
    // normals (the prepass's, optional): the ray starts off the surface and only what is above its plane blocks it.
    void recordContactShadows(RenderGraph& g, uint32_t target, uint32_t frameIndex, const ContactShadowSettings& s, uint32_t steps,
                              const Camera& cam, const Mat4& invProj, Vec3 towardsSun, RGTexture depth, RGTexture normals, bool temporal);
    rhi::TextureView contactShadowView(uint32_t target) const;  // white when off
    // The same image filled by somebody else (RendererExtension::recordTracedShadows).
    void recordTracedShadows(RenderGraph& g, uint32_t target, uint32_t width, uint32_t height, const std::function<bool(RGTexture out)>& trace);
    bool shadowsTraced() const { return frameContact_ && contactTraced_; }
    RGTexture contactShadowTexture() const { return frameContact_; }

    // ---- MSAA (shaders/msaa.slang): multisampled targets -> one sample per pixel
    bool msaaReady();
    // The prepass's depth + normals (sample 0) for GTAO / SSR.
    void recordMsaaPrepassResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture msNormals, RGTexture depth, RGTexture normals);
    // The pass Surface Lights: one sample per pixel of it, the same one as the prepass's.
    RGTexture recordMsaaLightsResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msLights);
    // `depth` = the farthest sample (the sky shows where any sample sees it); `background` cleared.
    void recordMsaaFarDepth(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture background, RGTexture depth,
                            const std::array<float, 4>& clear);
    // Tonemapped average of the samples (those that saw nothing: `background`) -> color; the nearest depth -> depth.
    void recordMsaaResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msColor, RGTexture msDepth, RGTexture background, RGTexture color,
                           RGTexture depth);

private:
    void prewarmDepthOfField(rhi::Format color);
    void prewarmMotionBlur(rhi::Format color);
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
        uint32_t width = 0, height = 0;
        rhi::Format format = rhi::Format::Undefined;
        bool valid = false;  // written by an earlier frame (SHADER_READ_ONLY)
    };
    // The depth range of one frame slot: copied for the CPU, read when the slot comes around again.
    struct RangeSlot {
        rhi::Buffer readback = {};
        const void* mapped = nullptr;
        Mat4 invProj = Mat4::identity();
        float binNear = 0.0f, binFar = 0.0f;
        bool written = false;
    };
    // The automatic focus: distances around the middle of the picture, copied for the CPU like the depth range.
    struct FocusSlot {
        rhi::Buffer readback = {};
        const void* mapped = nullptr;
        bool written = false;
    };
    struct FocusState {
        FocusSlot slots[rhi::Device::kFramesInFlight];
        float distance = 10.0f;  // m
        uint32_t settled = 0;    // measurements since the last cut
    };
    float followFocus(FocusState& f, uint32_t frameIndex, float speed, float deltaTime, bool cut);
    void recordFocus(RenderGraph& g, FocusState& f, uint32_t frameIndex, RGTexture depth, rhi::Buffer params, uint64_t offset, uint64_t size);
    // A texture with mips and a view of each (written mip by mip, read whole).
    static constexpr uint32_t kMaxMips = 8;         // unless ensure() is told otherwise
    static constexpr uint32_t kMaxMipViews = 15;    // a full chain of 16384
    struct MipImage {
        rhi::Texture image = {};
        rhi::TextureView view = {};  // every mip
        rhi::TextureView mips[kMaxMipViews] = {};
        uint32_t width = 0, height = 0, mipCount = 0;
        rhi::Format format = rhi::Format::Undefined;
        bool valid = false;  // written by an earlier frame
    };
    bool ensure(MipImage& image, const char* name, uint32_t width, uint32_t height, rhi::Format format, rhi::TextureUsage usage,
                rhi::VisualizeHint visualize = rhi::VisualizeHint::None, uint32_t maxMips = kMaxMips);
    void destroy(MipImage& image);
    RGTexture import(RenderGraph& g, const char* name, MipImage& image, bool keep);
    struct FrameSets {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
    };
    struct TargetState {
        Image ao, ssr, reflections, contact;  // reflections: ssr with traced ones
        Image resolved[2], resolvedState[2];  // reflections of known roughness: this frame's (resolvedNow) and the last one's
        Image filtered;                       // this frame's, filtered once more
        bool reflectionsFiltered = false;     // filtered is bound in place of resolved
        Image smoothness;                     // of what is on the screen, for the next frame
        bool smoothnessKept = false;          // the last frame wrote it
        uint32_t resolvedNow = 0;
        bool resolvedKept = false;            // the last frame wrote them
        float resolvedExposure = 0.0f;        // with this pre-exposure
        uint32_t resolvedFrame = 0;           // the rays of the cones: another part of them every frame
        bool reflectionsResolved = false;     // resolved is bound in place of ssr and reflections
        MipImage pyramid, history, occlusion, behind;
        Mat4 occlusionViewProj;                             // what the occlusion pyramid's depth was drawn with
        uint32_t occlusionWidth = 0, occlusionHeight = 0;   // the depth buffer it was made for
        bool historyMips = false;  // the history's mips 1+ hold this content too
        bool aoActive = false, ssrActive = false, contactActive = false;
        bool reflectionsTraced = false, reflectionHistory = false;  // reflections is bound in place of ssr; they read the color history
        float historyExposure = 0.0f;
        float ssrExposureRatio = 0.0f;  // this frame's pre-exposure over the history's that SSR reflects
        uint32_t frame = 0;
        uint32_t contactFrame = 0;  // contact shadows: the noise turns every frame (its own sequence: AO keeps its own)
        uint32_t reflectionsFrame = 0;  // SSR's
        RangeSlot range[rhi::Device::kFramesInFlight];
        FocusState focus;
    };
    // The reflections found on the screen (SSR): recordReflections' first step.
    void recordScreenReflections(RenderGraph& g, TargetState& t, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam,
                                 RGTexture depth, RGTexture normals, RGTexture motion, float preExposure, float minSmoothness, bool temporal, uint32_t quality,
                                 bool normalMaps);
    // What their rays found becomes light (shaders/reflections.slang). reflections: this frame's rays.
    void recordReflectionLight(RenderGraph& g, TargetState& t, uint32_t target, uint32_t frameIndex, const Camera& cam, RGTexture depth, RGTexture normals,
                               RGTexture reflections, RGTexture motion, float preExposure, bool cut, uint32_t quality);
    bool ensure(Image& image, const char* name, uint32_t width, uint32_t height, rhi::TextureUsage usage, rhi::Format format = rhi::Format::RGBA16Float,
                rhi::VisualizeHint visualize = rhi::VisualizeHint::None);
    void destroyTarget(TargetState& t);
    void destroy(Image& image);
    RGTexture import(RenderGraph& g, const char* name, Image& image, bool keep);
    // The parameters of shaders/occlusion.slang: parts of one size are filled by one dispatch, a layer of groups each.
    static constexpr uint32_t kPyramidParts = 64;
    struct OcclusionParams {
        float size[4] = {};
        float places[kPyramidParts][4] = {};
    };
    // A square part of a shadow map into a part of a pyramid's mips (both pyramids of shadow maps).
    struct PyramidPart {
        rhi::TextureView source = {};
        uint32_t x = 0, y = 0, size = 0;    // in the source
        uint32_t toX = 0, toY = 0;          // where mip 0 starts, in units of half its texels
        uint32_t mips = 0;
    };
    bool recordShadowParts(RenderGraph& g, uint32_t frameIndex, const char* name, RGTexture source, RGTexture pyramid, const MipImage& image,
                           std::span<const PyramidPart> parts);
    bool recordColorMips(RenderGraph& g, uint32_t frameIndex, const char* name, RGTexture color, RGTexture depth, const Mat4* invProj, const MipImage& image, RGTexture target);
    bool createPlaceholder(Image& image, const char* name, float value);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    Image white_, black_;
    std::unordered_map<uint32_t, TargetState> targets_;
    RGTexture frameAO_, frameSSR_, frameHistory_, frameSmoothness_, frameContact_, framePyramid_, frameOcclusionPyramid_, frameShadowPyramid_, frameAtlasPyramid_;
    bool contactTraced_ = false;  // frameContact_ holds the whole shadow of the main light
    MipImage shadowPyramidImage_;
    ShadowPyramid shadowPyramid_;
    Vec3 shadowPyramidOrigin_;
    uint32_t shadowPyramidResolution_ = 0;
    MipImage atlasPyramidImage_;
    Vec3 atlasPyramidOrigin_;
    // the screen pass layout
    rhi::ResourceSetLayout screenSetLayout_ = {};
    rhi::PipelineLayout screenLayout_ = {};
    rhi::Sampler linearMip_ = {}, pointMip_ = {};
    MipImage dummyStorage_[2];  // RGBA16Float, R32Float; a mip per binding (WebGPU: one format, and no image written by two bindings)
    FrameSets screenFrames_[rhi::Device::kFramesInFlight];
    std::unordered_map<std::string, rhi::Pipeline> screenPipelines_;
    bool ready_ = false;
    int msaaReady_ = -1;  // -1: not checked yet
};

}  // namespace me::render
