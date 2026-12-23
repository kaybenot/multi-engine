#pragma once
// An effect chain as a graph (me/audio/ChainGraph.h, docs/design/audio-graphs.md): what the Audio Designer opens for a
// clip, a track or the whole event. Effects are nodes the sound runs through; LFOs, envelopes, curves and followers
// (the event's modulations) are nodes wired to the knobs they move. The selected node's own panel is on the right.
//
// The graph is a view: the chain in the event stays the plain list it was until something is edited, and a graph that
// does nothing leaves no trace in the file.
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "EffectsUi.h"
#include "ModulationUi.h"
#include "me/audio/AudioEvent.h"
#include "me/editor/NodeCanvas.h"

namespace me::editor::audioui {

// Whose chain a graph shows, and what stands at its two ends.
struct GraphScope {
    audio::AudioEventDesc* event = nullptr;
    std::vector<audio::EffectElement>* chain = nullptr;
    int track = -1;      // the track (also a clip's), -1: the event
    std::string prefix;  // of the addresses modulations move its knobs by: "t1.", "c1.", "" for the event
    bool whole = false;  // the event's graph: it may place the sound in space
    // the node the sound comes from: its name, and its volume and pitch (null: not shown); `volumeTarget`: the address
    // a modulation moves them by ("": it cannot)
    std::string source;
    float* volumeDb = nullptr;
    float* pitch = nullptr;
    std::string volumeTarget, pitchTarget;
    std::string output;                  // the name of the node the sound goes to
    std::function<bool()> sourcePanel;   // the panels of the two ends; true: something changed
    std::function<bool()> outputPanel;
    ChainContext effects;
    ModulationContext modulation;
};

class ChainGraphView : private NodeCanvasHost {
public:
    // The canvas and the panel in the rest of the current window. True when the event changed.
    bool draw(GraphScope& scope, bool focused);

private:
    void canvasNodes(std::vector<CanvasNode>& nodes) override;
    void canvasLinks(std::vector<CanvasLink>& links) override;
    void drawNodeWidgets(const CanvasNode& node, const CanvasNodeLayout& layout, float zoom) override;
    void moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) override;
    void bringToFront(CanvasNodeId) override {}
    bool connect(CanvasPin output, CanvasPin input) override;
    CanvasPin detachInput(CanvasPin input) override;
    void deleteLink(const CanvasLink& link) override;
    void disconnectNodes(const std::set<CanvasNodeId>& nodes) override;
    void deleteNodes(const std::set<CanvasNodeId>& nodes) override;
    void copyNodes(const std::set<CanvasNodeId>& nodes) override;
    std::set<CanvasNodeId> paste(float x, float y) override;
    void requestUndo() override {}
    void requestRedo() override {}
    void requestSave() override {}
    void openSearch(float x, float y, CanvasPin pin) override { search_.open(x, y, pin); }
    void nodeMenu(const std::set<CanvasNodeId>& selection) override;

    // What a port is: the sound of an element, or a knob (a parameter, the source's volume or pitch) with the address
    // modulations know it by.
    struct Port {
        bool sound = false;
        int param = -1;       // of the element's plugin
        float* value = nullptr;  // of the source node
        std::string address;
    };
    struct Item {
        int element = -1;     // in work_
        int modulation = -1;  // in the event
        std::vector<Port> ins;
        std::vector<int> options;  // parameters shown as rows without a pin (choices, switches)
    };
    static CanvasNodeId idOf(const std::string& name);
    CanvasNodeId elementNode(const std::string& id) const { return idOf("e:" + id); }
    void collect();  // items_ from the chain and the event
    std::string addressOf(const audio::EffectElement& e, const std::string& param) const { return scope_->prefix + e.id + "." + param; }
    bool mine(const audio::Modulation& m) const;
    int addEffect(const std::string& plugin, float x, float y, CanvasPin pin, bool place);
    void addModulation(audio::ModSource source, float x, float y, CanvasPin pin);
    void drawPanel();
    void drawSearch();
    void store();  // work_ back into the event

    GraphScope* scope_ = nullptr;
    std::vector<audio::EffectElement> work_;  // the chain as a graph, this frame
    std::map<CanvasNodeId, Item> items_;
    std::vector<CanvasNodeId> order_;
    bool changed_ = false;
    NodeCanvas canvas_;
    CanvasView view_;
    NodeSearch search_;
    bool framed_ = false;
    std::string panelFor_;
};

// A parameter on a canvas: a slider, a list or a switch, `width` wide, centered on `at` (its left end).
bool canvasParam(const audio::ParamInfo& p, float& value, ImVec2 at, float width);

}  // namespace me::editor::audioui
