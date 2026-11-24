// The tree of a captured frame (me/render/CaptureTree.h): graphs, the renderer's groups of passes,
// collapsed repetitions, passes, labels, render passes and commands, with GPU times and counts
// summed up the tree. Built once per capture (and when the options change), never per UI frame.
#include "me/render/CaptureTree.h"

#include <algorithm>
#include <unordered_map>

#include "me/render/FrameCapture.h"

namespace me::render {

void CaptureTree::clear() {
    nodes_.clear();
    roots_.clear();
    passNodes_.clear();
    events_.clear();
    totalGpuMs_ = 0;
}

uint32_t CaptureTree::add(CaptureTreeNode n) {
    const uint32_t index = static_cast<uint32_t>(nodes_.size());
    if (n.parent != UINT32_MAX) {
        n.depth = static_cast<uint16_t>(nodes_[n.parent].depth + 1);
        nodes_[n.parent].children.push_back(index);
    }
    nodes_.push_back(std::move(n));
    return index;
}

void CaptureTree::build(const FrameCapture& capture, const CaptureTreeOptions& options) {
    clear();
    passNodes_.resize(capture.graphs.size());
    // graphs with the same label (two previews): numbered keys
    std::unordered_map<std::string, uint32_t> labels;
    for (uint32_t gi = 0; gi < capture.graphs.size(); ++gi) {
        const CaptureGraph& g = capture.graphs[gi];
        CaptureTreeNode root;
        root.kind = CaptureTreeNode::Kind::Graph;
        root.graph = gi;
        root.name = g.label;
        const uint32_t seen = labels[g.label]++;
        root.key = seen ? g.label + "#" + std::to_string(seen) : g.label;
        const uint32_t rootIndex = add(std::move(root));
        roots_.push_back(rootIndex);
        passNodes_[gi].assign(g.passes.size(), UINT32_MAX);

        // groups: made when their first shown pass comes (empty groups are not shown)
        std::vector<uint32_t> groupNode(g.groups.size(), UINT32_MAX);
        auto ensureGroup = [&](auto& self, uint32_t group) -> uint32_t {
            if (group == UINT32_MAX || group >= g.groups.size()) return rootIndex;
            if (groupNode[group] != UINT32_MAX) return groupNode[group];
            const uint32_t parent = self(self, g.groups[group].parent);
            CaptureTreeNode n;
            n.kind = CaptureTreeNode::Kind::Group;
            n.graph = gi;
            n.group = group;
            n.parent = parent;
            n.name = g.groups[group].name;
            // the same name again under the same parent: numbered keys
            uint32_t same = 0;
            for (uint32_t c : nodes_[parent].children) same += nodes_[c].kind == CaptureTreeNode::Kind::Group && nodes_[c].name == n.name;
            n.key = nodes_[parent].key + "/" + n.name + (same ? "#" + std::to_string(same) : "");
            groupNode[group] = add(std::move(n));
            return groupNode[group];
        };

        // passes of the same name in the same group: numbered (#1, #2, ...)
        std::unordered_map<std::string, uint32_t> sameName;  // group + name -> passes
        for (const CapturePass& p : g.passes) ++sameName[std::to_string(p.group) + "\x1f" + p.name];

        for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
            const CapturePass& p = g.passes[pi];
            if (p.culled && !options.showCulled) continue;
            uint32_t parent = ensureGroup(ensureGroup, p.group);
            const bool numbered = sameName[std::to_string(p.group) + "\x1f" + p.name] > 1;
            // a repetition: the pass right before it under the same parent has the same name
            if (options.collapseRepeats && !nodes_[parent].children.empty()) {
                const uint32_t last = nodes_[parent].children.back();
                CaptureTreeNode& l = nodes_[last];
                const bool sameAsPass = l.kind == CaptureTreeNode::Kind::Pass && g.passes[l.pass].name == p.name;
                const bool sameAsRepeat = l.kind == CaptureTreeNode::Kind::Repeat && l.name == p.name;
                if (sameAsPass) {
                    // the earlier pass moves under a new repeat node in its place
                    CaptureTreeNode r;
                    r.kind = CaptureTreeNode::Kind::Repeat;
                    r.graph = gi;
                    r.parent = parent;
                    r.name = p.name;
                    r.key = nodes_[parent].key + "/" + p.name + "*";
                    r.depth = l.depth;
                    const uint32_t ri = static_cast<uint32_t>(nodes_.size());
                    nodes_[parent].children.back() = ri;
                    nodes_.push_back(std::move(r));
                    CaptureTreeNode& moved = nodes_[last];
                    moved.parent = ri;
                    moved.depth = static_cast<uint16_t>(nodes_[ri].depth + 1);
                    nodes_[ri].children.push_back(last);
                    parent = ri;
                } else if (sameAsRepeat) {
                    parent = last;
                }
            }
            CaptureTreeNode n;
            n.kind = CaptureTreeNode::Kind::Pass;
            n.graph = gi;
            n.pass = pi;
            n.group = p.group;
            n.parent = parent;
            n.name = numbered ? p.name + " #" + std::to_string(p.occurrence + 1) : p.name;
            const uint32_t keyParent = nodes_[parent].kind == CaptureTreeNode::Kind::Repeat ? nodes_[parent].parent : parent;
            n.key = nodes_[keyParent].key + "/" + p.name + "#" + std::to_string(p.occurrence);
            n.gpuMs = p.culled ? -1.0f : p.gpuMs;
            n.culled = p.culled;
            n.passes = p.culled ? 0 : 1;
            for (uint32_t s : p.after)
                if (s < capture.snapshots.size() && !capture.snapshots[s].skipped.empty()) n.warning = true;
            for (uint32_t s : p.before)
                if (s < capture.snapshots.size() && !capture.snapshots[s].skipped.empty()) n.warning = true;
            const uint32_t passNode = add(std::move(n));
            passNodes_[gi][pi] = passNode;

            // ---- its commands: labels and render passes as nodes, commands under them
            if (p.culled || p.events.empty()) continue;
            EventRange range{gi, pi, std::vector<uint32_t>(p.events.size(), UINT32_MAX)};
            for (uint32_t ei = 0; ei < p.events.size(); ++ei) {
                const CaptureEvent& e = p.events[ei];
                CaptureTreeNode& pn = nodes_[passNode];
                pn.draws += e.kind == CaptureEventKind::Draw;
                pn.dispatches += e.kind == CaptureEventKind::Dispatch;
                if (e.kind == CaptureEventKind::Native) pn.warning = true;
                bool shown = true;
                switch (e.kind) {
                    case CaptureEventKind::Tag:
                    case CaptureEventKind::Timing: shown = false; break;
                    case CaptureEventKind::State: shown = options.showState; break;
                    default: break;
                }
                if (e.op == rhi::cmd::Op::EndLabel || e.op == rhi::cmd::Op::EndRendering) shown = false;
                if (!shown) continue;
                uint32_t parentNode = passNode;
                if (e.parent != UINT32_MAX && e.parent < range.nodes.size() && range.nodes[e.parent] != UINT32_MAX) parentNode = range.nodes[e.parent];
                CaptureTreeNode en;
                en.graph = gi;
                en.pass = pi;
                en.event = ei;
                en.parent = parentNode;
                en.kind = e.op == rhi::cmd::Op::BeginLabel       ? CaptureTreeNode::Kind::Label
                          : e.op == rhi::cmd::Op::BeginRendering ? CaptureTreeNode::Kind::RenderPass
                                                                 : CaptureTreeNode::Kind::Event;
                if (en.kind == CaptureTreeNode::Kind::Label) {
                    en.name = rhi::cmd::labelText(capture.commandData(p, e));
                    // the graph's own label around the pass: its contents go straight under the pass
                    if (e.parent == UINT32_MAX && en.name == p.name) {
                        range.nodes[ei] = passNode;
                        continue;
                    }
                }
                range.nodes[ei] = add(std::move(en));
            }
            events_.push_back(std::move(range));
        }
        // ---- sums up the tree: graphs, groups and repeats get the sums of the passes inside
        auto sum = [&](auto& self, uint32_t index) -> void {
            CaptureTreeNode& n = nodes_[index];
            if (n.kind == CaptureTreeNode::Kind::Pass) return;  // its counts came from its commands
            for (uint32_t c : n.children) {
                self(self, c);
                const CaptureTreeNode& child = nodes_[c];
                CaptureTreeNode& me = nodes_[index];
                if (child.gpuMs >= 0) me.gpuMs = (me.gpuMs < 0 ? 0.0f : me.gpuMs) + child.gpuMs;
                me.draws += child.draws;
                me.dispatches += child.dispatches;
                me.passes += child.passes;
                me.warning |= child.warning;
            }
        };
        sum(sum, rootIndex);
        if (nodes_[rootIndex].gpuMs > 0) totalGpuMs_ += nodes_[rootIndex].gpuMs;
    }
    // groups and repeats with no pass that ran: culled
    for (CaptureTreeNode& n : nodes_)
        if ((n.kind == CaptureTreeNode::Kind::Group || n.kind == CaptureTreeNode::Kind::Repeat) && n.passes == 0) n.culled = true;
    // a repeat's name and count
    for (CaptureTreeNode& n : nodes_)
        if (n.kind == CaptureTreeNode::Kind::Repeat) {
            n.repeat = static_cast<uint32_t>(n.children.size());
            uint32_t k = 0;
            for (uint32_t c : n.children) nodes_[c].repeat = ++k;
        }
}

