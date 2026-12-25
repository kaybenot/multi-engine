// The Frame Debugger window (FrameDebuggerView.h). Tree of the captured frame (graph -> pass ->
// labels -> render passes -> events), texture previews with snapshots before / after every step,
// the GPU state of an event, buffers and the graph's resources.
#include "FrameDebuggerView.h"

#include <nlohmann/json.hpp>

#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/render/ExternalCapture.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/render/AppWindow.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

using render::CaptureEvent;
using render::CaptureEventKind;
using render::CaptureGraph;
using render::CapturePass;
using render::CaptureResource;
using render::CaptureSnapshot;
using render::FrameCapture;

namespace {


const char* passTypeName(render::RGPassType t) {
    static const char* names[] = {"Raster", "Compute", "Transfer", "Custom"};
    return names[static_cast<int>(t)];
}

const char* usageName(render::RGUsage u) {
    static const char* names[] = {"Sampled", "StorageRead", "StorageWrite", "StorageReadWrite", "ColorAttachment", "DepthAttachment", "DepthRead",
                                  "TransferSrc", "TransferDst", "Uniform", "Vertex", "Index", "Indirect"};
    return names[static_cast<int>(u)];
}

const char* opName(rhi::cmd::Op op) {
    using rhi::cmd::Op;
    switch (op) {
        case Op::BindPipeline: return "BindPipeline";
        case Op::BindSets: return "BindSets";
        case Op::PushConstants: return "PushConstants";
        case Op::BindVertexBuffers: return "BindVertexBuffers";
        case Op::BindIndexBuffer: return "BindIndexBuffer";
        case Op::Draw: return "Draw";
        case Op::DrawIndexed: return "DrawIndexed";
        case Op::DrawIndirect: return "DrawIndirect";
        case Op::DrawIndexedIndirect: return "DrawIndexedIndirect";
        case Op::DrawIndexedIndirectCount: return "DrawIndexedIndirectCount";
        case Op::Dispatch: return "Dispatch";
        case Op::DispatchIndirect: return "DispatchIndirect";
        case Op::SetViewport: return "SetViewport";
        case Op::SetScissor: return "SetScissor";
        case Op::BeginRendering: return "BeginRendering";
        case Op::EndRendering: return "EndRendering";
        case Op::Barrier: return "Barrier";
        case Op::CopyBuffer: return "CopyBuffer";
        case Op::CopyBufferToTexture: return "CopyBufferToTexture";
        case Op::CopyTextureToBuffer: return "CopyTextureToBuffer";
        case Op::CopyTexture: return "CopyTexture";
        case Op::FillBuffer: return "FillBuffer";
        case Op::UpdateBuffer: return "UpdateBuffer";
        case Op::ClearColor: return "ClearColor";
        case Op::ClearDepth: return "ClearDepth";
        case Op::ClearAttachments: return "ClearAttachments";
        case Op::ResetQueries: return "ResetQueries";
        case Op::WriteTimestamp: return "WriteTimestamp";
        case Op::Native: return "Native";
        case Op::BeginLabel: return "BeginLabel";
        case Op::EndLabel: return "EndLabel";
        case Op::Marker: return "Marker";
        case Op::BuildBottomLevel: return "BuildBottomLevel";
        case Op::BuildTopLevel: return "BuildTopLevel";
        case Op::ObjectTag: return "ObjectTag";
    }
    return "?";
}

bool containsNoCase(std::string_view text, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(text.begin(), text.end(), needle.begin(), needle.end(),
                          [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != text.end();
}

ImVec4 passColor(render::RGPassType t) {
    switch (t) {
        case render::RGPassType::Raster: return ui::hueColorVec(ui::Hue::Blue);
        case render::RGPassType::Compute: return ui::hueColorVec(ui::Hue::Green);
        case render::RGPassType::Transfer: return ui::hueColorVec(ui::Hue::Orange);
        case render::RGPassType::Custom: return ui::hueColorVec(ui::Hue::Violet);
    }
    return ui::colorVec(ui::Role::Text);
}

std::string bytesText(uint64_t b) {
    if (b >= (1ull << 20)) return std::format("{:.1f} MB", static_cast<double>(b) / (1024.0 * 1024.0));
    if (b >= 1024) return std::format("{:.1f} KB", static_cast<double>(b) / 1024.0);
    return std::format("{} B", b);
}

}  // namespace

// The name of a format (resources, pipeline state, render targets).
const char* captureFormatName(rhi::Format f) {
    using F = rhi::Format;
    switch (f) {
        case F::Undefined: return "Undefined";
        case F::R8Unorm: return "R8Unorm";
        case F::R8Uint: return "R8Uint";
        case F::RG8Unorm: return "RG8Unorm";
        case F::RGBA8Unorm: return "RGBA8Unorm";
        case F::RGBA8Srgb: return "RGBA8Srgb";
        case F::BGRA8Unorm: return "BGRA8Unorm";
        case F::BGRA8Srgb: return "BGRA8Srgb";
        case F::RGB10A2Unorm: return "RGB10A2Unorm";
        case F::R16Float: return "R16Float";
        case F::RG16Float: return "RG16Float";
        case F::RGBA16Uint: return "RGBA16Uint";
        case F::RGBA16Float: return "RGBA16Float";
        case F::R32Uint: return "R32Uint";
        case F::R32Float: return "R32Float";
        case F::RG32Float: return "RG32Float";
        case F::RGB32Float: return "RGB32Float";
        case F::RGBA32Float: return "RGBA32Float";
        case F::RG11B10Float: return "RG11B10Float";
        case F::RGB9E5Float: return "RGB9E5Float";
        case F::BC1Unorm: return "BC1Unorm";
        case F::BC1Srgb: return "BC1Srgb";
        case F::BC5Unorm: return "BC5Unorm";
        case F::BC6HUfloat: return "BC6HUfloat";
        case F::BC7Unorm: return "BC7Unorm";
        case F::BC7Srgb: return "BC7Srgb";
        case F::D16Unorm: return "D16Unorm";
        case F::X8D24Unorm: return "X8D24Unorm";
        case F::D32Float: return "D32Float";
        case F::D16UnormS8Uint: return "D16UnormS8Uint";
        case F::D24UnormS8Uint: return "D24UnormS8Uint";
        case F::D32FloatS8Uint: return "D32FloatS8Uint";
    }
    return "?";
}

// ============================================================================== lifetime

FrameDebuggerView::FrameDebuggerView(EditorContext& context) : context_(context) {
#ifdef ME_SHADER_DIR
    shaderDir_ = ME_SHADER_DIR;
#else
    shaderDir_ = "shaders";
#endif
    if (const auto installed = installedEngineDir(); !installed.empty()) shaderDir_ = pathToUtf8(installed / "bin" / "shaders");
    const auto& s = context.packageSettings("me.profiler");
    if (s.is_object()) {
        memoryLimitMb_ = s.value("captureMemoryMb", uint64_t{1536});
        replayOn_ = s.value("frameDebuggerReplay", true);
        // how the window was left: the moment, the comparison, the target, the filters, the tree's width
        if (const auto v = s.find("frameDebugger"); v != s.end() && v->is_object()) {
            moment_ = static_cast<Moment>(std::clamp(v->value("moment", 0), 0, 3));
            compare_ = static_cast<Compare>(std::clamp(v->value("compare", 0), 0, 3));
            target_ = std::clamp(v->value("target", 0), 0, 2);
            showState_ = v->value("showState", false);
            treeOptions_.showCulled = v->value("showCulled", false);
            selectObjects_ = v->value("selectObjects", true);
            viewOptionsOpen_ = v->value("viewOptions", true);
            treeWidth_ = v->value("treeWidth", 0.0f);
        }
    }
    // the previous session lost the GPU while this window had work on it: say so once
    const std::filesystem::path noteFile = context.project().root / "Library" / "FrameDebugger" / "device-lost.txt";
    deviceLostFile_ = pathToUtf8(noteFile);
    {
        std::ifstream in(noteFile);
        if (in) deviceLostNote_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    // when the GPU is lost while a replay or a pixel history runs: a note for the next start
    rhi::diagnostics::setDeviceLostHandler([file = noteFile](const std::string& action, const std::string& details) {
        if (action.rfind("Frame Debugger", 0) != 0) return;  // not this window's work
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::ofstream out(file, std::ios::trunc);
        out << action << "\n" << details << "\n";
    });
}

FrameDebuggerView::~FrameDebuggerView() {
    rhi::diagnostics::setDeviceLostHandler(nullptr);
    close();
}

void FrameDebuggerView::installCapture(std::shared_ptr<FrameCapture> capture) {
    // the old capture's textures go: the previews forget their views first
    for (Preview* p : {&main_, &other_}) {
        p->preview.forgetAll();
        p->snapshot = UINT32_MAX;
        p->rangeDone = false;
    }
    hoverPreview_.forgetAll();
    hoverWanted_ = hoverRecorded_ = UINT32_MAX;
    historyJob_.reset();
    capture_ = std::move(capture);
    if (capture_)  // replay copies are released while the window may still show them
        capture_->onRelease = [this](rhi::Texture t) {
            main_.preview.forget(t);
            other_.preview.forget(t);
            hoverPreview_.forget(t);
        };
    replayGraph_ = replayPass_ = replayEvent_ = -1;
    replayBeforePending_ = false;
    groupNode_ = UINT32_MAX;
    rebuildTree();
}

bool FrameDebuggerView::textureUsable(rhi::Texture t, uint64_t serial) const {
    return t && context_.renderer().device().debug().alive(rhi::ObjectType::Texture, t.value, serial);
}

void FrameDebuggerView::close() {
    historyJob_.reset();
    rhi::Device& device = context_.renderer().device();
    for (Readback& r : readbacks_) device.destroyBuffer(r.buffer);  // deferred: the GPU may still copy into it
    readbacks_.clear();
    rhi::diagnostics::setToolAction("");
    for (Preview* p : {&main_, &other_}) {
        if (p->uiTexture) render::uiRemoveTexture(p->uiTexture);
        p->uiTexture = 0;
        p->uiView = {};
        p->preview.forgetAll();
        p->snapshot = UINT32_MAX;
        p->resource = UINT32_MAX;
        p->live = {};
        p->liveSerial = 0;
        p->rangePending = false;
    }
    if (hoverUi_) render::uiRemoveTexture(hoverUi_);
    hoverUi_ = 0;
    hoverUiView_ = {};
    if (pending_) render::frameCaptureHub().cancel(pending_);
    pending_.reset();
    installCapture(nullptr);
    snapshotCache_.clear();
    history_.clear();
    pass_ = event_ = -1;
}

void FrameDebuggerView::requestCapture(const std::string& filter) {
    rhi::Device& device = context_.renderer().device();
    render::FrameCapture::Settings settings;
    settings.filter = filter;
    settings.memoryLimit = memoryLimitMb_ << 20;
    pending_ = std::make_shared<FrameCapture>(device, settings);
    pendingFilter_ = filter;
    captureError_.clear();
    render::frameCaptureHub().request(pending_);
    status_ = tr("Capturing the next frame...");
}

// The selected command replayed (and the one before it, for before / after and difference views), in
// the background: started once the selection stayed put for a moment, shown when the GPU is done.
void FrameDebuggerView::updateReplay() {
    if (!capture_ || !capture_->device().caps().frameCaptureReplay) return;
    // what is in flight
    if (capture_->lastReplay(0).pending && capture_->poll(0)) {
        for (Preview* pr : {&main_, &other_}) pr->rangeDone = false;
        const render::CaptureReplay& r = capture_->lastReplay(0);
        status_ = r.valid() ? trf("Replayed up to command {} ({:.1f} ms)", r.event, r.milliseconds) : trf("Replay: {}", r.error);
    }
    if (replayBeforePending_ && !capture_->lastReplay(0).pending && !historyJob_) {
        replayBeforePending_ = false;
        const render::CaptureReplay& r = capture_->lastReplay(0);
        if (r.valid() && r.event > 0) {
            render::ReplayOptions o;
            o.allowUnknownContent = replayAnyway_;
            capture_->replayAsync(r.graph, r.pass, r.event - 1, 1, o);
        }
    }
    if (capture_->lastReplay(1).pending && !historyJob_ && capture_->poll(1)) other_.rangeDone = false;
    if (!capture_->lastReplay(0).pending && !capture_->lastReplay(1).pending && !historyJob_) rhi::diagnostics::setToolAction("");
    const CapturePass* p = pass();
    if (!replayOn_ || !p || event_ < 0 || moment_ != Moment::AfterEvent) return;
    const bool before = compare_ == Compare::BeforeAfter || compare_ == Compare::Difference;
    if (replayGraph_ == graph_ && replayPass_ == pass_ && replayEvent_ == event_ && replayBefore_ == before) return;
    // the selection must stay put for a moment (holding an arrow key does not replay every step)
    if (std::chrono::steady_clock::now() - selectionTime_ < std::chrono::milliseconds(150)) return;
    if (capture_->lastReplay(0).pending) return;  // one at a time: the next one when this is done
    startReplay(replayPass_ == pass_ && replayGraph_ == graph_ && replayAnyway_);
}

void FrameDebuggerView::startReplay(bool anyway) {
    const CapturePass* p = pass();
    if (!capture_ || !p || event_ < 0) return;
    const bool before = compare_ == Compare::BeforeAfter || compare_ == Compare::Difference;
    replayGraph_ = graph_;
    replayPass_ = pass_;
    replayEvent_ = event_;
    replayBefore_ = before;
    replayAnyway_ = anyway;
    render::ReplayOptions o;
    o.allowUnknownContent = anyway;
    rhi::diagnostics::setToolAction(std::format("Frame Debugger: replay of '{}' up to command {}", p->name, event_));
    const render::CaptureReplay& r = capture_->replayAsync(static_cast<uint32_t>(graph_), static_cast<uint32_t>(pass_), static_cast<uint32_t>(event_), 0, o);
    replayBeforePending_ = before && event_ > 0 && r.valid() && !historyJob_;
    for (Preview* pr : {&main_, &other_}) pr->rangeDone = false;
    status_ = !r.valid() ? trf("Replay: {}", r.error) : r.pending ? std::string(tr("Replaying...")) : trf("Replayed up to command {} ({:.1f} ms)", event_, r.milliseconds);
}

bool FrameDebuggerView::replaying() const {
    if (!capture_ || moment_ != Moment::AfterEvent || event_ < 0) return false;
    const render::CaptureReplay& r = capture_->lastReplay(0);
    return r.ready() && static_cast<int>(r.graph) == graph_ && static_cast<int>(r.pass) == pass_ && static_cast<int>(r.event) == event_;
}

bool FrameDebuggerView::replayPending() const {
    if (!capture_ || moment_ != Moment::AfterEvent || event_ < 0 || !replayOn_) return false;
    const render::CaptureReplay& r = capture_->lastReplay(0);
    const bool selected = replayGraph_ == graph_ && replayPass_ == pass_ && replayEvent_ == event_;
    return !selected || (r.pending && static_cast<int>(r.pass) == pass_);
}

void FrameDebuggerView::update() {
    updateReadbacks();
    if (historyJob_) {
        if (historyJob_->step()) {
            history_ = historyJob_->entries();
            historyJob_.reset();
            rhi::diagnostics::setToolAction("");
            replayGraph_ = replayPass_ = replayEvent_ = -1;  // slot 1 was the history's: the before view replays again
        } else {
            history_ = historyJob_->entries();
        }
    }
    updateReplay();
    if (!pending_) return;
    rhi::Device& device = context_.renderer().device();
    render::frameCaptureHub().update(device, device.frameNumber());
    if (!pending_->complete()) return;
    std::shared_ptr<FrameCapture> done = std::move(pending_);
    pending_.reset();
    // nothing of the chosen view was drawn in that frame (hidden behind another tab, minimized):
    // the previous capture, if any, stays shown
    if (done->graphs.empty()) {
        captureError_ = pendingFilter_.empty() ? "no render graph ran in that frame"
                                               : pendingFilter_ + " was not drawn in that frame (is it on screen, not behind another tab?)";
        status_ = pendingFilter_.empty() ? std::string(tr("Nothing was captured: no render graph ran in that frame."))
                                         : trf("Nothing was captured: {} was not drawn in that frame (is it on screen, not behind another tab?).",
                                               tr(pendingFilter_.c_str()));
        return;
    }
    // the new capture replaces the old one (the previews forget the old snapshots first)
    snapshotCache_.clear();
    history_.clear();
    const std::string keep = selectedKey_;  // the same group / pass / command in the new capture (by its path)
    installCapture(std::move(done));
    status_ = trf("Captured frame {}: {} graph(s), {} snapshots ({})", capture_->frameNumber, capture_->graphs.size(), capture_->snapshots.size(),
                  bytesText(capture_->snapshotBytes));
    graph_ = std::clamp(graph_, 0, static_cast<int>(capture_->graphs.size()) - 1);
    pass_ = event_ = -1;
    if (!keep.empty()) {
        // a command: its pass's key + "/<index>"; a pass, a group: their key
        uint32_t node = tree_.findKey(keep);
        uint32_t event = UINT32_MAX;
        if (node == UINT32_MAX)
            if (const size_t slash = keep.rfind('/'); slash != std::string::npos) {
                node = tree_.findKey(keep.substr(0, slash));
                event = static_cast<uint32_t>(std::strtoul(keep.c_str() + slash + 1, nullptr, 10));
            }
        if (node != UINT32_MAX) {
            const render::CaptureTreeNode& n = tree_.node(node);
            if (event != UINT32_MAX && n.kind == render::CaptureTreeNode::Kind::Pass) node = tree_.findEvent(n.graph, n.pass, event);
            selectNode(node, false);
            revealNode(node);
        }
    }
}

bool FrameDebuggerView::selectPass(const std::string& graphLabel, const std::string& passName) {
    if (!capture_) return false;
    for (size_t g = 0; g < capture_->graphs.size(); ++g) {
        if (!graphLabel.empty() && capture_->graphs[g].label != graphLabel) continue;
        const auto& passes = capture_->graphs[g].passes;
        for (size_t p = 0; p < passes.size(); ++p)
            if (passes[p].name == passName) {
                graph_ = static_cast<int>(g);
                groupNode_ = UINT32_MAX;
                selectEvent(static_cast<uint32_t>(p), passes[p].events.empty() ? UINT32_MAX : static_cast<uint32_t>(passes[p].events.size() - 1));
                revealNode(selectedNode());
                return true;
            }
    }
    return false;
}

const CaptureGraph* FrameDebuggerView::graph() const {
    if (!capture_ || graph_ < 0 || graph_ >= static_cast<int>(capture_->graphs.size())) return nullptr;
    return &capture_->graphs[static_cast<size_t>(graph_)];
}

const CapturePass* FrameDebuggerView::pass() const {
    const CaptureGraph* g = graph();
    if (!g || pass_ < 0 || pass_ >= static_cast<int>(g->passes.size())) return nullptr;
    return &g->passes[static_cast<size_t>(pass_)];
}

std::string FrameDebuggerView::assetName(uint64_t asset) const {
    if (!asset) return {};
    return context_.assets().displayName(asset);
}

std::vector<uint32_t> FrameDebuggerView::tagEntities(const CapturePass& p, uint32_t event) const {
    std::vector<uint32_t> out;
    if (event >= p.events.size() || p.events[event].tag == UINT32_MAX) return out;
    const uint8_t* d = capture_->commandData(p, p.events[p.events[event].tag]);
    const auto tag = rhi::readCmd<rhi::cmd::ObjectTag>(d);
    const uint32_t* e = rhi::cmd::tagEntities(d);
    out.assign(e, e + tag.entityCount);
    return out;
}

void FrameDebuggerView::selectEvent(uint32_t passIndex, uint32_t event) {
    selectionTime_ = std::chrono::steady_clock::now();
    groupNode_ = UINT32_MAX;
    pass_ = static_cast<int>(passIndex);
    event_ = event == UINT32_MAX ? -1 : static_cast<int>(event);
    const CapturePass* p = pass();
    if (!p) return;
    selectedKey_ = tree_.keyOf(selectedNode());
    // the texture to show: the event's render target, else what the pass wrote
    uint32_t resource = UINT32_MAX;
    if (event_ >= static_cast<int>(p->events.size())) event_ = static_cast<int>(p->events.size()) - 1;
    if (event_ >= 0) {
        const render::CaptureState s = stateAt(static_cast<uint32_t>(graph_), passIndex, static_cast<uint32_t>(event_));
        if (s.inRenderPass) {
            const rhi::TextureView v = s.rendering.colorCount ? s.rendering.colors[0].view : s.rendering.depth.view;
            if (auto it = capture_->views.find(v.value); it != capture_->views.end()) resource = capture_->findTexture(*graph(), it->second.texture);
        }
    }
    if (resource == UINT32_MAX)
        for (uint32_t r : p->written)
            if (r < graph()->resources.size() && !graph()->resources[r].buffer) {
                resource = r;
                break;
            }
    // a pinned texture stays; else the preview follows the selection
    if (!main_.pinned && resource != UINT32_MAX &&
        (main_.resource == UINT32_MAX || std::find(p->written.begin(), p->written.end(), main_.resource) == p->written.end()))
        choosePreviewResource(main_, resource);
    if (selectObjects_ && event_ >= 0) {
        const std::vector<uint32_t> entities = tagEntities(*p, static_cast<uint32_t>(event_));
        if (!entities.empty()) context_.selectEntities(std::vector<EntityId>(entities.begin(), entities.end()));
    }
}

void FrameDebuggerView::choosePreviewResource(Preview& p, uint32_t resource) {
    p.resource = resource;
    p.live = {};
    p.liveSerial = 0;
    p.rangeDone = false;
    p.params.mip = 0;
    p.params.layer = 0;
    p.params.sample = UINT32_MAX;
    if (const CaptureGraph* g = graph(); g && resource < g->resources.size()) {
        const CaptureResource& r = g->resources[resource];
        p.params.mode = r.visualize;
        const bool depth = rhi::isDepthFormat(r.desc.format);
        p.params.channels[0] = true;
        p.params.channels[1] = p.params.channels[2] = !depth;
        p.params.channels[3] = false;
        p.params.srgb = !depth;
        if (r.visualize == rhi::VisualizeHint::TileAtlas && p.params.tileSize == 0) p.params.tileSize = 256;
        p.autoRange = depth || r.visualize == rhi::VisualizeHint::None;
    }
}

// ============================================================================== snapshots

uint32_t FrameDebuggerView::resolveSnapshot(const Preview& p, bool before) const {
    const CaptureGraph* g = graph();
    const CapturePass* ps = pass();
    if (!g || p.resource >= g->resources.size()) return UINT32_MAX;
    if (!ps) return g->resources[p.resource].history.empty() ? UINT32_MAX : g->resources[p.resource].history.back().second;
    const uint32_t passIndex = static_cast<uint32_t>(pass_);
    Moment m = moment_;
    if (before) m = Moment::BeforePass;
    if (m == Moment::StartOfFrame) {
        for (const auto& [pi, snap] : g->resources[p.resource].history)
            if (pi == UINT32_MAX) return snap;
        return UINT32_MAX;
    }
    if (m == Moment::BeforePass) return capture_->snapshotBefore(*g, p.resource, passIndex);
    if (m == Moment::AfterEvent && event_ >= 0 && event_ < static_cast<int>(ps->events.size())) {
        // inside a render pass of a Custom pass: the snapshot after that render pass (replay shows
        // the exact event: Replay)
        const CaptureEvent& e = ps->events[static_cast<size_t>(event_)];
        if (e.renderPass != UINT32_MAX && e.renderPass < ps->renderPasses.size())
            for (uint32_t snap : ps->renderPasses[e.renderPass].snapshots)
                if (snap < capture_->snapshots.size() && capture_->snapshots[snap].resource == p.resource) return snap;
    }
    return capture_->snapshotAfter(*g, p.resource, passIndex);
}

void FrameDebuggerView::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) {
    if (!capture_) return;
    rhi::Device& device = context_.renderer().device();
    if (!shaderReady_ && !shaderFailed_) {
        std::string error;
        shaderReady_ = main_.preview.init(device, shaderDir_, &error) && other_.preview.init(device, shaderDir_, &error) &&
                       hoverPreview_.init(device, shaderDir_, &error);
        if (!shaderReady_) {
            shaderFailed_ = true;
            logError("Frame Debugger: texture preview: {}", error);
        }
    }
    if (!shaderReady_) return;
    // the small picture a tooltip asked for (a name under the cursor)
    if (hoverWanted_ < capture_->snapshots.size() && capture_->snapshots[hoverWanted_].texture) {
        const CaptureSnapshot& hs = capture_->snapshots[hoverWanted_];
        if (auto info = device.debug().texture(hs.texture)) {
            render::TexturePreview::Params hp;
            hp.mode = info->desc.visualize;
            const bool depth = rhi::isDepthFormat(info->desc.format);
            hp.channels[1] = hp.channels[2] = !depth;
            hp.srgb = !depth;
            if (depth) hp.min = 0.9f;
            const float fit = 160.0f / static_cast<float>(std::max(info->desc.width, info->desc.height));
            hp.width = std::max(1u, static_cast<uint32_t>(static_cast<float>(info->desc.width) * fit));
            hp.height = std::max(1u, static_cast<uint32_t>(static_cast<float>(info->desc.height) * fit));
            if (const rhi::TextureView out = hoverPreview_.record(cmd, frameIndex, hs.texture, info->desc, hp)) {
                if (out != hoverUiView_) {
                    if (hoverUi_) render::uiRemoveTexture(hoverUi_);
                    hoverUi_ = render::uiAddTexture(out);
                    hoverUiView_ = out;
                }
                hoverRecorded_ = hoverWanted_;
            }
        }
    }
    hoverWanted_ = UINT32_MAX;  // asked for again while the tooltip stays
    for (Preview* p : {&main_, &other_}) {
        const bool second = p == &other_;
        if (second && compare_ == Compare::None) continue;
        rhi::Texture texture;
        rhi::TextureDesc desc;
        if (p->live) {
            // a texture outside the graph, as it is now: only while it is still the same object
            if (auto info = device.debug().texture(p->live); info && info->serial == p->liveSerial) {
                texture = p->live;
                desc = info->desc;
            }
        } else {
            // the second preview: the main texture before the pass (before / after, or the difference
            // of what the pass changed), or another texture
            const bool sameBefore = second && (compare_ == Compare::BeforeAfter ||
                                               (compare_ == Compare::Difference && (other_.resource == UINT32_MAX || other_.resource == main_.resource)));
            const Preview& source = sameBefore ? main_ : *p;
            const uint32_t snap = resolveSnapshot(source, sameBefore);
            p->snapshot = snap;
            if (snap < capture_->snapshots.size() && capture_->snapshots[snap].texture) {
                const CaptureSnapshot& s = capture_->snapshots[snap];
                texture = s.texture;
                if (auto info = device.debug().texture(s.texture)) desc = info->desc;
            }
            // the exact state after the selected command (replay); the second view: before it
            if (replaying()) {
                const render::CaptureReplay& r = capture_->lastReplay(sameBefore && event_ > 0 ? 1 : 0);
                const bool matches = !sameBefore || (event_ > 0 && static_cast<int>(r.event) == event_ - 1 && static_cast<int>(r.pass) == pass_);
                if (const rhi::Texture t = matches && r.valid() ? r.texture(source.resource) : rhi::Texture{}) {
                    texture = t;
                    if (auto info = device.debug().texture(t)) desc = info->desc;
                }
            }
            if (second && compare_ == Compare::BeforeAfter) p->params = main_.params;
        }
        if (!texture) continue;
        if (p->autoRange && !p->rangeDone && !p->rangePending && !(second && compare_ == Compare::Difference)) autoRange(*p, texture, desc);
        render::TexturePreview::Params params = p->params;
        if (second) params.probeX = params.probeY = -1;
        rhi::TextureView out;
        if (second && compare_ == Compare::Difference) {
            // |main - other| (the same texture at another moment, or another texture of the same size)
            rhi::Texture a;
            rhi::TextureDesc descA;
            if (main_.snapshot < capture_->snapshots.size() && capture_->snapshots[main_.snapshot].texture) {
                a = capture_->snapshots[main_.snapshot].texture;
                if (auto info = device.debug().texture(a)) descA = info->desc;
            }
            params = main_.params;
            params.min = 0.0f;
            params.max = std::max(1e-6f, main_.params.max - main_.params.min);
            if (a) out = p->preview.recordDifference(cmd, frameIndex, a, descA, texture, desc, params);
        } else {
            out = p->preview.record(cmd, frameIndex, texture, desc, params);
        }
        if (out && out != p->uiView) {
            if (p->uiTexture) render::uiRemoveTexture(p->uiTexture);
            p->uiTexture = render::uiAddTexture(out);
            p->uiView = out;
        }
    }
}

// ============================================================================== window

void FrameDebuggerView::draw(bool& open) {
    ME_PROFILE_SCOPE("Frame Debugger window");  // its cost per editor frame (docs/design/profiler-benchmark.md)
    ImGui::SetNextWindowSize(ImVec2(1100, 700), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Frame Debugger", "FrameDebugger").c_str(), &open)) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // a view of a captured frame: nothing to undo
    if (!deviceLostNote_.empty()) {
        // once: the previous session lost the GPU while this window replayed something
        const std::string action = deviceLostNote_.substr(0, deviceLostNote_.find('\n'));
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", trf("The previous session ended with the GPU lost during: {}", action).c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", deviceLostNote_.c_str());
        auto dismiss = [&] {
            std::error_code ec;
            std::filesystem::remove(pathFromUtf8(deviceLostFile_), ec);
            deviceLostNote_.clear();
        };
        if (ui::smallButton(tr("Turn automatic replay off"))) {
            replayOn_ = false;
            context_.packageSettings("me.profiler")["frameDebuggerReplay"] = false;
            context_.saveEditorSettings();
            dismiss();
        }
        ImGui::SameLine();
        if (ui::smallButton(tr("Dismiss"))) dismiss();
        ImGui::Separator();
    }
    drawToolbar();
    if (!capture_ || !graph()) {  // (a capture always has a graph; the views below rely on it)
        drawEmptyState();
        drawLastFrame();
        ImGui::End();
        return;
    }
    const float treeWidth = treeWidth_ > 100.0f ? treeWidth_ : std::max(280.0f, ImGui::GetContentRegionAvail().x * 0.34f);
    ImGui::SetNextWindowSize(ImVec2(treeWidth, 0), ImGuiCond_Appearing);
    ImGui::BeginChild("tree", ImVec2(treeWidth, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders);
    drawTree();
    ImGui::EndChild();
    // the tree's width, kept for the next session (when the user let go of the splitter)
    if (const float w = ImGui::GetItemRectSize().x; std::abs(w - treeWidth_) > 2.0f && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        treeWidth_ = w;
        saveViewSettings();
    }
    ImGui::SameLine();
    ImGui::BeginChild("details", ImVec2(0, 0));
    drawPathBar();
    drawDetails();
    ImGui::EndChild();
    ImGui::End();
}

void FrameDebuggerView::drawToolbar() {
    const char* targets[] = {tr("Scene view"), tr("Game view"), tr("Every graph")};
    ImGui::SetNextItemWidth(130);
    if (ImGui::Combo("##target", &target_, targets, 3)) saveViewSettings();
    ImGui::SameLine();
    ImGui::BeginDisabled(pending_ != nullptr);
    if (ui::button(tr("Capture")) || (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_F11, false)))
        captureTarget();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Captures the next frame of the chosen view: every pass, every command, textures before and after each step (F11 in this window, Ctrl+F11 anywhere in the editor)."));
    // a graphics debugger the editor was started from (RenderDoc): the same frame there, with the engine's labels
    if (const std::string tool = render::ExternalCapture::tool(); !tool.empty()) {
        ImGui::SameLine();
        if (ui::button(trf("Capture in {}", tool).c_str())) render::ExternalCapture::trigger();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", trf("The next frame in {} (the pass labels and object names of the engine are there too). Captures so far: {}", tool,
                                        render::ExternalCapture::captureCount())
                                        .c_str());
        if (render::ExternalCapture::captureCount() > 0) {
            ImGui::SameLine();
            if (ui::smallButton(trf("Open {}", tool).c_str())) render::ExternalCapture::openTool();
        }
    }
    if (capture_) {
        ImGui::SameLine();
        if (ui::button(tr("Close capture"))) {
            close();
            return;
        }
    }
    // less used settings: a menu
    ImGui::SameLine();
    if (ui::button("...")) ImGui::OpenPopup("more");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("More settings"));
    if (ImGui::BeginPopup("more")) {
        ImGui::SetNextItemWidth(120);
        int limit = static_cast<int>(memoryLimitMb_);
        if (ImGui::DragInt(tr("Capture memory (MB)"), &limit, 16, 64, 16384)) {
            memoryLimitMb_ = static_cast<uint64_t>(limit);
            context_.packageSettings("me.profiler")["captureMemoryMb"] = memoryLimitMb_;
            context_.saveEditorSettings();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("GPU memory the snapshots of a capture may take; above it snapshots are skipped (shown as such). Also in Edit > Preferences > Profiler."));
        if (ImGui::Checkbox(tr("Replay the selected command"), &replayOn_)) {
            context_.packageSettings("me.profiler")["frameDebuggerReplay"] = replayOn_;
            context_.saveEditorSettings();
        }
        ImGui::EndPopup();
    }
    if (!status_.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status_.c_str());
    }
    if (capture_) {
        ImGui::TextDisabled("%s", trf("{} {} on {} | frame {} | {} snapshots, {}", capture_->backend, capture_->tier, capture_->adapter, capture_->frameNumber,
                                      capture_->snapshots.size(), bytesText(capture_->snapshotBytes))
                                     .c_str());
        // what was not captured exactly: one line with a count, the list when opened
        size_t skipped = 0;
        for (const CaptureSnapshot& sn : capture_->snapshots) skipped += !sn.skipped.empty();
        if (!capture_->warnings.empty() || skipped) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram));
            const bool open = ImGui::TreeNodeEx("warnings", ImGuiTreeNodeFlags_None, "%s",
                                                trf("{} warning(s), {} snapshot(s) skipped", capture_->warnings.size(), skipped).c_str());
            ImGui::PopStyleColor();
            if (open) {
                for (const std::string& w : capture_->warnings) ImGui::BulletText("%s", w.c_str());
                std::map<std::string, size_t> reasons;
                for (const CaptureSnapshot& sn : capture_->snapshots)
                    if (!sn.skipped.empty()) ++reasons[sn.skipped];
                for (const auto& [why, n] : reasons) ImGui::BulletText("%s", trf("{} x {}", n, why).c_str());
                ImGui::TreePop();
            }
        }
    }
}

