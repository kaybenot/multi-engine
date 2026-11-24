// Frame Debugger: the tree of the captured frame (FrameDebuggerView.h). The model (render::CaptureTree:
// graphs, the renderer's groups of passes, collapsed repetitions, passes, labels, render passes,
// commands) is built once per capture; the texts of the commands are made once too (the GPU state
// walked through each pass once, with checkpoints for later questions). The rows the window shows are
// flattened only when the expanded nodes, the search or the filters change, and drawn with a clipper:
// a frame of the editor costs the same for ten commands and for ten thousand.
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <format>

#include "FrameDebuggerView.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor {

using render::CaptureEvent;
using render::CaptureEventKind;
using render::CaptureGraph;
using render::CapturePass;
using render::CaptureTreeNode;
using Kind = render::CaptureTreeNode::Kind;

namespace {

bool containsNoCase(std::string_view text, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(text.begin(), text.end(), needle.begin(), needle.end(),
                          [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != text.end();
}

// The colour of a pass type, from the theme (readable in light and dark themes).
ImVec4 typeColor(render::RGPassType t) {
    const ImVec4 text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const bool light = text.x + text.y + text.z < 1.5f;  // dark text: a light theme
    const float k = light ? 0.55f : 1.0f;
    switch (t) {
        case render::RGPassType::Raster: return ImVec4(0.45f * k, 0.65f * k, 0.95f * k, 1);
        case render::RGPassType::Compute: return ImVec4(0.35f * k, 0.80f * k, 0.45f * k, 1);
        case render::RGPassType::Transfer: return ImVec4(0.95f * k, 0.65f * k, 0.25f * k, 1);
        case render::RGPassType::Custom: return ImVec4(0.72f * k, 0.50f * k, 0.95f * k, 1);
    }
    return text;
}

const char* passTypeShort(render::RGPassType t) {
    switch (t) {
        case render::RGPassType::Raster: return "R";
        case render::RGPassType::Compute: return "C";
        case render::RGPassType::Transfer: return "T";
        case render::RGPassType::Custom: return "X";
    }
    return "?";
}

}  // namespace

// ============================================================================== model

render::CaptureState FrameDebuggerView::stateAt(uint32_t graph, uint32_t pass, uint32_t event) const {
    if (!capture_ || graph >= capture_->graphs.size() || pass >= capture_->graphs[graph].passes.size()) return {};
    const CapturePass& p = capture_->graphs[graph].passes[pass];
    if (graph < checkpoints_.size() && pass < checkpoints_[graph].size()) {
        const auto& cps = checkpoints_[graph][pass];
        const uint32_t k = std::min<uint32_t>(event / kCheckpoint, static_cast<uint32_t>(cps.size()));
        if (k > 0) return capture_->stateAt(p, event, cps[k - 1], k * kCheckpoint - 1);
    }
    return capture_->stateAt(p, event);
}

void FrameDebuggerView::rebuildTree() {
    treeOptions_.showState = showState_;
    nodeText_.clear();
    checkpoints_.clear();
    if (!capture_) {
        tree_.clear();
        rows_.clear();
        return;
    }
    tree_.build(*capture_, treeOptions_);
    // the texts of commands and the state checkpoints: one walk through each pass
    nodeText_.resize(tree_.size());
    checkpoints_.resize(capture_->graphs.size());
    for (uint32_t gi = 0; gi < capture_->graphs.size(); ++gi) {
        const CaptureGraph& g = capture_->graphs[gi];
        checkpoints_[gi].resize(g.passes.size());
        for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
            const CapturePass& p = g.passes[pi];
            render::CaptureState state;
            uint32_t at = UINT32_MAX;
            for (uint32_t ei = 0; ei < p.events.size(); ++ei) {
                state = capture_->stateAt(p, ei, state, at);
                at = ei;
                if ((ei + 1) % kCheckpoint == 0) checkpoints_[gi][pi].push_back(state);
                const uint32_t node = tree_.findEvent(gi, pi, ei);
                if (node < tree_.size() && tree_.node(node).event == ei) nodeText_[node] = eventText(p, ei, state);
            }
        }
    }
    for (uint32_t i = 0; i < tree_.size(); ++i)
        if (nodeText_[i].empty()) nodeText_[i] = tree_.node(i).name;
    // the expanded nodes of the last capture (by key); a first capture: the graphs open
    if (expanded_.empty())
        for (uint32_t r : tree_.roots()) expanded_.insert(tree_.node(r).key);
    filterDirty_ = rowsDirty_ = true;
}

// Which nodes the search and the filters let through (a node is shown when it or something inside
// it passes): once when the search text (after a pause in typing) or a filter changes.
void FrameDebuggerView::updateFilter() {
    filterDirty_ = false;
    rowsDirty_ = true;
    searchApplied_ = search_;
    const size_t n = tree_.size();
    nodeShown_.assign(n, 1);
    nodeMatch_.assign(n, 0);
    if (!capture_) return;
    const bool search = !searchApplied_.empty();
    const bool kinds = onlyDraws_ || onlyDispatches_;
    const EntityId entity = selectedEntityOnly_ ? context_.selectedEntity() : EntityId{};
    filterEntity_ = static_cast<uint32_t>(entity);
    if (!search && !kinds && !selectedEntityOnly_ && filterResource_ == UINT32_MAX) return;
    // leaves first (children come after parents in the model): a node is shown if it passes, or a child is shown
    std::vector<uint8_t> passes(n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        const CaptureTreeNode& node = tree_.node(i);
        bool ok = true;
        if (node.kind == Kind::Event || node.kind == Kind::Label || node.kind == Kind::RenderPass) {
            const CapturePass& p = capture_->graphs[node.graph].passes[node.pass];
            const CaptureEvent& e = p.events[node.event];
            if (kinds && node.kind == Kind::Event)
                ok = (onlyDraws_ && e.kind == CaptureEventKind::Draw) || (onlyDispatches_ && e.kind == CaptureEventKind::Dispatch);
            if (kinds && node.kind != Kind::Event) ok = false;  // groups of commands: shown through their children
            if (ok && selectedEntityOnly_ && (e.kind == CaptureEventKind::Draw || e.kind == CaptureEventKind::Dispatch)) {
                const std::vector<uint32_t> ents = tagEntities(p, node.event);
                ok = std::find(ents.begin(), ents.end(), entity) != ents.end();
            } else if (ok && selectedEntityOnly_) {
                ok = false;
            }
        } else if (node.kind == Kind::Pass) {
            const CapturePass& p = capture_->graphs[node.graph].passes[node.pass];
            if (filterResource_ != UINT32_MAX) {
                bool uses = std::find(p.written.begin(), p.written.end(), filterResource_) != p.written.end();
                for (const render::RGResourceUse& u : p.uses) uses |= u.resource == filterResource_;
                if (!uses) ok = false;
            }
            if (kinds || selectedEntityOnly_) ok = ok && false;  // shown through its commands
        } else {
            ok = !(kinds || selectedEntityOnly_ || filterResource_ != UINT32_MAX);  // groups: through their contents
        }
        if (search) {
            nodeMatch_[i] = containsNoCase(nodeText_[i], searchApplied_);
            if (!nodeMatch_[i]) ok = false;
        }
        passes[i] = ok;
    }
    // the filter by resource keeps whole passes: their commands come with them
    if (filterResource_ != UINT32_MAX && !search && !kinds && !selectedEntityOnly_)
        for (uint32_t i = 0; i < n; ++i) {
            const CaptureTreeNode& node = tree_.node(i);
            if (node.kind == Kind::Event || node.kind == Kind::Label || node.kind == Kind::RenderPass) {
                const uint32_t pn = tree_.findPass(node.graph, node.pass);
                if (pn < n) passes[i] = passes[pn];
            }
        }
    // shown: passes itself, or a descendant passes (walk up from every passing node)
    nodeShown_.assign(n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (!passes[i]) continue;
        for (uint32_t k = i; k < n && !nodeShown_[k]; k = tree_.node(k).parent) nodeShown_[k] = 1;
    }
    // a search match's ancestors open, so the matches are visible
    if (search || kinds || selectedEntityOnly_)
        for (uint32_t i = 0; i < n; ++i)
            if (nodeShown_[i] && !tree_.node(i).children.empty()) expanded_.insert(tree_.keyOf(i));
}

bool FrameDebuggerView::isExpanded(uint32_t node) const { return node < tree_.size() && expanded_.contains(tree_.keyOf(node)); }

void FrameDebuggerView::setExpanded(uint32_t node, bool open) {
    if (node >= tree_.size()) return;
    const std::string key = tree_.keyOf(node);
    if (open) expanded_.insert(key);
    else expanded_.erase(key);
    rowsDirty_ = true;
}

void FrameDebuggerView::buildRows() {
    rowsDirty_ = false;
    rows_.clear();
    if (nodeShown_.size() != tree_.size()) nodeShown_.assign(tree_.size(), 1);
    auto visit = [&](auto& self, uint32_t node) -> void {
        if (!nodeShown_[node]) return;
        rows_.push_back(node);
        const CaptureTreeNode& n = tree_.node(node);
        if (n.children.empty() || !isExpanded(node)) return;
        for (uint32_t c : n.children) self(self, c);
    };
    for (uint32_t r : tree_.roots()) visit(visit, r);
}

uint32_t FrameDebuggerView::selectedNode() const {
    if (!capture_) return UINT32_MAX;
    if (groupNode_ != UINT32_MAX) return groupNode_;
    if (pass_ < 0) return UINT32_MAX;
    if (event_ >= 0) return tree_.findEvent(static_cast<uint32_t>(graph_), static_cast<uint32_t>(pass_), static_cast<uint32_t>(event_));
    return tree_.findPass(static_cast<uint32_t>(graph_), static_cast<uint32_t>(pass_));
}

void FrameDebuggerView::selectNode(uint32_t node, bool userClick) {
    if (node >= tree_.size()) return;
    const CaptureTreeNode& n = tree_.node(node);
    selectedKey_ = tree_.keyOf(node);
    if (n.kind == Kind::Graph || n.kind == Kind::Group || n.kind == Kind::Repeat) {
        // a group: its graph; the details show the group (no pass)
        if (static_cast<int>(n.graph) != graph_) {
            graph_ = static_cast<int>(n.graph);
            main_.resource = other_.resource = UINT32_MAX;
        }
        groupNode_ = node;
        pass_ = event_ = -1;
        selectionTime_ = std::chrono::steady_clock::now();
        return;
    }
    groupNode_ = UINT32_MAX;
    if (static_cast<int>(n.graph) != graph_) {
        graph_ = static_cast<int>(n.graph);
        main_.resource = other_.resource = UINT32_MAX;
    }
    selectEvent(n.pass, n.kind == Kind::Pass ? UINT32_MAX : n.event);
    (void)userClick;
}

void FrameDebuggerView::revealNode(uint32_t node) {
    if (node >= tree_.size()) return;
    for (uint32_t k = tree_.node(node).parent; k < tree_.size(); k = tree_.node(k).parent) expanded_.insert(tree_.keyOf(k));
    rowsDirty_ = true;
    scrollToSelection_ = true;
}

std::string FrameDebuggerView::nodeLabel(uint32_t node) const {
    const CaptureTreeNode& n = tree_.node(node);
    switch (n.kind) {
        case Kind::Repeat: return std::format("{} \xC3\x97{}", n.name, n.repeat);  // "Bloom Down x5"
        case Kind::Pass: {
            std::string text = n.name;
            // the size of what it renders (the first texture it wrote): tells a mip chain apart
            const CaptureGraph& g = capture_->graphs[n.graph];
            const CapturePass& p = g.passes[n.pass];
            for (uint32_t r : p.written)
                if (r < g.resources.size() && !g.resources[r].buffer) {
                    text += std::format("  {}\xC3\x97{}", g.resources[r].desc.width, g.resources[r].desc.height);
                    break;
                }
            if (n.culled) text += std::string("  ") + tr("(culled)");
            return text;
        }
        default: return node < nodeText_.size() ? nodeText_[node] : n.name;
    }
}

// ============================================================================== drawing

void FrameDebuggerView::drawTree() {
    // ---- search and filters
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##search", tr("Search groups, passes and commands"), search_, sizeof search_)) searchEdited_ = std::chrono::steady_clock::now();
    if (searchApplied_ != search_ && std::chrono::steady_clock::now() - searchEdited_ > std::chrono::milliseconds(150)) filterDirty_ = true;
    bool changed = false;
    changed |= ImGui::Checkbox(tr("Draws"), &onlyDraws_);
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr("Dispatches"), &onlyDispatches_);
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("State"), &showState_)) {
        rebuildTree();
        saveViewSettings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Also bind / push / viewport commands"));
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Culled"), &treeOptions_.showCulled)) {
        rebuildTree();
        saveViewSettings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Also the passes the render graph culled (they did not run)"));
    changed |= ImGui::Checkbox(tr("Selected entity"), &selectedEntityOnly_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Only the commands that draw the entity selected in the editor"));
    ImGui::SameLine();
    ImGui::Checkbox(tr("Select objects"), &selectObjects_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Selecting a draw selects its entities in the Hierarchy and the Scene view"));
    if (selectedEntityOnly_ && filterEntity_ != static_cast<uint32_t>(context_.selectedEntity())) changed = true;
    if (filterResource_ != UINT32_MAX) {
        ImGui::TextDisabled("%s", trf("Using: {}", resourceLabel(filterResource_)).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Clear"))) {
            filterResource_ = UINT32_MAX;
            changed = true;
        }
    }
    if (changed) filterDirty_ = true;
    // ---- expand / collapse
    if (ImGui::SmallButton(tr("Expand all"))) {
        for (uint32_t i = 0; i < tree_.size(); ++i)
            if (!tree_.node(i).children.empty() && tree_.node(i).kind != Kind::Pass && tree_.node(i).kind != Kind::Label &&
                tree_.node(i).kind != Kind::RenderPass)
                expanded_.insert(tree_.keyOf(i));
        rowsDirty_ = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Every group and repetition (not the commands of each pass)"));
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Collapse all"))) {
        expanded_.clear();
        for (uint32_t r : tree_.roots()) expanded_.insert(tree_.node(r).key);
        rowsDirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Expand to selection"))) revealNode(selectedNode());
    ImGui::Separator();

    if (filterDirty_) updateFilter();
    if (rowsDirty_) buildRows();

    // ---- the rows: only the visible ones are drawn
    ImGui::BeginChild("rows", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    const uint32_t selected = selectedNode();
    int selectedRow = -1;
    for (size_t r = 0; r < rows_.size(); ++r)
        if (rows_[r] == selected) selectedRow = static_cast<int>(r);
    const float rowH = ImGui::GetTextLineHeightWithSpacing();
    if (scrollToSelection_ && selectedRow >= 0) {
        const float y = static_cast<float>(selectedRow) * rowH;
        if (y < ImGui::GetScrollY() || y > ImGui::GetScrollY() + ImGui::GetWindowHeight() - rowH * 2) ImGui::SetScrollY(y - ImGui::GetWindowHeight() * 0.4f);
        scrollToSelection_ = false;
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows_.size()), rowH);
    while (clipper.Step())
        for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r) drawTreeRow(static_cast<uint32_t>(r));
    clipper.End();
    if (rows_.empty()) ImGui::TextDisabled("%s", tr("Nothing matches the search and the filters."));

    // ---- keys: up / down through the rows, left / right close / open
    if (ImGui::IsWindowFocused() && !rows_.empty() && !ImGui::GetIO().WantTextInput) {
        int next = selectedRow;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) next = std::min(selectedRow + 1, static_cast<int>(rows_.size()) - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) next = std::max(selectedRow - 1, 0);
        if (selectedRow >= 0 && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            if (!tree_.node(selected).children.empty() && !isExpanded(selected)) setExpanded(selected, true);
            else if (selectedRow + 1 < static_cast<int>(rows_.size())) next = selectedRow + 1;
        }
        if (selectedRow >= 0 && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            if (!tree_.node(selected).children.empty() && isExpanded(selected)) setExpanded(selected, false);
            else if (const uint32_t parent = tree_.node(selected).parent; parent < tree_.size()) {
                for (size_t k = 0; k < rows_.size(); ++k)
                    if (rows_[k] == parent) next = static_cast<int>(k);
            }
        }
        if (next != selectedRow && next >= 0) {
            selectNode(rows_[static_cast<size_t>(next)], true);
            scrollToSelection_ = true;
        }
    }
    ImGui::EndChild();
}

void FrameDebuggerView::drawTreeRow(uint32_t row) {
    const uint32_t node = rows_[row];
    const CaptureTreeNode& n = tree_.node(node);
    ImGui::PushID(static_cast<int>(node));
    const bool leaf = n.children.empty();
    const bool open = !leaf && isExpanded(node);
    const bool selected = node == selectedNode();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_NoTreePushOnOpen |
                               ImGuiTreeNodeFlags_FramePadding * 0;
    if (leaf) flags |= ImGuiTreeNodeFlags_Leaf;
    if (selected) flags |= ImGuiTreeNodeFlags_Selected;
    ImGui::SetNextItemOpen(open);
    ImGui::Indent(static_cast<float>(n.depth) * ImGui::GetStyle().IndentSpacing);
    // the row's colour: groups bold-ish (header text), commands as before, culled / barriers dimmed
    ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    if (n.culled) color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    if (n.kind == Kind::Event && capture_) {
        const CaptureEvent& e = capture_->graphs[n.graph].passes[n.pass].events[n.event];
        if (e.kind == CaptureEventKind::Barrier || e.kind == CaptureEventKind::State) color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        if (e.kind == CaptureEventKind::Native) color = ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const std::string label = nodeLabel(node);
    const bool toggled = ImGui::TreeNodeEx("row", flags, "%s", label.c_str());
    ImGui::PopStyleColor();
    if (toggled != open && !leaf) setExpanded(node, toggled);
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) selectNode(node, true);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !leaf) setExpanded(node, !open);
    if (n.kind == Kind::Pass || n.kind == Kind::Group || n.kind == Kind::Repeat || n.kind == Kind::Graph) {
        if (ImGui::IsItemHovered() && !label.empty()) {
            std::string tip = tree_.path(node);
            if (n.passes) tip += "\n" + trf("{} passes, {} draws, {} dispatches", n.passes, n.draws, n.dispatches);
            if (n.warning) tip += std::string("\n") + tr("Inside: snapshots skipped or native commands");
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }
    if (nodeMatch_.size() == tree_.size() && nodeMatch_[node]) {
        // a search match: a frame around the row
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_NavCursor), ImGui::GetStyle().FrameRounding);
    }
    if (ImGui::BeginPopupContextItem("menu")) {
        selectNode(node, true);
        drawNodeMenu(node);
        ImGui::EndPopup();
    }
    // ---- right side: warning, counts, share of the frame's GPU time, the time, the pass type
    if (n.kind != Kind::Event && n.kind != Kind::Label && n.kind != Kind::RenderPass) {
        // the columns on the right, only where they do not cover the name
        const float labelEnd = ImGui::GetItemRectMin().x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + ImGui::GetTreeNodeToLabelSpacing() +
                               ImGui::CalcTextSize(label.c_str()).x + 8.0f;
        const float col = right - 210.0f;
        if (col - 20.0f > labelEnd) {
            if (n.warning) {
                ImGui::SameLine(col - 18.0f);
                ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "!");
            }
            if (n.draws || n.dispatches) {
                ImGui::SameLine(col);
                ImGui::TextDisabled("%s", std::format("{}/{}", n.draws, n.dispatches).c_str());
            }
            if (n.gpuMs >= 0) {
                // a bar: the share of the frame's GPU time
                ImGui::SameLine(col + 60.0f);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float share = tree_.totalGpuMs() > 0 ? std::clamp(n.gpuMs / tree_.totalGpuMs(), 0.0f, 1.0f) : 0.0f;
                const float h = ImGui::GetTextLineHeight();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.3f), ImVec2(p.x + 50.0f, p.y + h * 0.7f), ImGui::GetColorU32(ImGuiCol_FrameBg));
                dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.3f), ImVec2(p.x + 50.0f * share, p.y + h * 0.7f), ImGui::GetColorU32(ImGuiCol_PlotHistogram));
                ImGui::Dummy(ImVec2(52.0f, h));
                ImGui::SameLine();
                ImGui::TextDisabled("%s", std::format("{:.3f}", n.gpuMs).c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("GPU {:.3f} ms ({:.1f} % of the frame; a frame before the capture)", n.gpuMs, share * 100.0f).c_str());
            }
            if (n.kind == Kind::Pass) {
                const render::RGPassType type = capture_->graphs[n.graph].passes[n.pass].type;
                ImGui::SameLine(right - 12.0f);
                ImGui::TextColored(typeColor(type), "%s", passTypeShort(type));
            }
        } else if (n.gpuMs >= 0 && right - 64.0f > labelEnd) {
            // narrow: the time only
            ImGui::SameLine(right - 56.0f);
            ImGui::TextDisabled("%s", std::format("{:.3f}", n.gpuMs).c_str());
        }
    }
    ImGui::Unindent(static_cast<float>(n.depth) * ImGui::GetStyle().IndentSpacing);
    ImGui::PopID();
}

