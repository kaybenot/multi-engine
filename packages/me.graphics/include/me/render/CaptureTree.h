#pragma once
// The tree of a captured frame as the Frame Debugger shows it, without any UI (testable): every
// graph of the capture is a root, then the renderer's groups of passes (RenderGraph::beginGroup),
// passes, the labels and render passes inside a pass's commands, and the commands themselves.
//
//   Scene view
//     Post-processing
//       Bloom
//         Bloom Down x5        (passes of the same name in a row, collapsed: #1 .. #5 inside)
//         Bloom Up x4
//       Uber Post
//
// Everything comes from the capture (render graph and command lists); the tree knows no pass by
// name. Repetitions are collapsed by comparing names in the data, the same for any feature.
//
//   render::CaptureTree tree;
//   tree.build(*capture, {});
//   for (uint32_t root : tree.roots()) ... tree.node(root).children ...
//   tree.path(node);   // "Scene view > Post-processing > Bloom > Bloom Down #3"
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace me::render {

class FrameCapture;

struct CaptureTreeOptions {
    bool showCulled = false;       ///< passes the graph culled (they did not run)
    bool showState = false;        ///< binding / push / viewport commands
    bool collapseRepeats = true;   ///< passes of the same name in a row under one node ("Bloom Down x5")
};

struct CaptureTreeNode {
    enum class Kind : uint8_t {
        Graph,       ///< one graph of the capture (its label)
        Group,       ///< a group of passes the renderer declared
        Repeat,      ///< passes of the same name in a row (collapsed)
        Pass,        ///< a pass of the render graph
        Label,       ///< a debug label inside a pass's commands (BeginLabel .. EndLabel)
        RenderPass,  ///< BeginRendering .. EndRendering inside a pass
        Event,       ///< a command (draw, dispatch, copy, clear, barrier, state)
    };
    Kind kind = Kind::Pass;
    uint32_t graph = 0;
    uint32_t group = UINT32_MAX;  ///< Group: index into CaptureGraph::groups
    uint32_t pass = UINT32_MAX;   ///< Pass and below: index into CaptureGraph::passes
    uint32_t event = UINT32_MAX;  ///< Label, RenderPass, Event: index into CapturePass::events
    uint32_t parent = UINT32_MAX;
    std::vector<uint32_t> children;
    uint16_t depth = 0;
    /// Graph label, group name, pass name (with "#n" when the pass repeats), label text; empty for
    /// render passes and commands (the window describes them).
    std::string name;
    /// Stable path of graphs, groups and passes ("Scene view/Post-processing/Bloom/Bloom Down#2"):
    /// the same node in a new capture of the same frame has the same key (expanded state, selection).
    std::string key;
    uint32_t repeat = 0;        ///< Repeat: how many passes; Pass in a repeat: its number (1..)
    float gpuMs = -1.0f;        ///< passes; graphs, groups, repeats: the sum of their passes (-1 = not measured)
    uint32_t draws = 0, dispatches = 0;  ///< inside it
    uint32_t passes = 0;        ///< graphs, groups, repeats: passes inside that ran
    bool culled = false;        ///< passes: did not run; groups / repeats: every pass inside
    bool warning = false;       ///< a snapshot skipped or native commands inside
};

class CaptureTree {
public:
    void build(const FrameCapture& capture, const CaptureTreeOptions& options);
    void clear();
    bool empty() const { return nodes_.empty(); }
    size_t size() const { return nodes_.size(); }
    const CaptureTreeNode& node(uint32_t i) const { return nodes_[i]; }
    std::span<const CaptureTreeNode> nodes() const { return nodes_; }
    std::span<const uint32_t> roots() const { return roots_; }
    /// The node of a pass / of a command of a pass (UINT32_MAX: not in the tree, e.g. culled and hidden).
    uint32_t findPass(uint32_t graph, uint32_t pass) const;
    uint32_t findEvent(uint32_t graph, uint32_t pass, uint32_t event) const;
    /// The node with this key (graphs, groups, repeats and passes; UINT32_MAX = none).
    uint32_t findKey(std::string_view key) const;
    /// The key of any node (commands: the pass's key + "/" + the command's index).
    std::string keyOf(uint32_t node) const;
    /// "Scene view > Post-processing > Bloom > Bloom Down #3" (commands: their pass's path).
    std::string path(uint32_t node, std::string_view separator = " > ") const;
    /// Ancestors of a node, the root first (the node itself last).
    std::vector<uint32_t> chain(uint32_t node) const;
    /// The total GPU time of the capture's passes (graphs summed), for shares.
    float totalGpuMs() const { return totalGpuMs_; }

private:
    uint32_t add(CaptureTreeNode n);
    std::vector<CaptureTreeNode> nodes_;
    std::vector<uint32_t> roots_;
    std::vector<std::vector<uint32_t>> passNodes_;  // [graph][pass] -> node
    struct EventRange {
        uint32_t graph, pass;
        std::vector<uint32_t> nodes;  // [event] -> node (UINT32_MAX = hidden)
    };
    std::vector<EventRange> events_;
    float totalGpuMs_ = 0;
};

}  // namespace me::render