void FrameDebuggerView::saveViewSettings() {
    nlohmann::json& v = context_.packageSettings("me.profiler")["frameDebugger"];
    v = nlohmann::json{{"moment", static_cast<int>(moment_)}, {"compare", static_cast<int>(compare_)}, {"target", target_},
                       {"showState", showState_}, {"showCulled", treeOptions_.showCulled}, {"selectObjects", selectObjects_},
                       {"viewOptions", viewOptionsOpen_}, {"treeWidth", treeWidth_}};
    context_.saveEditorSettings();
}

void FrameDebuggerView::captureTarget() { requestCapture(target_ == 0 ? "Scene view" : target_ == 1 ? "Game view" : ""); }

// No capture yet: how to start, then the last frame's graph (no capture needed).
void FrameDebuggerView::drawEmptyState() {
    ImGui::Spacing();
    const float w = std::min(320.0f, ImGui::GetContentRegionAvail().x);
    ImGui::BeginDisabled(pending_ != nullptr);
    if (ImGui::Button(pending_ ? tr("Capturing...") : tr("Capture a frame"), ImVec2(w, ImGui::GetFrameHeight() * 2.0f))) captureTarget();
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("How to start:"));
    ImGui::PushTextWrapPos(0);
    for (const char* step : {tr("Choose the view above (the Scene view, the Game view, or every graph of the frame) and press Capture (F11 here, Ctrl+F11 anywhere)."),
                             tr("Pick a group, a pass or a command in the tree on the left: its textures, pipeline state and buffers show on the right."),
                             tr("Click a pixel of the texture to list what wrote it (Pixel history); right-click a row of the tree for more.")}) {
        ImGui::Bullet();
        ImGui::TextUnformatted(step);
    }
    ImGui::TextDisabled("%s", tr("Keys: Up / Down through the tree, Left / Right close / open; over the picture: Left / Right through the commands, Ctrl+Left / Right through the passes that wrote the texture, R G B A channels, F fit, 1 one texel per pixel."));
    ImGui::PopTextWrapPos();
    ImGui::Separator();
}

