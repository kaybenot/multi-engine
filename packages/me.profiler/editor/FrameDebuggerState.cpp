// Frame Debugger: the GPU state of a command (pipeline, shaders, bindings with reflected names,
// push constants and uniform blocks field by field, fixed-function state, targets) and buffers
// (a reflected layout or raw values). Everything from the capture: no knowledge of any pass.
#include <algorithm>
#include <cstring>
#include <format>

#include "FrameDebuggerView.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

using render::CaptureEvent;
using render::CaptureEventKind;
using render::CaptureGraph;
using render::CapturePass;
using render::CaptureState;

namespace {

const char* topologyName(rhi::Topology t) {
    static const char* n[] = {"points", "lines", "line strip", "triangles", "triangle strip"};
    return n[static_cast<int>(t)];
}
const char* compareName(rhi::CompareOp c) {
    static const char* n[] = {"never", "less", "equal", "less or equal", "greater", "not equal", "greater or equal", "always"};
    return n[static_cast<int>(c)];
}
const char* cullName(rhi::CullMode c) { return c == rhi::CullMode::None ? "none" : c == rhi::CullMode::Front ? "front" : "back"; }
const char* factorName(rhi::BlendFactor f) {
    static const char* n[] = {"0", "1", "src", "1-src", "dst", "1-dst", "srcA", "1-srcA", "dstA", "1-dstA"};
    return n[static_cast<int>(f)];
}
const char* opName(rhi::BlendOp o) {
    switch (o) {
        case rhi::BlendOp::Add: return "+";
        case rhi::BlendOp::Subtract: return "-";
        case rhi::BlendOp::ReverseSubtract: return "rev-";
        case rhi::BlendOp::Min: return "min";
        case rhi::BlendOp::Max: return "max";
    }
    return "?";
}
const char* resourceTypeName(rhi::ResourceType t) {
    switch (t) {
        case rhi::ResourceType::Sampler: return "sampler";
        case rhi::ResourceType::CombinedTextureSampler: return "texture + sampler";
        case rhi::ResourceType::SampledTexture: return "texture";
        case rhi::ResourceType::StorageTexture: return "storage texture";
        case rhi::ResourceType::UniformBuffer: return "uniform buffer";
        case rhi::ResourceType::StorageBuffer: return "storage buffer";
        case rhi::ResourceType::UniformBufferDynamic: return "uniform buffer (dynamic)";
        case rhi::ResourceType::StorageBufferDynamic: return "storage buffer (dynamic)";
        case rhi::ResourceType::AccelerationStructure: return "acceleration structure";
    }
    return "?";
}
const char* loadName(rhi::LoadOp l) { return l == rhi::LoadOp::Load ? "load" : l == rhi::LoadOp::Clear ? "clear" : "don't care"; }
const char* storeName(rhi::StoreOp s) { return s == rhi::StoreOp::Store ? "store" : s == rhi::StoreOp::DontCare ? "don't care" : "none"; }

// fields of a reflected block, recursively, with values read from `data` (the block's bytes)
void fieldRows(const rhi::ReflectedField& f, std::span<const uint8_t> data, uint32_t base, int depth) {
    for (const rhi::ReflectedField& m : f.members) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Indent(static_cast<float>(depth) * 12.0f);
        ImGui::TextUnformatted(m.name.c_str());
        ImGui::Unindent(static_cast<float>(depth) * 12.0f);
        ImGui::TableNextColumn();
        ImGui::Text("%u", base + m.offset);
        ImGui::TableNextColumn();
        rhi::ReflectedField shifted = m;
        shifted.offset = base + m.offset;
        ImGui::TextWrapped("%s", rhi::formatField(shifted, data).c_str());
        if (!m.members.empty() && m.arrayCount == 0 && depth < 6) fieldRows(m, data, base + m.offset, depth + 1);
    }
}

}  // namespace