uint32_t CaptureTree::findPass(uint32_t graph, uint32_t pass) const {
    if (graph >= passNodes_.size() || pass >= passNodes_[graph].size()) return UINT32_MAX;
    return passNodes_[graph][pass];
}

uint32_t CaptureTree::findEvent(uint32_t graph, uint32_t pass, uint32_t event) const {
    for (const EventRange& r : events_)
        if (r.graph == graph && r.pass == pass) {
            if (event >= r.nodes.size()) return UINT32_MAX;
            // a hidden command: the nearest shown one before it (its label / render pass, or the pass)
            for (uint32_t e = event + 1; e-- > 0;)
                if (r.nodes[e] != UINT32_MAX) return r.nodes[e];
            return findPass(graph, pass);
        }
    return findPass(graph, pass);
}

uint32_t CaptureTree::findKey(std::string_view key) const {
    for (uint32_t i = 0; i < nodes_.size(); ++i)
        if (!nodes_[i].key.empty() && nodes_[i].key == key) return i;
    return UINT32_MAX;
}

std::string CaptureTree::keyOf(uint32_t node) const {
    if (node >= nodes_.size()) return {};
    const CaptureTreeNode& n = nodes_[node];
    if (!n.key.empty()) return n.key;
    const uint32_t pass = findPass(n.graph, n.pass);
    return (pass < nodes_.size() ? nodes_[pass].key : std::string()) + "/" + std::to_string(n.event);
}

std::vector<uint32_t> CaptureTree::chain(uint32_t node) const {
    std::vector<uint32_t> out;
    for (uint32_t i = node; i < nodes_.size(); i = nodes_[i].parent) out.push_back(i);
    std::reverse(out.begin(), out.end());
    return out;
}

std::string CaptureTree::path(uint32_t node, std::string_view separator) const {
    std::string out;
    for (uint32_t i : chain(node)) {
        const CaptureTreeNode& n = nodes_[i];
        if (n.kind == CaptureTreeNode::Kind::Repeat || n.name.empty()) continue;
        if (!out.empty()) out += separator;
        out += n.name;
    }
    return out;
}

}  // namespace me::render