// The renderer's statistics and the last frame's render graph (no capture needed).
void FrameDebuggerView::drawLastFrame() {
    render::SceneRenderer& renderer = context_.renderer();
    const render::RenderStats& stats = renderer.stats();
    ImGui::TextDisabled("%s", trf("{} draw calls, {} instances, {} triangles", stats.drawCalls, stats.instances, stats.triangles).c_str());
    if (stats.gpuMs >= 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", trf("| GPU {:.2f} ms", stats.gpuMs).c_str());
    }
    if (stats.shadowCascades || stats.shadowLights)
        ImGui::TextDisabled("%s", trf("Shadows: {} cascades, {} lights, {} tiles drawn + {} cached, {} draw calls, {} triangles", stats.shadowCascades,
                                      stats.shadowLights, stats.shadowViews, stats.shadowViewsCached, stats.shadowDrawCalls, stats.shadowTriangles)
                                     .c_str());
    ImGui::Separator();
    ImGui::TextWrapped("%s", tr("Capture a frame to see every pass and command of it with the textures before and after each step, the pipeline state, "
                               "buffers and resources. Below: the render graph of the last frame."));
    for (const render::RGExecutionInfo& e : renderer.graph().lastFrame()) {
        uint32_t culled = 0;
        for (const render::RGPassInfo& p : e.passes) culled += p.culled;
        if (!ImGui::CollapsingHeader(trf("{}: {} passes, {} culled, GPU {:.2f} ms###rg{}", e.label, e.passes.size(), culled, std::max(e.gpuMs, 0.0f),
                                         e.label)
                                         .c_str()))
            continue;
        if (ImGui::BeginTable(e.label.c_str(), 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn(tr("Pass"));
            ImGui::TableSetupColumn(tr("Type"), ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn(tr("GPU"), ImGuiTableColumnFlags_WidthFixed, 64);
            ImGui::TableSetupColumn(tr("Reads"));
            ImGui::TableSetupColumn(tr("Writes"));
            ImGui::TableHeadersRow();
            auto join = [](const std::vector<std::string>& v) {
                std::string out;
                for (const std::string& s : v) out += (out.empty() ? "" : ", ") + s;
                return out;
            };
            for (const render::RGPassInfo& p : e.passes) {
                ImGui::TableNextRow();
                if (p.culled) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.culled ? (p.name + "  " + tr("(culled)")).c_str() : p.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(passTypeName(p.type));
                ImGui::TableNextColumn();
                if (p.gpuMs >= 0) ImGui::Text("%.3f ms", p.gpuMs);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", join(p.reads).c_str());
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", join(p.writes).c_str());
                if (p.culled) ImGui::PopStyleColor();
            }
            ImGui::EndTable();
        }
    }
}

// ---- tree

std::string FrameDebuggerView::eventText(const CapturePass& p, uint32_t event) const {
    if (event >= p.events.size()) return {};
    return eventText(p, event, capture_->stateAt(p, event));
}

// What a command is, in a line (the tree, the pixel history): `state` is the GPU state at it (the tree
// walks each pass once and passes it in; nothing here walks the commands again).
std::string FrameDebuggerView::eventText(const CapturePass& p, uint32_t event, const render::CaptureState& state) const {
    if (event >= p.events.size()) return {};
    const CaptureEvent& e = p.events[event];
    const uint8_t* d = capture_->commandData(p, e);
    using rhi::cmd::Op;
    std::string who;
    if (e.tag != UINT32_MAX) {
        const uint8_t* td = capture_->commandData(p, p.events[e.tag]);
        const auto tag = rhi::readCmd<rhi::cmd::ObjectTag>(td);
        const std::string text = rhi::cmd::tagText(td, tag);
        const std::string mesh = assetName(tag.mesh), material = assetName(tag.material);
        who = text;
        if (!mesh.empty()) who += (who.empty() ? "" : " ") + mesh;
        if (!material.empty()) who += " [" + material + "]";
        if (tag.entityCount == 1) who += std::format(" #{}", rhi::cmd::tagEntities(td)[0]);
        else if (tag.entityCount > 1) who += trf(" ({} entities)", tag.entityCount);
    }
    auto pipelineName = [&](rhi::BindPoint point) {
        const rhi::Pipeline pipe = point == rhi::BindPoint::Compute ? state.computePipeline : state.graphicsPipeline;
        auto it = capture_->pipelines.find(pipe.value);
        return it != capture_->pipelines.end() ? it->second.name : std::string();
    };
    switch (e.op) {
        case Op::Draw: {
            const auto c = rhi::readCmd<rhi::cmd::Draw>(d);
            return trf("Draw {} vertices x {} — {}", c.vertexCount, c.instanceCount, who.empty() ? pipelineName(rhi::BindPoint::Graphics) : who);
        }
        case Op::DrawIndexed: {
            const auto c = rhi::readCmd<rhi::cmd::DrawIndexed>(d);
            return trf("DrawIndexed {} indices x {} — {}", c.indexCount, c.instanceCount, who.empty() ? pipelineName(rhi::BindPoint::Graphics) : who);
        }
        case Op::DrawIndirect:
        case Op::DrawIndexedIndirect:
        case Op::DrawIndexedIndirectCount: return std::format("{} — {}", opName(e.op), who.empty() ? pipelineName(rhi::BindPoint::Graphics) : who);
        case Op::Dispatch: {
            const auto c = rhi::readCmd<rhi::cmd::Dispatch>(d);
            return trf("Dispatch {}x{}x{} — {}{}", c.x, c.y, c.z, pipelineName(rhi::BindPoint::Compute), who.empty() ? "" : " " + who);
        }
        case Op::DispatchIndirect: return std::format("DispatchIndirect — {}{}", pipelineName(rhi::BindPoint::Compute), who.empty() ? "" : " " + who);
        case Op::BeginLabel:
        case Op::Marker: return rhi::cmd::labelText(d);
        case Op::BeginRendering: {
            const auto ri = rhi::readCmd<rhi::RenderingInfo>(d);
            std::string targets;
            auto add = [&](rhi::TextureView v) {
                auto it = capture_->views.find(v.value);
                if (it == capture_->views.end()) return;
                std::string name = capture_->textureName(it->second.texture);
                if (it->second.desc.baseLayer || (it->second.desc.layerCount != UINT32_MAX && it->second.desc.layerCount > 1))
                    name += trf(" [layer {}]", it->second.desc.baseLayer);
                targets += (targets.empty() ? "" : ", ") + name;
            };
            for (uint32_t k = 0; k < ri.colorCount; ++k) add(ri.colors[k].view);
            if (ri.hasDepth) add(ri.depth.view);
            return trf("Render pass {}x{}: {}", ri.width, ri.height, targets);
        }
        case Op::Barrier: {
            const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
            return trf("Barrier: {} textures, {} buffers, {} memory", c.textures, c.buffers, c.memory);
        }
        case Op::CopyTexture: {
            const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
            return std::format("CopyTexture {} -> {}", capture_->textureName(c.src), capture_->textureName(c.dst));
        }
        case Op::CopyBuffer: {
            const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
            return std::format("CopyBuffer {} -> {}", capture_->bufferName(c.src), capture_->bufferName(c.dst));
        }
        case Op::CopyBufferToTexture:
        case Op::CopyTextureToBuffer: {
            const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
            return std::format("{} {} / {}", opName(e.op), capture_->textureName(c.texture), capture_->bufferName(c.buffer));
        }
        case Op::ClearColor: return std::format("ClearColor {}", capture_->textureName(rhi::readCmd<rhi::cmd::ClearColor>(d).texture));
        case Op::ClearDepth: return std::format("ClearDepth {}", capture_->textureName(rhi::readCmd<rhi::cmd::ClearDepth>(d).texture));
        case Op::FillBuffer: return std::format("FillBuffer {}", capture_->bufferName(rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer));
        case Op::UpdateBuffer: return std::format("UpdateBuffer {}", capture_->bufferName(rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer));
        case Op::BindPipeline: {
            const auto c = rhi::readCmd<rhi::cmd::BindPipeline>(d);
            auto it = capture_->pipelines.find(c.pipeline.value);
            return std::format("BindPipeline {}", it != capture_->pipelines.end() ? it->second.name : "?");
        }
        case Op::Native: return tr("Native commands (Vulkan): their contents are not visible");
        default: return opName(e.op);
    }
}

// ---- details

void FrameDebuggerView::drawDetails() {
    // every tab is there whatever is selected (a texture can be shown with no pass selected); a "Show"
    // anywhere switches to the tab with what it shows
    // a "Show" asks for a tab during this frame's drawing (often from inside another tab): taken now,
    // switched to in this draw, asked again by the next "Show"
    const Tab want = requestedTab_;
    requestedTab_ = Tab::None;
    auto tab = [&](const char* name, Tab which, auto&& body) {
        const ImGuiTabItemFlags flags = want == which ? ImGuiTabItemFlags_SetSelected : 0;
        if (ImGui::BeginTabItem(name, nullptr, flags)) {
            body();
            ImGui::EndTabItem();
        }
    };
    if (groupNode_ != UINT32_MAX && groupNode_ < tree_.size()) {
        drawGroupSummary(groupNode_);
        ImGui::Separator();
    }
    if (ImGui::BeginTabBar("details")) {
        tab(tr("Textures"), Tab::Textures, [&] { drawTextureTab(); });
        tab(tr("Pipeline state"), Tab::Pipeline, [&] {
            if (!pass() || event_ < 0) ImGui::TextWrapped("%s", tr("Select a command (a draw, a dispatch) in the tree: its pipeline, shaders, bindings, push constants and fixed-function state show here."));
            else drawPipelineTab();
        });
        tab(tr("Buffers"), Tab::Buffers, [&] { drawBuffersTab(); });
        tab(tr("Pass"), Tab::Pass, [&] {
            if (!pass()) ImGui::TextWrapped("%s", tr("Select a pass in the tree: its type, GPU time, commands and the resources it declared show here."));
            else drawPassTab();
        });
        tab(tr("Resources"), Tab::Resources, [&] { drawResourcesTab(); });
        tab(tr("Pixel history"), Tab::PixelHistory, [&] { drawPixelHistory(); });
        ImGui::EndTabBar();
    }
}

// A graph, a group or a repetition selected: what is in it.
void FrameDebuggerView::drawGroupSummary(uint32_t node) {
    const render::CaptureTreeNode& n = tree_.node(node);
    ImGui::Text("%s", nodeLabel(node).c_str());
    ImGui::TextDisabled("%s", trf("{} passes, {} draws, {} dispatches", n.passes, n.draws, n.dispatches).c_str());
    if (n.gpuMs >= 0) {
        ImGui::SameLine();
        const float share = tree_.totalGpuMs() > 0 ? n.gpuMs / tree_.totalGpuMs() * 100.0f : 0.0f;
        ImGui::TextDisabled("%s", trf("| GPU {:.3f} ms ({:.1f} % of the frame)", n.gpuMs, share).c_str());
    }
    if (n.warning) ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", tr("Inside: snapshots skipped or native commands"));
    // the most expensive things directly inside
    std::vector<uint32_t> children(n.children.begin(), n.children.end());
    std::sort(children.begin(), children.end(), [&](uint32_t a, uint32_t b) { return tree_.node(a).gpuMs > tree_.node(b).gpuMs; });
    if (!children.empty() && ImGui::BeginTable("inside", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV, ImVec2(0, std::min(200.0f, 24.0f + 20.0f * static_cast<float>(children.size()))))) {
        ImGui::TableSetupColumn(tr("Inside"));
        ImGui::TableSetupColumn(tr("GPU"), ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn(tr("Draws / dispatches"), ImGuiTableColumnFlags_WidthFixed, 120);
        ImGui::TableHeadersRow();
        for (uint32_t c : children) {
            const render::CaptureTreeNode& cn = tree_.node(c);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(c));
            if (ImGui::Selectable(nodeLabel(c).c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
                selectNode(c, true);
                revealNode(c);
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            if (cn.gpuMs >= 0) ImGui::Text("%.3f ms", cn.gpuMs);
            ImGui::TableNextColumn();
            ImGui::Text("%u / %u", cn.draws, cn.dispatches);
        }
        ImGui::EndTable();
    }
}

// ---- navigation

// Shows a texture of the graph in the Textures tab at a moment of the frame: with no pass selected,
// the last pass that wrote it is selected (its state after it).
void FrameDebuggerView::showTexture(uint32_t resource, Moment moment) {
    const CaptureGraph* g = graph();
    if (!g || resource >= g->resources.size()) return;
    if (g->resources[resource].buffer) {
        showBuffer(resource, g->resources[resource].bufferHandle, 0);
        return;
    }
    if (!pass()) {
        uint32_t writer = UINT32_MAX;
        for (const auto& [pi, snap] : g->resources[resource].history)
            if (pi != UINT32_MAX && pi < g->passes.size()) writer = pi;
        if (writer != UINT32_MAX) {
            selectEvent(writer, UINT32_MAX);
            revealNode(selectedNode());
            moment = Moment::AfterPass;
        } else {
            moment = Moment::StartOfFrame;
        }
    }
    choosePreviewResource(main_, resource);  // an explicit "Show" replaces a pinned texture too
    moment_ = moment;
    requestedTab_ = Tab::Textures;
    highlightUntil_ = static_cast<float>(ImGui::GetTime()) + 0.6f;
}

void FrameDebuggerView::showLiveTexture(rhi::Texture tex) {
    main_.resource = UINT32_MAX;
    main_.live = tex;  // a texture outside the graph (materials): as it is now, while it is the same object
    auto ti = capture_->textures.find(tex.value);
    main_.liveSerial = ti != capture_->textures.end() ? ti->second.serial : 0;
    main_.rangeDone = false;
    requestedTab_ = Tab::Textures;
    highlightUntil_ = static_cast<float>(ImGui::GetTime()) + 0.6f;
}

void FrameDebuggerView::showBuffer(uint32_t resource, rhi::Buffer buffer, uint64_t offset) {
    bufferResource_ = resource;
    bufferHandle_ = buffer;
    bufferOffset_ = offset;
    requestedTab_ = Tab::Buffers;
    highlightUntil_ = static_cast<float>(ImGui::GetTime()) + 0.6f;
}

std::string FrameDebuggerView::resourceLabel(uint32_t resource) const {
    const CaptureGraph* g = graph();
    if (!g || resource >= g->resources.size()) return {};
    const CaptureResource& r = g->resources[resource];
    if (r.buffer) return std::format("{} ({})", r.name, bytesText(r.size));
    return std::format("{} ({}x{}{}{}, {})", r.name, r.desc.width, r.desc.height, r.desc.layers > 1 ? std::format("x{}", r.desc.layers) : std::string(),
                       r.desc.samples > 1 ? std::format(", {}x MSAA", r.desc.samples) : std::string(), captureFormatName(r.desc.format));
}

void FrameDebuggerView::drawTextureTab() {
    const CaptureGraph& g = *graph();
    const CapturePass* selectedPass = pass();
    // ---- row 1: which texture, pinned, which moment, replay, comparison
    ImGui::SetNextItemWidth(std::max(200.0f, ImGui::GetContentRegionAvail().x * 0.40f));
    const std::string current = main_.live ? capture_->textureName(main_.live) + " " + tr("(not in the graph)") : resourceLabel(main_.resource);
    if (ImGui::BeginCombo("##texture", current.empty() ? tr("(choose a texture)") : current.c_str())) {
        auto item = [&](uint32_t r, const char* why) {
            if (r >= g.resources.size() || g.resources[r].buffer) return;
            const std::string text = resourceLabel(r) + (why ? std::string("  - ") + why : "");
            if (ImGui::Selectable((text + "##" + std::to_string(r)).c_str(), main_.resource == r)) choosePreviewResource(main_, r);
            if (ImGui::IsItemHovered()) resourceTooltip(r);
        };
        if (selectedPass) {
            ImGui::SeparatorText(tr("Written by this pass"));
            for (uint32_t r : selectedPass->written) item(r, nullptr);
            ImGui::SeparatorText(tr("Used by this pass"));
            for (const render::RGResourceUse& u : selectedPass->uses)
                if (!u.write) item(u.resource, usageName(u.usage));
        }
        ImGui::SeparatorText(tr("Every texture of the frame"));
        for (uint32_t r = 0; r < g.resources.size(); ++r) item(r, nullptr);
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Pin"), &main_.pinned)) saveViewSettings();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Pinned: the texture stays when you select other passes and commands. Not pinned: it follows the selection (the render target of the command, else what the pass wrote)."));
    ImGui::SameLine();
    const char* moments[] = {tr("After the command"), tr("Before the pass"), tr("After the pass"), tr("Start of the frame")};
    int m = static_cast<int>(moment_);
    ImGui::SetNextItemWidth(150);
    if (ImGui::Combo("##moment", &m, moments, 4)) {
        moment_ = static_cast<Moment>(m);
        saveViewSettings();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Moment: when in the frame the texture is shown.\n- After the command: right after the selected command (replayed when Replay is on; else the snapshot after its render pass or pass)\n- Before the pass: as the selected pass found it\n- After the pass: as the selected pass left it\n- Start of the frame: as the frame found it (textures kept between frames)"));
    ImGui::SameLine();
    if (capture_->device().caps().frameCaptureReplay) {
        if (ImGui::Checkbox(tr("Replay"), &replayOn_)) {
            context_.packageSettings("me.profiler")["frameDebuggerReplay"] = replayOn_;
            context_.saveEditorSettings();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Replay: runs the selected pass again, in the background, on copies of what it uses, up to the selected command: the exact state after it. Off: the snapshot after its render pass or pass."));
        ImGui::SameLine();
    }
    const char* compares[] = {tr("No comparison"), tr("Before / after"), tr("Other texture"), tr("Difference")};
    int c = static_cast<int>(compare_);
    ImGui::SetNextItemWidth(140);
    if (ImGui::Combo("##compare", &c, compares, 4)) {
        compare_ = static_cast<Compare>(c);
        if (compare_ == Compare::Other && other_.resource == UINT32_MAX) choosePreviewResource(other_, main_.resource);
        saveViewSettings();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Before / after: the same texture before the selected command (or pass) next to it.\nOther texture: any texture next to it.\nDifference: red where the two differ (the same texture: what the command changed); the range's width is full red."));

    if (main_.resource == UINT32_MAX && !main_.live) {
        ImGui::TextDisabled("%s", selectedPass ? tr("This pass writes no texture. Choose one above.") : tr("Choose a texture above (its state at the end of the frame), or select a pass in the tree."));
        return;
    }
    // ---- the texture's history: every moment it was written, clickable; the film slider
    if (!main_.live) drawResourceHistory();

    const uint32_t snap = main_.snapshot;
    const CaptureSnapshot* s = snap < capture_->snapshots.size() ? &capture_->snapshots[snap] : nullptr;
    const render::CaptureReplay& lr = capture_->lastReplay(0);
    if (replaying()) {
        ImGui::TextDisabled("%s", trf("Replayed up to this command ({:.1f} ms){}", lr.milliseconds, lr.notes.empty() ? "" : ": " + lr.notes.front()).c_str());
        if (ImGui::IsItemHovered() && (lr.notes.size() > 1 || compare_ == Compare::Difference)) {
            std::string tip;
            for (const std::string& n : lr.notes) tip += n + "\n";
            if (compare_ == Compare::Difference) tip += tr("Red: what this command changed.");
            ImGui::SetTooltip("%s", tip.c_str());
        }
    } else if (replayPending() && replayOn_ && capture_->device().caps().frameCaptureReplay) {
        ImGui::TextDisabled("%s", tr("Replaying... (the snapshot after the pass is shown until then)"));
    } else if (lr.pass != UINT32_MAX && !lr.error.empty() && moment_ == Moment::AfterEvent && static_cast<int>(lr.pass) == pass_) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", trf("Not replayed: {}", lr.error).c_str());
        ImGui::PopTextWrapPos();
        if (lr.overridable) {
            if (ui::smallButton(tr("Replay anyway"))) startReplay(true);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The buffers without known content are zeroed: safe, but the result may differ from the frame."));
        }
    }
    if (main_.live && !textureUsable(main_.live, main_.liveSerial)) {
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", tr("(destroyed since the capture)"));
        return;
    }
    if (!main_.live && !replaying() && (!s || !s->texture)) {
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s",
                           s ? trf("No snapshot: {}", s->skipped).c_str() : tr("No snapshot of it at this moment (not written yet in this frame)."));
        return;
    }
    rhi::TextureDesc desc;
    if (main_.live) {
        if (auto info = context_.renderer().device().debug().texture(main_.live)) desc = info->desc;
    } else if (auto info = context_.renderer().device().debug().texture(s->texture)) {
        desc = info->desc;
    }
    // ---- row 2 (folds away): how it is shown
    drawViewOptions(desc);
    // the value under the cursor (exact, read back)
    float v[4];
    if (hoverX_ >= 0 && main_.preview.probe(v))
        ImGui::Text("%s", trf("Pixel {}, {}: {:.6g}  {:.6g}  {:.6g}  {:.6g}", hoverX_, hoverY_, v[0], v[1], v[2], v[3]).c_str());
    else
        ImGui::TextDisabled("%s", tr("Point at the image for exact values; wheel: zoom, middle mouse: move, double click: fit; R G B A: channels, F: fit, 1: one texel per pixel."));
    if (s && !s->skipped.empty()) ImGui::TextDisabled("%s", s->skipped.c_str());

    const float avail = ImGui::GetContentRegionAvail().x;
    const bool two = compare_ != Compare::None;
    const float w = two ? (avail - 8) * 0.5f : avail;
    const float h = std::max(160.0f, ImGui::GetContentRegionAvail().y - 4);
    drawPreviewImage(main_, "##main", w, h);
    if (two) {
        ImGui::SameLine();
        ImGui::BeginGroup();
        if (compare_ == Compare::Other || compare_ == Compare::Difference) {
            ImGui::SetNextItemWidth(w);
            if (ImGui::BeginCombo("##other", other_.resource == UINT32_MAX ? tr("(texture)") : resourceLabel(other_.resource).c_str())) {
                for (uint32_t r = 0; r < graph()->resources.size(); ++r)
                    if (!graph()->resources[r].buffer && ImGui::Selectable((resourceLabel(r) + "##o" + std::to_string(r)).c_str(), other_.resource == r))
                        choosePreviewResource(other_, r);
                ImGui::EndCombo();
            }
        } else {
            ImGui::TextDisabled("%s", event_ > 0 ? tr("Before the command") : tr("Before the pass"));
        }
        drawPreviewImage(other_, "##other", w, h - ImGui::GetFrameHeightWithSpacing());
        ImGui::EndGroup();
    }
    previewKeys();
}

// The options of the preview: channels, mode, mips / layers / samples, range, exposure, export.
void FrameDebuggerView::drawViewOptions(const rhi::TextureDesc& desc) {
    render::TexturePreview::Params& pp = main_.params;
    ImGui::SetNextItemOpen(viewOptionsOpen_, ImGuiCond_Always);
    const bool wasOpen = viewOptionsOpen_;
    viewOptionsOpen_ = ImGui::CollapsingHeader(tr("View"));
    if (wasOpen != viewOptionsOpen_) saveViewSettings();
    if (!viewOptionsOpen_) return;
    const bool depth = rhi::isDepthFormat(desc.format);
    const char* channelNames[4] = {"R", "G", "B", "A"};
    for (int k = 0; k < 4; ++k) {
        if (k) ImGui::SameLine();
        if (ImGui::Checkbox(channelNames[k], &pp.channels[k])) main_.rangeDone = false;
    }
    ImGui::SameLine();
    const char* modes[] = {tr("Values"), tr("HDR color"), tr("Depth"), tr("Depth (reversed)"), tr("Normals (view)"), tr("Normals (world)"), tr("Motion vectors"),
                           tr("SH L1 (YCoCg)"), tr("Tile atlas"), tr("Mask"), tr("Integer ids")};
    int mode = static_cast<int>(pp.mode);
    ImGui::SetNextItemWidth(140);
    if (ImGui::Combo(tr("Mode"), &mode, modes, 11)) pp.mode = static_cast<rhi::VisualizeHint>(mode);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How the values are turned into colors (the texture's own hint chooses the default)."));
    ImGui::SameLine();
    ImGui::Checkbox("sRGB", &pp.srgb);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Encode for the screen (linear color data)."));
    const uint32_t mips = std::max(desc.mips, 1u);
    const uint32_t layers = desc.type == rhi::TextureType::Tex3D ? std::max(1u, desc.depth >> pp.mip) : std::max(desc.layers, 1u);
    if (mips > 1) {
        ImGui::SameLine();
        int mip = static_cast<int>(pp.mip);
        ImGui::SetNextItemWidth(110);
        if (ImGui::SliderInt(tr("Mip"), &mip, 0, static_cast<int>(mips) - 1)) {
            pp.mip = static_cast<uint32_t>(mip);
            main_.rangeDone = false;
        }
    }
    if (layers > 1) {
        ImGui::SameLine();
        int layer = static_cast<int>(pp.layer);
        ImGui::SetNextItemWidth(110);
        const char* what = desc.type == rhi::TextureType::Tex3D ? tr("Slice") : desc.type == rhi::TextureType::Cube ? tr("Face") : tr("Layer");
        if (ImGui::SliderInt(what, &layer, 0, static_cast<int>(layers) - 1)) {
            pp.layer = static_cast<uint32_t>(layer);
            main_.rangeDone = false;
        }
    }
    if (desc.samples > 1) {
        ImGui::SameLine();
        int sample = pp.sample == UINT32_MAX ? -1 : static_cast<int>(pp.sample);
        ImGui::SetNextItemWidth(110);
        if (ImGui::SliderInt(tr("Sample"), &sample, -1, static_cast<int>(desc.samples) - 1, sample < 0 ? tr("average") : "%d"))
            pp.sample = sample < 0 ? UINT32_MAX : static_cast<uint32_t>(sample);
    }
    ImGui::SetNextItemWidth(180);
    float range[2] = {pp.min, pp.max};
    if (ImGui::DragFloat2(tr("Range"), range, depth ? 0.0005f : 0.01f)) {
        pp.min = range[0];
        pp.max = range[1];
        main_.autoRange = false;
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Auto"), &main_.autoRange)) main_.rangeDone = false;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The range from the values of the shown mip and layer (read back in the background)."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::DragFloat(tr("Exposure"), &pp.exposure, 0.05f, -16.0f, 16.0f, "%.2f EV");
    if (pp.mode == rhi::VisualizeHint::TileAtlas) {
        ImGui::SameLine();
        int tile = static_cast<int>(pp.tileSize);
        ImGui::SetNextItemWidth(90);
        if (ImGui::DragInt(tr("Tile"), &tile, 1, 0, 4096)) pp.tileSize = static_cast<uint32_t>(std::max(tile, 0));
    }
    if (pp.mode == rhi::VisualizeHint::MotionVectors) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        ImGui::DragFloat(tr("Scale"), &pp.motionScale, 0.5f, 0.1f, 1000.0f);
    }
    ImGui::SameLine();
    if (ui::smallButton(tr("Fit"))) {
        zoom_ = 1.0f;
        center_ = ImVec2(0.5f, 0.5f);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The whole texture (F)"));
    ImGui::SameLine();
    if (ui::smallButton("1:1")) oneToOne_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("One texel per screen pixel (1)"));
    ImGui::SameLine();
    if (ui::smallButton("PNG")) exportPng(main_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("What the preview shows, as a PNG in Library/FrameDebugger"));
    ImGui::SameLine();
    if (ui::smallButton("EXR")) exportExr(main_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The values of the shown mip and layer (32-bit float) in Library/FrameDebugger"));
    if (!main_.histogram.empty()) {
        ImGui::PlotHistogram("##histogram", main_.histogram.data(), static_cast<int>(main_.histogram.size()), 0, nullptr, 0.0f, FLT_MAX, ImVec2(-FLT_MIN, 36));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("Histogram of {} .. {}", main_.histogramMin, main_.histogramMax).c_str());
    }
}

// The passes that wrote a resource, in frame order.
std::vector<uint32_t> FrameDebuggerView::writerPasses(uint32_t resource) const {
    std::vector<uint32_t> out;
    const CaptureGraph* g = graph();
    if (!g || resource >= g->resources.size()) return out;
    for (const auto& [pi, snap] : g->resources[resource].history)
        if (pi != UINT32_MAX && pi < g->passes.size() && (out.empty() || out.back() != pi)) out.push_back(pi);
    return out;
}

// The moments a texture was written, as a strip of chips (start of the frame, each pass that wrote it)
// and a slider through them: the frame like a film, for this texture.
void FrameDebuggerView::drawResourceHistory() {
    const CaptureGraph& g = *graph();
    if (main_.resource >= g.resources.size()) return;
    const CaptureResource& r = g.resources[main_.resource];
    const std::vector<uint32_t> writers = writerPasses(main_.resource);
    bool start = false;
    for (const auto& [pi, snap] : r.history) start |= pi == UINT32_MAX;
    if (writers.empty() && !start) return;
    // the slider: through the passes that wrote it (Ctrl+left / right, Home / End do the same)
    int at = -1;
    for (size_t k = 0; k < writers.size(); ++k)
        if (static_cast<int>(writers[k]) == pass_) at = static_cast<int>(k);
    if (writers.size() > 1) {
        int step = std::max(at, 0);
        ImGui::SetNextItemWidth(std::min(260.0f, ImGui::GetContentRegionAvail().x * 0.35f));
        if (ImGui::SliderInt("##film", &step, 0, static_cast<int>(writers.size()) - 1, trf("{} / {}", step + 1, writers.size()).c_str())) {
            selectEvent(writers[static_cast<size_t>(step)], UINT32_MAX);
            revealNode(selectedNode());
            if (moment_ == Moment::BeforePass || moment_ == Moment::StartOfFrame) moment_ = Moment::AfterPass;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Through the passes that wrote this texture (Ctrl+Left / Ctrl+Right, Home / End)"));
        ImGui::SameLine();
    }
    ImGui::BeginChild("history", ImVec2(0, ImGui::GetFrameHeight() + ImGui::GetStyle().ScrollbarSize + 2), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    if (start) {
        if (ui::smallButton(tr("Start"))) {
            moment_ = Moment::StartOfFrame;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("As the frame found it"));
        ImGui::SameLine();
    }
    for (size_t k = 0; k < writers.size(); ++k) {
        const uint32_t pi = writers[k];
        const uint32_t node = tree_.findPass(static_cast<uint32_t>(graph_), pi);
        const std::string name = node < tree_.size() ? tree_.node(node).name : g.passes[pi].name;
        ImGui::PushID(static_cast<int>(k));
        const bool current = static_cast<int>(pi) == pass_;
        if (current) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ui::smallButton(name.c_str())) {
            selectEvent(pi, UINT32_MAX);
            revealNode(selectedNode());
            if (moment_ != Moment::AfterEvent) moment_ = Moment::AfterPass;
        }
        if (current) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", (node < tree_.size() ? tree_.path(node) : name).c_str());
        ImGui::PopID();
        ImGui::SameLine();
    }
    ImGui::NewLine();
    ImGui::EndChild();
}

// Keys over the preview: channels, fit, 1:1; the frame like a film (left / right: the commands of the
// tree, ctrl: the passes that wrote the texture, Home / End).
void FrameDebuggerView::previewKeys() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) return;
    if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) return;
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) main_.params.channels[0] = !main_.params.channels[0], main_.rangeDone = false;
    if (ImGui::IsKeyPressed(ImGuiKey_G, false)) main_.params.channels[1] = !main_.params.channels[1], main_.rangeDone = false;
    if (ImGui::IsKeyPressed(ImGuiKey_B, false)) main_.params.channels[2] = !main_.params.channels[2], main_.rangeDone = false;
    if (ImGui::IsKeyPressed(ImGuiKey_A, false)) main_.params.channels[3] = !main_.params.channels[3], main_.rangeDone = false;
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        zoom_ = 1.0f;
        center_ = ImVec2(0.5f, 0.5f);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_1, false) && !ImGui::GetIO().KeyCtrl) oneToOne_ = true;
    // the film
    const bool ctrl = ImGui::GetIO().KeyCtrl;
    const std::vector<uint32_t> writers = main_.resource != UINT32_MAX ? writerPasses(main_.resource) : std::vector<uint32_t>{};
    auto goPass = [&](uint32_t pi) {
        selectEvent(pi, UINT32_MAX);
        revealNode(selectedNode());
    };
    if (ctrl && !writers.empty()) {
        int at = -1;
        for (size_t k = 0; k < writers.size(); ++k)
            if (static_cast<int>(writers[k]) <= pass_) at = static_cast<int>(k);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) goPass(writers[static_cast<size_t>(std::min(at + 1, static_cast<int>(writers.size()) - 1))]);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && at > 0) goPass(writers[static_cast<size_t>(at - 1)]);
    } else if (!ctrl) {
        // the previous / next command shown in the tree
        const uint32_t sel = selectedNode();
        int row = -1;
        for (size_t r = 0; r < rows_.size(); ++r)
            if (rows_[r] == sel) row = static_cast<int>(r);
        auto step = [&](int dir) {
            for (int r = row + dir; r >= 0 && r < static_cast<int>(rows_.size()); r += dir)
                if (tree_.node(rows_[static_cast<size_t>(r)]).kind == render::CaptureTreeNode::Kind::Event) {
                    selectNode(rows_[static_cast<size_t>(r)], true);
                    scrollToSelection_ = true;
                    return;
                }
        };
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step(1);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step(-1);
    }
    if (!writers.empty() && ImGui::IsKeyPressed(ImGuiKey_Home, false)) goPass(writers.front());
    if (!writers.empty() && ImGui::IsKeyPressed(ImGuiKey_End, false)) goPass(writers.back());
}