void FrameDebuggerView::drawPipelineTab() {
    const CapturePass& p = *pass();
    if (event_ < 0) {
        ImGui::TextDisabled("%s", tr("Select a command of the pass."));
        return;
    }
    const uint32_t ev = static_cast<uint32_t>(event_);
    if (ev >= p.events.size()) return;
    const CaptureEvent& e = p.events[ev];
    const CaptureState s = stateAt(static_cast<uint32_t>(graph_), static_cast<uint32_t>(pass_), ev);
    const bool compute = e.kind == CaptureEventKind::Dispatch;
    const rhi::Pipeline pipe = compute ? s.computePipeline : s.graphicsPipeline;
    const uint8_t* d = capture_->commandData(p, e);
    // everything shown is also collected as text ("Copy as text")
    std::string clip;
    auto put = [&](const std::string& text, bool disabled = false) {
        if (disabled) ImGui::TextDisabled("%s", text.c_str());
        else ImGui::TextUnformatted(text.c_str());
        clip += text + "\n";
    };
    auto section = [&](const char* title) {
        clip += std::string("\n[") + title + "]\n";
        return ImGui::CollapsingHeader(title, ImGuiTreeNodeFlags_DefaultOpen);
    };
    const bool copy = ui::smallButton(tr("Copy as text"));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The whole state of this command to the clipboard (for a bug report, a diff, an AI assistant)"));
    clip += tree_.path(selectedNode()) + "\n";

    // ---- the command
    using rhi::cmd::Op;
    switch (e.op) {
        case Op::Draw: {
            const auto c = rhi::readCmd<rhi::cmd::Draw>(d);
            put(trf("Draw: vertices {}, instances {}, first vertex {}, first instance {}", c.vertexCount, c.instanceCount, c.firstVertex, c.firstInstance));
            break;
        }
        case Op::DrawIndexed: {
            const auto c = rhi::readCmd<rhi::cmd::DrawIndexed>(d);
            put(trf("DrawIndexed: indices {}, instances {}, first index {}, vertex offset {}, first instance {}", c.indexCount, c.instanceCount, c.firstIndex,
                    c.vertexOffset, c.firstInstance));
            break;
        }
        case Op::DrawIndirect:
        case Op::DrawIndexedIndirect: {
            const auto c = rhi::readCmd<rhi::cmd::DrawIndirect>(d);
            put(trf("Indirect: {} at {}, {} draws, stride {}", capture_->bufferName(c.buffer), c.offset, c.drawCount, c.stride));
            break;
        }
        case Op::DrawIndexedIndirectCount: {
            const auto c = rhi::readCmd<rhi::cmd::DrawIndirectCount>(d);
            put(trf("Indirect: {} at {}, {} draws, stride {}", capture_->bufferName(c.buffer), c.offset, "<= " + std::to_string(c.maxDraws), c.stride));
            break;
        }
        case Op::Dispatch: {
            const auto c = rhi::readCmd<rhi::cmd::Dispatch>(d);
            put(trf("Dispatch: {} x {} x {} groups", c.x, c.y, c.z));
            break;
        }
        case Op::DispatchIndirect: {
            const auto c = rhi::readCmd<rhi::cmd::DispatchIndirect>(d);
            put(trf("DispatchIndirect: {} at {}", capture_->bufferName(c.buffer), c.offset));
            break;
        }
        default: put(eventText(p, ev, s)); break;
    }
    if (s.tag != UINT32_MAX && s.tag < p.events.size()) {
        const uint8_t* td = capture_->commandData(p, p.events[s.tag]);
        const auto tag = rhi::readCmd<rhi::cmd::ObjectTag>(td);
        const uint32_t* ents = rhi::cmd::tagEntities(td);
        std::string text = rhi::cmd::tagText(td, tag);
        if (tag.mesh) text += std::format("  {}: {}", tr("mesh"), assetName(tag.mesh));
        if (tag.material) text += std::format("  {}: {}", tr("material"), assetName(tag.material));
        put(text, true);
        if (tag.entityCount) {
            ImGui::SameLine();
            if (ui::smallButton(trf("Select {} entities", tag.entityCount).c_str()))
                context_.selectEntities(std::vector<EntityId>(ents, ents + tag.entityCount));
        }
        if (tag.material) {
            ImGui::SameLine();
            if (ui::smallButton(tr("Open material")))
                if (const AssetInfo* a = context_.assets().find(tag.material)) context_.openFile(a->path);
        }
    }
    auto finish = [&] {
        if (copy) ImGui::SetClipboardText(clip.c_str());
    };
    if (!pipe && (e.kind == CaptureEventKind::Draw || e.kind == CaptureEventKind::Dispatch)) {
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", tr("No pipeline bound."));
        clip += std::string(tr("No pipeline bound.")) + "\n";
        finish();
        return;
    }
    const auto pit = capture_->pipelines.find(pipe.value);
    if (pit == capture_->pipelines.end()) {
        if (e.kind == CaptureEventKind::Draw || e.kind == CaptureEventKind::Dispatch) put(tr("(pipeline not recorded)"), true);
        finish();
        return;
    }
    const rhi::PipelineInfo& info = pit->second;
    const bool pipelineAlive = capture_->device().debug().alive(rhi::ObjectType::Pipeline, pipe.value, info.serial);

    // ---- pipeline and shaders
    if (section(tr("Pipeline"))) {
        put(info.name + (pipelineAlive ? "" : std::string("  ") + tr("(destroyed since the capture)")));
        ImGui::SameLine();
        ImGui::TextDisabled("%s", info.createdAt.c_str());
        // made in the captured frame on its thread: the frame paid for compiling it (docs/design/pipeline-cache.md)
        if (info.createdFrame == capture_->frameNumber && info.compileMs >= 0.0) {
            const std::string text = trf("Created in this frame ({:.1f} ms): a stutter the shader warm-up should prevent", info.compileMs);
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", text.c_str());
            clip += text + "\n";
        } else if (info.compileMs >= 0.0) {
            ImGui::TextDisabled("%s", trf("Created in frame {} ({:.1f} ms, {}), key {:016x}", info.createdFrame, info.compileMs,
                                          rhi::pipelinePhaseName(info.phase), info.key).c_str());
        } else {
            ImGui::TextDisabled("%s", trf("Compiled in the background (frame {}), key {:016x}", info.createdFrame, info.key).c_str());
        }
        if (info.asset) {
            ImGui::SameLine();
            if (ui::smallButton(trf("Open {}", assetName(info.asset)).c_str()))
                if (const AssetInfo* a = context_.assets().find(info.asset)) context_.openFile(a->path);
        }
        auto shaderLine = [&](const char* stage, const rhi::ShaderInfo& sh, const std::string& entry) {
            if (sh.name.empty() && entry.empty()) return;
            const std::string text = std::format("{}: {} ({})", stage, sh.name, entry);
            ImGui::BulletText("%s", text.c_str());
            clip += "  " + text + "\n";
            // engine shaders: <file>.<entry> -> shaders/<file>.slang of the engine's packages
            const size_t dot = sh.name.find('.');
            if (!info.asset && dot != std::string::npos) {
                const std::string file = sh.name.substr(0, dot) + ".slang";
                for (const char* pkg : {"me.render.universal", "me.terrain", "me.water", "me.vfx", "me.ui"}) {
                    const std::filesystem::path path = context_.engineDir() / "packages" / pkg / "shaders" / file;
                    std::error_code ec;
                    if (std::filesystem::exists(path, ec)) {
                        ImGui::SameLine();
                        ImGui::PushID(stage);
                        if (ui::smallButton(tr("Open source"))) context_.openFile(path);
                        ImGui::PopID();
                        break;
                    }
                }
            }
        };
        if (info.point == rhi::BindPoint::Compute) shaderLine(tr("compute"), info.computeShader, info.computeEntry);
        else {
            shaderLine(tr("vertex"), info.vertexShader, info.vertexEntry);
            shaderLine(tr("fragment"), info.fragmentShader, info.fragmentEntry);
        }
    }

    // ---- bindings: per set and slot, names from reflection, what is bound
    const CaptureState::BoundSet* sets = compute ? s.computeSets : s.graphicsSets;
    auto reflected = [&](uint32_t set, uint32_t binding) -> const rhi::ReflectedBinding* {
        for (const rhi::ShaderInfo* sh : {&info.vertexShader, &info.fragmentShader, &info.computeShader})
            for (const rhi::ReflectedBinding& b : sh->reflection.bindings)
                if (b.set == set && b.binding == binding) return &b;
        return nullptr;
    };
    if (section(tr("Resources")) && ImGui::BeginTable("bindings", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn(tr("Set.slot"), ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn(tr("Name"));
        ImGui::TableSetupColumn(tr("Type"), ImGuiTableColumnFlags_WidthFixed, 140);
        ImGui::TableSetupColumn(tr("Bound"));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 50);
        ImGui::TableHeadersRow();
        for (uint32_t set = 0; set < 8; ++set) {
            if (!sets[set].set) continue;
            const auto si = capture_->sets.find(sets[set].set.value);
            if (si == capture_->sets.end()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%u", set);
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", tr("(contents not recorded)"));
                clip += std::format("  {}: {}\n", set, tr("(contents not recorded)"));
                continue;
            }
            if (si->second.tableSize) {  // the textures of every material: which ones a draw reads is up to its pixels
                const auto used = std::count_if(si->second.writes.begin(), si->second.writes.end(), [](const auto& w) { return static_cast<bool>(w.view); });
                const std::string text = trf("{} textures (table)", used);
                const rhi::ReflectedBinding* rb = reflected(set, 0);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%u.0", set);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(rb ? rb->name.c_str() : "");
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(tr(resourceTypeName(rhi::ResourceType::CombinedTextureSampler)));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(text.c_str());
                clip += std::format("  {}.0 {}\n", set, text);
                continue;
            }
            uint32_t dynamicIndex = 0;
            std::vector<rhi::ResourceWrite> writes = si->second.writes;
            std::sort(writes.begin(), writes.end(), [](const auto& a, const auto& b) { return a.binding != b.binding ? a.binding < b.binding : a.arrayElement < b.arrayElement; });
            for (const rhi::ResourceWrite& w : writes) {
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(set * 1000 + w.binding * 16 + w.arrayElement));
                ImGui::TableNextColumn();
                ImGui::Text("%u.%u", set, w.binding);
                ImGui::TableNextColumn();
                const rhi::ReflectedBinding* rb = reflected(set, w.binding);
                ImGui::TextUnformatted(rb ? rb->name.c_str() : "");
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(tr(resourceTypeName(w.type)));
                ImGui::TableNextColumn();
                const bool dynamic = w.type == rhi::ResourceType::UniformBufferDynamic || w.type == rhi::ResourceType::StorageBufferDynamic;
                uint64_t offset = w.offset;
                if (dynamic && dynamicIndex < sets[set].offsets.size()) offset += sets[set].offsets[dynamicIndex++];
                std::string bound;
                if (w.buffer) {
                    bound = std::format("{} @ {}{}", capture_->bufferName(w.buffer), offset, w.range != UINT64_MAX ? std::format(" ({} B)", w.range) : std::string());
                    ImGui::TextUnformatted(bound.c_str());
                    // uniform blocks: their fields with the values this frame wrote (Upload memory)
                    if (rb && !rb->block.members.empty() && w.type != rhi::ResourceType::StorageBuffer && w.type != rhi::ResourceType::StorageBufferDynamic) {
                        auto up = capture_->uploads.find(w.buffer.value);
                        if (up != capture_->uploads.end() && offset < up->second.size() &&
                            ImGui::TreeNodeEx("fields", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", tr("Fields"))) {
                            const std::span<const uint8_t> data(up->second.data() + offset, up->second.size() - offset);
                            if (ImGui::BeginTable("block", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
                                fieldRows(rb->block, data, 0, 0);
                                ImGui::EndTable();
                            }
                            ImGui::TreePop();
                        }
                    }
                    ImGui::TableNextColumn();
                    if (ui::smallButton(tr("Show"))) showBuffer(capture_->findBuffer(*graph(), w.buffer), w.buffer, offset);
                } else if (w.view) {
                    auto vi = capture_->views.find(w.view.value);
                    const rhi::Texture tex = vi != capture_->views.end() ? vi->second.texture : rhi::Texture{};
                    const uint32_t r = tex ? capture_->findTexture(*graph(), tex) : UINT32_MAX;
                    bound = capture_->textureName(tex);
                    if (r == UINT32_MAX && tex && !capture_->textureAlive(tex)) bound += std::string("  ") + tr("(destroyed since the capture)");
                    ImGui::TextUnformatted(bound.c_str());
                    if (r != UINT32_MAX && ImGui::IsItemHovered()) resourceTooltip(r);
                    ImGui::TableNextColumn();
                    if (tex && ui::smallButton(tr("Show"))) {
                        if (r != UINT32_MAX) showTexture(r, Moment::BeforePass);  // what the command reads: as the pass found it
                        else if (capture_->textureAlive(tex)) showLiveTexture(tex);
                    }
                } else if (w.sampler) {
                    bound = tr("sampler");
                    ImGui::TextDisabled("%s", bound.c_str());
                }
                clip += std::format("  {}.{} {} ({}): {}\n", set, w.binding, rb ? rb->name : std::string(), resourceTypeName(w.type), bound);
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }

    // ---- push constants
    const rhi::ShaderInfo* withPush = nullptr;
    for (const rhi::ShaderInfo* sh : {&info.vertexShader, &info.fragmentShader, &info.computeShader})
        if (sh->reflection.hasPushConstants) withPush = sh;
    if (!s.pushConstants.empty() && section(tr("Push constants"))) {
        if (withPush && ImGui::BeginTable("push", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
            fieldRows(withPush->reflection.pushConstants, s.pushConstants, 0, 0);
            ImGui::EndTable();
            for (const rhi::ReflectedField& f : withPush->reflection.pushConstants.members)
                clip += std::format("  {} = {}\n", f.name, rhi::formatField(f, s.pushConstants));
        } else {
            showBufferBytes(s.pushConstants, 0, nullptr);
        }
    }

    if (!compute) {
        // ---- fixed-function state
        const rhi::GraphicsState& g = info.graphics;
        if (section(tr("Rasterizer, depth, blending"))) {
            put(trf("topology {}, cull {}, front {}, {}{}", tr(topologyName(g.topology)), tr(cullName(g.cull)),
                    g.frontFace == rhi::FrontFace::Clockwise ? tr("clockwise") : tr("counter-clockwise"), g.polygonMode == rhi::PolygonMode::Line ? tr("wireframe") : tr("fill"),
                    g.depthClamp ? std::string(", ") + tr("depth clamp") : std::string()));
            put(trf("depth test {} ({}), write {}{}", g.depthTest ? tr("on") : tr("off"), tr(compareName(g.depthCompare)), g.depthWrite ? tr("on") : tr("off"),
                    g.depthBias ? trf(", bias {} / slope {}", g.depthBiasConstant, g.depthBiasSlope) : std::string()));
            for (size_t i = 0; i < g.colorFormats.size(); ++i) {
                const rhi::BlendState b = i < g.blend.size() ? g.blend[i] : rhi::BlendState{};
                const std::string mask = std::format("{}{}{}{}", (b.writeMask & 1) ? "R" : "-", (b.writeMask & 2) ? "G" : "-", (b.writeMask & 4) ? "B" : "-",
                                                     (b.writeMask & 8) ? "A" : "-");
                if (b.enable)
                    put(trf("target {} ({}): blend color {} * src {} {} * dst, alpha {} * src {} {} * dst, mask {}", i, captureFormatName(g.colorFormats[i]),
                            factorName(b.srcColor), opName(b.colorOp), factorName(b.dstColor), factorName(b.srcAlpha), opName(b.alphaOp), factorName(b.dstAlpha), mask));
                else
                    put(trf("target {} ({}): blend off, mask {}", i, captureFormatName(g.colorFormats[i]), mask));
            }
            if (g.depthFormat != rhi::Format::Undefined) put(trf("depth format {}", captureFormatName(g.depthFormat)));
            put(trf("samples {}", g.samples));
            put(trf("viewport {}, {} {} x {} (depth {:.2f}..{:.2f}), scissor {}, {} {} x {}", s.viewport.x, s.viewport.y, s.viewport.width, s.viewport.height,
                    s.viewport.minDepth, s.viewport.maxDepth, s.scissor.x, s.scissor.y, s.scissor.width, s.scissor.height));
        }
        // ---- vertex input
        if (!g.vertexBuffers.empty() && section(tr("Vertex input"))) {
            for (const rhi::VertexBufferLayout& vb : g.vertexBuffers) {
                const rhi::Buffer b = vb.binding < 8 ? s.vertexBuffers[vb.binding] : rhi::Buffer{};
                const std::string text = trf("binding {}: stride {}, per {}: {} @ {}", vb.binding, vb.stride, vb.rate == rhi::VertexRate::Instance ? tr("instance") : tr("vertex"),
                                             capture_->bufferName(b), vb.binding < 8 ? s.vertexOffsets[vb.binding] : 0);
                ImGui::BulletText("%s", text.c_str());
                clip += "  " + text + "\n";
            }
            std::string attrs;
            for (const rhi::VertexAttribute& a : g.vertexAttributes)
                attrs += std::format("{}{}: binding {} +{} {}", attrs.empty() ? "" : ", ", a.location, a.binding, a.offset, captureFormatName(a.format));
            ImGui::TextWrapped("%s", (std::string(tr("attributes")) + ": " + attrs).c_str());
            clip += std::string(tr("attributes")) + ": " + attrs + "\n";
            if (s.indexBuffer) {
                const std::string text = trf("indices: {} @ {} ({})", capture_->bufferName(s.indexBuffer), s.indexOffset,
                                             s.indexType == rhi::IndexType::Uint16 ? tr("16-bit") : tr("32-bit"));
                ImGui::BulletText("%s", text.c_str());
                clip += "  " + text + "\n";
            }
        }
        // ---- render targets
        if (s.inRenderPass && section(tr("Render targets"))) {
            auto target = [&](const char* what, rhi::TextureView v, rhi::Format f, rhi::LoadOp l, rhi::StoreOp st) {
                auto vi = capture_->views.find(v.value);
                const std::string name = vi != capture_->views.end() ? capture_->textureName(vi->second.texture) : std::string("?");
                const std::string text = std::format("{}: {} ({}), {} / {}", what, name, captureFormatName(f), tr(loadName(l)), tr(storeName(st)));
                ImGui::BulletText("%s", text.c_str());
                clip += "  " + text + "\n";
                if (vi != capture_->views.end()) {
                    const uint32_t r = capture_->findTexture(*graph(), vi->second.texture);
                    if (r != UINT32_MAX) {
                        if (ImGui::IsItemHovered()) resourceTooltip(r);
                        ImGui::SameLine();
                        ImGui::PushID(what);
                        if (ui::smallButton(tr("Show"))) showTexture(r, Moment::AfterEvent);
                        ImGui::PopID();
                    }
                }
            };
            for (uint32_t k = 0; k < s.rendering.colorCount; ++k)
                if (s.rendering.colors[k].view)
                    target(tr("color"), s.rendering.colors[k].view, s.rendering.colorFormats[k], s.rendering.colors[k].load, s.rendering.colors[k].store);
            if (s.rendering.hasDepth) target(tr("depth"), s.rendering.depth.view, s.rendering.depthFormat, s.rendering.depth.load, s.rendering.depth.store);
            put(trf("{}x{}, {} samples", s.rendering.width, s.rendering.height, s.rendering.samples));
        }
    }
    finish();
}

// The bytes of a snapshot buffer: read back once in the background, then cached (null until then).
const std::vector<uint8_t>* FrameDebuggerView::snapshotBytes(uint32_t snapshot) {
    if (auto it = snapshotCache_.find(snapshot); it != snapshotCache_.end()) return it->second.empty() ? nullptr : &it->second;
    if (snapshot >= capture_->snapshots.size() || !capture_->snapshots[snapshot].buffer) return nullptr;
    const render::CaptureSnapshot& s = capture_->snapshots[snapshot];
    snapshotCache_[snapshot];  // requested (empty until the bytes arrive)
    std::weak_ptr<render::FrameCapture> owner = capture_;
    readBufferAsync(s.buffer, 0, s.bytes, [this, snapshot, owner](const uint8_t* m, uint64_t bytes) {
        if (owner.lock() != capture_) return;  // another capture by now
        if (m) snapshotCache_[snapshot].assign(m, m + bytes);
        else snapshotCache_.erase(snapshot);
    });
    return nullptr;
}

void FrameDebuggerView::showBufferBytes(const std::vector<uint8_t>& bytes, uint64_t offset, const rhi::ReflectedField* layout) {
    if (layout && !layout->members.empty()) {
        // an array of structs (storage buffers): one row per element
        const uint32_t stride = std::max(1u, layout->arrayStride ? layout->arrayStride : layout->size);
        if (ImGui::BeginTable("elements", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY, ImVec2(0, 360))) {
            ImGui::TableSetupColumn(tr("Field"));
            ImGui::TableSetupColumn(tr("Offset"), ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn(tr("Value"));
            ImGui::TableHeadersRow();
            const std::span<const uint8_t> data(bytes);
            for (int row = 0; row < bufferRows_; ++row) {
                const uint64_t at = offset + static_cast<uint64_t>(row) * stride;
                if (at >= bytes.size()) break;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(ui::colorVec(ui::Role::Info), "[%d]", row);
                fieldRows(*layout, data, static_cast<uint32_t>(at), 1);
            }
            ImGui::EndTable();
        }
        return;
    }
    if (!ImGui::BeginTable("raw", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY, ImVec2(0, 360))) return;
    ImGui::TableSetupColumn(tr("Offset"), ImGuiTableColumnFlags_WidthFixed, 70);
    for (int c = 0; c < 4; ++c) ImGui::TableSetupColumn("");
    ImGui::TableHeadersRow();
    for (int row = 0; row < bufferRows_; ++row) {
        const uint64_t at = offset + static_cast<uint64_t>(row) * 16;
        if (at >= bytes.size()) break;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("%llu", static_cast<unsigned long long>(at));
        for (int c = 0; c < 4; ++c) {
            ImGui::TableNextColumn();
            const uint64_t p = at + static_cast<uint64_t>(c) * 4;
            if (p + 4 > bytes.size()) continue;
            uint32_t u;
            std::memcpy(&u, bytes.data() + p, 4);
            float f;
            std::memcpy(&f, &u, 4);
            if (bufferView_ == 2) ImGui::Text("%u", u);
            else if (bufferView_ == 3) ImGui::Text("%08X", u);
            else ImGui::Text("%.6g", f);
        }
    }
    ImGui::EndTable();
}

void FrameDebuggerView::drawBuffersTab() {
    const CaptureGraph& g = *graph();
    // which buffer: one bound to the command, or one of the graph
    ImGui::SetNextItemWidth(320);
    const std::string current = bufferHandle_ ? capture_->bufferName(bufferHandle_) : std::string(tr("(choose a buffer)"));
    if (ImGui::BeginCombo("##buffer", current.c_str())) {
        for (uint32_t r = 0; r < g.resources.size(); ++r)
            if (g.resources[r].buffer && ImGui::Selectable((resourceLabel(r) + "##b" + std::to_string(r)).c_str(), bufferResource_ == r)) {
                bufferResource_ = r;
                bufferHandle_ = g.resources[r].bufferHandle;
                bufferOffset_ = 0;
            }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    const char* views[] = {tr("Layout"), "float", "uint", "hex"};
    ImGui::SetNextItemWidth(100);
    ImGui::Combo("##view", &bufferView_, views, 4);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100);
    ImGui::DragInt(tr("Rows"), &bufferRows_, 1, 1, 4096);
    ImGui::SameLine();
    int offset = static_cast<int>(bufferOffset_);
    ImGui::SetNextItemWidth(120);
    if (ImGui::DragInt(tr("Offset"), &offset, 16, 0, INT32_MAX)) bufferOffset_ = static_cast<uint64_t>(std::max(offset, 0));
    if (!bufferHandle_) {
        ImGui::TextDisabled("%s", tr("Choose a buffer here, in the pipeline state (Show) or in the resources."));
        return;
    }
    // the data: Upload memory as the frame wrote it, or the snapshot after the selected pass
    const std::vector<uint8_t>* bytes = nullptr;
    if (auto up = capture_->uploads.find(bufferHandle_.value); up != capture_->uploads.end()) {
        bytes = &up->second;
        ImGui::TextDisabled("%s", tr("Upload memory as the frame wrote it."));
    } else if (bufferResource_ != UINT32_MAX) {
        const uint32_t snap = pass_ >= 0 ? capture_->snapshotAfter(g, bufferResource_, static_cast<uint32_t>(pass_)) : UINT32_MAX;
        if (snap < capture_->snapshots.size()) {
            if (!capture_->snapshots[snap].skipped.empty()) ImGui::TextDisabled("%s", capture_->snapshots[snap].skipped.c_str());
            else {
                bytes = snapshotBytes(snap);
                ImGui::TextDisabled("%s", bytes ? tr("After the selected pass.") : tr("Reading the buffer back..."));
                if (!bytes) return;
            }
        }
    }
    if (!bytes) {
        ImGui::TextDisabled("%s", tr("No copy of this buffer at this moment (it is not written in the frame, or its snapshot was skipped)."));
        return;
    }
    // a layout from the pipeline's reflection (the binding the buffer is bound to)
    const rhi::ReflectedField* layout = nullptr;
    if (bufferView_ == 0 && pass() && event_ >= 0) {
        const CaptureState s = capture_->stateAt(*pass(), static_cast<uint32_t>(event_));
        for (rhi::Pipeline pipe : {s.graphicsPipeline, s.computePipeline}) {
            auto pit = capture_->pipelines.find(pipe.value);
            if (pit == capture_->pipelines.end()) continue;
            const CaptureState::BoundSet* sets = pipe == s.computePipeline ? s.computeSets : s.graphicsSets;
            for (uint32_t set = 0; set < 8 && !layout; ++set) {
                auto si = capture_->sets.find(sets[set].set.value);
                if (si == capture_->sets.end()) continue;
                for (const rhi::ResourceWrite& w : si->second.writes) {
                    if (w.buffer != bufferHandle_) continue;
                    for (const rhi::ShaderInfo* sh : {&pit->second.vertexShader, &pit->second.fragmentShader, &pit->second.computeShader})
                        for (const rhi::ReflectedBinding& b : sh->reflection.bindings)
                            if (b.set == set && b.binding == w.binding && !b.block.members.empty()) {
                                // a storage buffer of structs: its runtime array's element; a uniform block: itself
                                layout = &b.block;
                                if (b.block.members.size() == 1 && b.block.members[0].arrayCount && !b.block.members[0].members.empty())
                                    layout = &b.block.members[0];
                            }
                }
            }
        }
    }
    ImGui::TextDisabled("%s", trf("{} bytes", bytes->size()).c_str());
    showBufferBytes(*bytes, bufferOffset_, bufferView_ == 0 ? layout : nullptr);
}

}  // namespace me::editor