// The context menu of a row.
void FrameDebuggerView::drawNodeMenu(uint32_t node) {
    const CaptureTreeNode& n = tree_.node(node);
    const CaptureGraph& g = capture_->graphs[n.graph];
    if (n.kind != Kind::Graph && n.kind != Kind::Group && n.kind != Kind::Repeat) {
        const CapturePass& p = g.passes[n.pass];
        // the render target of the command, else the first texture the pass wrote
        uint32_t target = UINT32_MAX;
        if (n.kind != Kind::Pass) {
            const render::CaptureState s = stateAt(n.graph, n.pass, n.event);
            if (s.inRenderPass) {
                const rhi::TextureView v = s.rendering.colorCount ? s.rendering.colors[0].view : s.rendering.depth.view;
                if (auto it = capture_->views.find(v.value); it != capture_->views.end()) target = capture_->findTexture(g, it->second.texture);
            }
        }
        if (target == UINT32_MAX)
            for (uint32_t r : p.written)
                if (r < g.resources.size() && !g.resources[r].buffer) {
                    target = r;
                    break;
                }
        if (ImGui::MenuItem(tr("Show render target"), nullptr, false, target != UINT32_MAX)) showTexture(target, Moment::AfterEvent);
        if (ImGui::MenuItem(tr("Filter by this resource"), nullptr, false, target != UINT32_MAX)) {
            filterResource_ = target;
            filterDirty_ = true;
        }
        if (n.kind == Kind::Event) {
            const std::vector<uint32_t> ents = tagEntities(p, n.event);
            if (ImGui::MenuItem(tr("Select entities"), nullptr, false, !ents.empty()))
                context_.selectEntities(std::vector<EntityId>(ents.begin(), ents.end()));
        }
        if (ImGui::MenuItem(tr("Open in the profiler")))
            if (onOpenProfiler) onOpenProfiler(g.label, p.name);
    }
    if (ImGui::MenuItem(tr("Copy name"))) ImGui::SetClipboardText(nodeLabel(node).c_str());
    if (ImGui::MenuItem(tr("Copy path"))) ImGui::SetClipboardText(tree_.path(node).c_str());
    if (!n.children.empty()) {
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Expand everything inside"))) {
            auto open = [&](auto& self, uint32_t k) -> void {
                if (tree_.node(k).children.empty()) return;
                expanded_.insert(tree_.keyOf(k));
                for (uint32_t c : tree_.node(k).children) self(self, c);
            };
            open(open, node);
            rowsDirty_ = true;
        }
    }
}

// "Scene view > Post-processing > Bloom > Bloom Down #3 > Dispatch 60x34": each part selects its node.
void FrameDebuggerView::drawPathBar() {
    const uint32_t node = selectedNode();
    if (node >= tree_.size()) {
        ImGui::TextDisabled("%s", tr("Select a group, a pass or a command in the tree."));
        return;
    }
    const std::vector<uint32_t> chain = tree_.chain(node);
    bool first = true;
    for (uint32_t k : chain) {
        const CaptureTreeNode& n = tree_.node(k);
        if (n.kind == Kind::Repeat) continue;
        if (!first) {
            ImGui::SameLine(0, 4);
            ImGui::TextDisabled(">");
            ImGui::SameLine(0, 4);
        }
        first = false;
        std::string text = n.kind == Kind::Pass ? n.name : nodeLabel(k);
        if (text.size() > 48) text = text.substr(0, 45) + "...";
        ImGui::PushID(static_cast<int>(k));
        if (ImGui::SmallButton(text.c_str())) {
            selectNode(k, true);
            revealNode(k);
        }
        ImGui::PopID();
    }
}

}  // namespace me::editor