// A tooltip for a texture's name: size, format, a small picture of it at the current moment.
void FrameDebuggerView::resourceTooltip(uint32_t resource) {
    const CaptureGraph* g = graph();
    if (!g || resource >= g->resources.size()) return;
    const CaptureResource& r = g->resources[resource];
    uint32_t snap = pass() ? capture_->snapshotAfter(*g, resource, static_cast<uint32_t>(pass_)) : UINT32_MAX;
    if (snap == UINT32_MAX && !r.history.empty()) snap = r.history.back().second;
    if (!r.buffer && snap < capture_->snapshots.size() && capture_->snapshots[snap].texture) hoverWanted_ = snap;
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(resourceLabel(resource).c_str());
    ImGui::TextDisabled("%s", (!r.declared ? tr("external") : r.imported ? tr("imported") : tr("transient")));
    if (hoverUi_ && hoverRecorded_ == snap && snap == hoverWanted_) {
        const float w = static_cast<float>(hoverPreview_.outputWidth()), h = static_cast<float>(hoverPreview_.outputHeight());
        if (w > 0 && h > 0) ImGui::Image(ImTextureRef(static_cast<ImTextureID>(hoverUi_)), ImVec2(w, h));
    }
    ImGui::EndTooltip();
}

void FrameDebuggerView::drawPreviewImage(Preview& p, const char* id, float width, float height) {
    ImGui::BeginChild(id, ImVec2(width, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const uint32_t tw = p.preview.outputWidth(), th = p.preview.outputHeight();
    if (!p.uiTexture || !tw || !th) {
        ImGui::TextDisabled("%s", shaderFailed_ ? tr("The preview shader is missing (rebuild the engine).") : tr("(preparing)"));
        ImGui::EndChild();
        return;
    }
    const ImVec2 area = ImGui::GetContentRegionAvail();
    const float aspect = static_cast<float>(tw) / static_cast<float>(th);
    ImVec2 size = area;
    if (size.x / size.y > aspect) size.x = size.y * aspect;
    else size.y = size.x / aspect;
    // 1:1 (button, key 1): one texel of the shown mip per screen pixel, around the center
    if (oneToOne_ && &p == &main_) {
        zoom_ = std::clamp(static_cast<float>(tw) / std::max(size.x, 1.0f), 1.0f, 256.0f);
        oneToOne_ = false;
    }
    const float half = 0.5f / zoom_;
    const ImVec2 uv0(center_.x - half, center_.y - half), uv1(center_.x + half, center_.y + half);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    // a checkerboard under the image when alpha is shown (transparent parts stay visible)
    if (p.params.channels[3]) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cell = 8.0f;
        const ImU32 a = ImGui::GetColorU32(ImGuiCol_FrameBg), b = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
        for (float y = 0; y < size.y; y += cell)
            for (float x = 0; x < size.x; x += cell) {
                const bool odd = (static_cast<int>(x / cell) + static_cast<int>(y / cell)) & 1;
                dl->AddRectFilled(ImVec2(pos.x + x, pos.y + y), ImVec2(pos.x + std::min(x + cell, size.x), pos.y + std::min(y + cell, size.y)), odd ? a : b);
            }
    }
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(p.uiTexture)), size, uv0, uv1);
    // a moment after a "Show": a frame around the picture
    if (static_cast<float>(ImGui::GetTime()) < highlightUntil_)
        ImGui::GetWindowDrawList()->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), ImGui::GetColorU32(ImGuiCol_NavCursor), 0.0f, 3.0f);
    const bool hovered = ImGui::IsItemHovered();
    // texel grid when zoomed in far enough
    const uint32_t mipW = p.preview.outputWidth(), mipH = p.preview.outputHeight();
    const float texelPx = size.x / (static_cast<float>(mipW) / zoom_);
    if (texelPx >= 8.0f) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float x0 = uv0.x * static_cast<float>(mipW), y0 = uv0.y * static_cast<float>(mipH);
        for (float x = std::ceil(x0); x < uv1.x * static_cast<float>(mipW); x += 1.0f) {
            const float sx = pos.x + (x - x0) * texelPx;
            dl->AddLine(ImVec2(sx, pos.y), ImVec2(sx, pos.y + size.y), ImGui::GetColorU32(ImGuiCol_Border));
        }
        for (float y = std::ceil(y0); y < uv1.y * static_cast<float>(mipH); y += 1.0f) {
            const float sy = pos.y + (y - y0) * texelPx;
            dl->AddLine(ImVec2(pos.x, sy), ImVec2(pos.x + size.x, sy), ImGui::GetColorU32(ImGuiCol_Border));
        }
    }
    if (hovered && &p == &main_) {
        const ImVec2 mouse = ImGui::GetMousePos();
        const float u = uv0.x + (mouse.x - pos.x) / size.x * (uv1.x - uv0.x);
        const float v = uv0.y + (mouse.y - pos.y) / size.y * (uv1.y - uv0.y);
        // texel of the source mip (the preview output has the mip's size, up to 2048)
        rhi::TextureDesc desc;
        rhi::Texture tex = p.live;
        if (!tex && p.snapshot < capture_->snapshots.size()) tex = capture_->snapshots[p.snapshot].texture;
        if (auto info = context_.renderer().device().debug().texture(tex)) desc = info->desc;
        const uint32_t sw = std::max(1u, desc.width >> p.params.mip), sh = std::max(1u, desc.height >> p.params.mip);
        hoverX_ = std::clamp(static_cast<int>(u * static_cast<float>(sw)), 0, static_cast<int>(sw) - 1);
        hoverY_ = std::clamp(static_cast<int>(v * static_cast<float>(sh)), 0, static_cast<int>(sh) - 1);
        p.params.probeX = hoverX_;
        p.params.probeY = hoverY_;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            historyX_ = hoverX_;
            historyY_ = hoverY_;
            historyResource_ = p.resource;
        }
    }
    if (hovered) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
            const ImVec2 mouse = ImGui::GetMousePos();
            const ImVec2 target(uv0.x + (mouse.x - pos.x) / size.x * (uv1.x - uv0.x), uv0.y + (mouse.y - pos.y) / size.y * (uv1.y - uv0.y));
            const float old = zoom_;
            zoom_ = std::clamp(zoom_ * (wheel > 0 ? 1.25f : 0.8f), 1.0f, 256.0f);
            center_.x = target.x + (center_.x - target.x) * old / zoom_;
            center_.y = target.y + (center_.y - target.y) * old / zoom_;
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
            const ImVec2 d = ImGui::GetIO().MouseDelta;
            center_.x -= d.x / size.x / zoom_;
            center_.y -= d.y / size.y / zoom_;
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            zoom_ = 1.0f;
            center_ = ImVec2(0.5f, 0.5f);
        }
    }
    ImGui::EndChild();
}

void FrameDebuggerView::drawPassTab() {
    const CapturePass& p = *pass();
    ImGui::Text("%s", p.name.c_str());
    ImGui::SameLine();
    ImGui::TextColored(passColor(p.type), "%s", passTypeName(p.type));
    if (p.gpuMs >= 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", trf("GPU {:.3f} ms (a frame before the capture)", p.gpuMs).c_str());
    }
    uint32_t draws = 0, dispatches = 0, copies = 0, native = 0;
    for (const CaptureEvent& e : p.events) {
        draws += e.kind == CaptureEventKind::Draw;
        dispatches += e.kind == CaptureEventKind::Dispatch;
        copies += e.kind == CaptureEventKind::Copy || e.kind == CaptureEventKind::Clear;
        native += e.kind == CaptureEventKind::Native;
    }
    ImGui::TextDisabled("%s", trf("{} commands: {} draws, {} dispatches, {} copies / clears, {} render passes, {} barriers by the graph", p.events.size(),
                                  draws, dispatches, copies, p.renderPasses.size(), p.barriers)
                                 .c_str());
    if (native) ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", tr("Native commands (Vulkan): their contents are not visible; the textures the pass declared are."));
    if (ImGui::BeginTable("uses", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn(tr("Resource"));
        ImGui::TableSetupColumn(tr("Use"), ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn(tr("Declared"), ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableHeadersRow();
        auto row = [&](uint32_t r, const char* use, bool declared) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(r));
            ImGui::Selectable(resourceLabel(r).c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
            if (ImGui::IsItemHovered()) {
                resourceTooltip(r);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) showTexture(r, Moment::AfterPass);
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(use);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(declared ? tr("yes") : tr("no"));
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(r));
            if (ui::smallButton(tr("Show"))) showTexture(r, Moment::AfterPass);
            ImGui::PopID();
        };
        for (const render::RGResourceUse& u : p.uses) row(u.resource, usageName(u.usage), true);
        for (uint32_t r : p.written) {
            bool declared = false;
            for (const render::RGResourceUse& u : p.uses) declared |= u.resource == r;
            if (!declared) row(r, tr("written (found in commands)"), false);
        }
        ImGui::EndTable();
    }
}

void FrameDebuggerView::drawResourcesTab() {
    const CaptureGraph& g = *graph();
    uint64_t transient = 0;
    for (const CaptureResource& r : g.resources)
        if (!r.imported && r.declared) transient += r.size;
    ImGui::TextDisabled("%s", trf("{} resources; transient {} (aliasing saves {} in a normal frame)", g.resources.size(), bytesText(transient),
                                  bytesText(g.aliasedBytes))
                                 .c_str());
    if (!ImGui::BeginTable("resources", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
                                               ImGuiTableFlags_Sortable))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Name"));
    ImGui::TableSetupColumn(tr("Kind"), ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn(tr("Size"), ImGuiTableColumnFlags_WidthFixed, 150);
    ImGui::TableSetupColumn(tr("Memory"), ImGuiTableColumnFlags_WidthFixed, 70);
    ImGui::TableSetupColumn(tr("Lifetime"), ImGuiTableColumnFlags_WidthFixed, 150);
    ImGui::TableSetupColumn(tr("Readers"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Writers"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableHeadersRow();
    // a pass name as a link: selects the pass (and keeps the texture shown)
    auto passLink = [&](uint32_t pi, bool& first) {
        if (!first) {
            ImGui::SameLine(0, 0);
            ImGui::TextUnformatted(", ");
            ImGui::SameLine(0, 0);
        }
        first = false;
        const uint32_t node = tree_.findPass(static_cast<uint32_t>(graph_), pi);
        const std::string name = node < tree_.size() ? tree_.node(node).name : g.passes[pi].name;
        ImGui::PushID(static_cast<int>(pi));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        ImGui::TextUnformatted(name.c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s", (node < tree_.size() ? tree_.path(node) : name).c_str());
        }
        if (ImGui::IsItemClicked()) {
            selectEvent(pi, UINT32_MAX);
            revealNode(selectedNode());
        }
        ImGui::PopID();
    };
    for (uint32_t i = 0; i < g.resources.size(); ++i) {
        const CaptureResource& r = g.resources[i];
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushID(static_cast<int>(i));
        // the name: hover for a picture, double click = Show
        ImGui::Selectable(r.name.c_str(), main_.resource == i && !r.buffer, ImGuiSelectableFlags_AllowDoubleClick);
        if (ImGui::IsItemHovered()) {
            resourceTooltip(i);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) showTexture(i, Moment::AfterPass);
        }
        ImGui::PopID();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(!r.declared ? tr("external") : r.imported ? tr("imported") : tr("transient"));
        if (r.pooled >= 0 && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("Shares pooled image {} with other textures in a normal frame", r.pooled).c_str());
        ImGui::TableNextColumn();
        if (r.buffer) ImGui::TextUnformatted(tr("buffer"));
        else
            ImGui::Text("%ux%u%s %s", r.desc.width, r.desc.height, r.desc.layers > 1 ? std::format("x{}", r.desc.layers).c_str() : "", captureFormatName(r.desc.format));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(bytesText(r.size).c_str());
        ImGui::TableNextColumn();
        if (r.firstPass != UINT32_MAX && r.firstPass < g.passes.size())
            ImGui::Text("%s .. %s", g.passes[r.firstPass].name.c_str(), g.passes[std::min<size_t>(r.lastPass, g.passes.size() - 1)].name.c_str());
        std::vector<uint32_t> readers, writers;
        for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
            const CapturePass& p = g.passes[pi];
            bool reads = false, writes = std::find(p.written.begin(), p.written.end(), i) != p.written.end();
            for (const render::RGResourceUse& u : p.uses)
                if (u.resource == i) (u.write ? writes : reads) = true;
            if (reads) readers.push_back(pi);
            if (writes) writers.push_back(pi);
        }
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextColumn();
        ImGui::PushID("r");
        bool first = true;
        for (uint32_t pi : readers) passLink(pi, first);
        ImGui::PopID();
        ImGui::TableNextColumn();
        ImGui::PushID("w");
        first = true;
        for (uint32_t pi : writers) passLink(pi, first);
        ImGui::PopID();
        ImGui::TableNextColumn();
        if (ui::smallButton(tr("Show"))) showTexture(i, Moment::AfterPass);
        ImGui::SameLine();
        if (ui::smallButton(tr("Filter"))) {
            filterResource_ = i;
            filterDirty_ = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The tree shows only the passes that use it"));
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void FrameDebuggerView::drawPixelHistory() {
    ImGui::TextWrapped("%s", tr("Click a pixel of the texture preview, then list what wrote it."));
    const CaptureGraph& g = *graph();
    if (historyX_ < 0 || historyResource_ >= g.resources.size()) return;
    ImGui::Text("%s", trf("{} at {}, {}", resourceLabel(historyResource_), historyX_, historyY_).c_str());
    if (!capture_->device().caps().frameCaptureReplay) {
        ImGui::TextDisabled("%s", tr("Pixel history replays the frame's commands: this device cannot (WebGPU)."));
        return;
    }
    if (historyJob_) {
        // in the background: one replay at a time, results as they come
        const float progress = historyJob_->progress();
        ImGui::ProgressBar(progress, ImVec2(220, 0), trf("{} / {}", historyJob_->completed(), historyJob_->total()).c_str());
        ImGui::SameLine();
        if (ui::button(tr("Cancel"))) historyJob_->cancel();
    } else {
        if (ui::button(tr("List what wrote it"))) {
            history_.clear();
            historyJob_ = std::make_unique<render::PixelHistoryJob>(*capture_, static_cast<uint32_t>(graph_), historyResource_, static_cast<uint32_t>(historyX_),
                                                                     static_cast<uint32_t>(historyY_), main_.params.layer);
            rhi::diagnostics::setToolAction(std::format("Frame Debugger: pixel history of '{}' at {}, {}", g.resources[historyResource_].name, historyX_, historyY_));
            replayBeforePending_ = false;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", tr("(replays every command that renders into the texture, up to 256, in the background)"));
    }
    if (history_.empty() || !ImGui::BeginTable("history", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Pass"), ImGuiTableColumnFlags_WidthFixed, 140);
    ImGui::TableSetupColumn(tr("Command"));
    ImGui::TableSetupColumn(tr("Value after it"), ImGuiTableColumnFlags_WidthFixed, 260);
    ImGui::TableSetupColumn(tr("Note"));
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < history_.size(); ++i) {
        const render::PixelHistoryEntry& h = history_[i];
        const bool known = h.pass < g.passes.size() && h.event < g.passes[h.pass].events.size();
        ImGui::TableNextRow();
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextColumn();
        const char* passName = known ? g.passes[h.pass].name.c_str() : h.event == UINT32_MAX ? tr("(start)") : "";
        if (ImGui::Selectable(passName, false, ImGuiSelectableFlags_SpanAllColumns) && known) {
            selectEvent(h.pass, h.event);
            scrollToSelection_ = true;
        }
        ImGui::TableNextColumn();
        if (known) ImGui::TextUnformatted(eventText(g.passes[h.pass], h.event).c_str());
        ImGui::TableNextColumn();
        ImGui::TextColored(h.changed ? ui::colorVec(ui::Role::Good) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%.5g %.5g %.5g %.5g", h.value[0], h.value[1],
                           h.value[2], h.value[3]);
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", h.note.c_str());
        ImGui::PopID();
    }
    ImGui::EndTable();
}

}  // namespace me::editor
