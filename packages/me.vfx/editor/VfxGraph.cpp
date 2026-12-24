#include "VfxGraph.h"

#include <algorithm>
#include <set>

#include <algorithm>
#include <fstream>

namespace me::vfxgraph {

using json = nlohmann::json;
using shadergraph::kNoNode;

// ------------------------------------------------------------------------------------ document

NodeId VfxDocument::contextOf(NodeId block) const {
    for (const auto& [context, list] : blocks)
        if (std::find(list.begin(), list.end(), block) != list.end()) return context;
    return kNoNode;
}

bool VfxDocument::disabled(NodeId block) const {
    const Node* n = graph.find(block);
    if (!n) return true;
    auto it = n->choices.find("__disabled");
    return it != n->choices.end() && it->second != 0;
}

NodeId VfxDocument::addNode(const std::string& type, float x, float y) { return graph.add(type, x, y); }

NodeId VfxDocument::addBlock(NodeId context, const std::string& type, int at) {
    const NodeId id = graph.add(type, 0, 0);
    auto& list = blocks[context];
    if (at < 0 || at > static_cast<int>(list.size())) list.push_back(id);
    else list.insert(list.begin() + at, id);
    return id;
}

void VfxDocument::remove(NodeId node) {
    if (auto it = blocks.find(node); it != blocks.end()) {
        for (NodeId b : it->second) graph.remove(b);
        blocks.erase(it);
    }
    for (auto& [context, list] : blocks) list.erase(std::remove(list.begin(), list.end(), node), list.end());
    graph.remove(node);
}

void VfxDocument::moveBlock(NodeId block, NodeId context, int at) {
    for (auto& [c, list] : blocks) list.erase(std::remove(list.begin(), list.end(), block), list.end());
    auto& list = blocks[context];
    at = std::clamp(at, 0, static_cast<int>(list.size()));
    list.insert(list.begin() + at, block);
}

bool VfxDocument::connect(NodeId from, int output, NodeId to, int input, std::string* why) {
    const Node* a = graph.find(from);
    const Node* b = graph.find(to);
    if (!a || !b || from == to) return false;
    std::vector<shadergraph::PortDef> aIn, aOut, bIn, bOut;
    shadergraph::NodeLibrary::instance().portsOf(*a, aIn, aOut, &graph);
    shadergraph::NodeLibrary::instance().portsOf(*b, bIn, bOut, &graph);
    if (output < 0 || output >= static_cast<int>(aOut.size()) || input < 0 || input >= static_cast<int>(bIn.size())) return false;
    if (aOut[static_cast<size_t>(output)].type != PortType::Flow || bIn[static_cast<size_t>(input)].type != PortType::Flow)
        return graph.connect(from, output, to, input, why);
    for (const shadergraph::Link& l : graph.links)
        if (l.fromNode == from && l.fromPort == output && l.toNode == to && l.toPort == input) return true;
    if (contextOf(from) == to || graph.reaches(to, from)) {
        if (why) *why = "that would make a loop";
        return false;
    }
    graph.links.push_back({from, output, to, input});
    return true;
}

// ------------------------------------------------------------------------------------ layout

std::vector<bool> visibleInputs(const Node& node, const std::vector<shadergraph::PortDef>& ins) {
    std::vector<bool> visible(ins.size(), true);
    const ContextKind k = contextKind(node.type);
    if ((k == ContextKind::OutputQuad || k == ContextKind::OutputMesh) && ins.size() >= 9) {
        auto choice = [&](const char* name) {
            auto it = node.choices.find(name);
            return it != node.choices.end() ? it->second : 0;
        };
        const bool lit = k == ContextKind::OutputQuad ? choice("Lighting") == 1 : choice("Lighting") == 0;
        const bool clip = k == ContextKind::OutputQuad ? choice("Blend") == 4 : choice("Blend") == 1;
        for (size_t i = 5; i <= 7; ++i) visible[i] = lit;
        visible[8] = clip;
    }
    return visible;
}

bool optionRow(const shadergraph::OptionDef& o, bool operatorNode) {
    if (o.name.rfind("__", 0) == 0 || o.multiline) return false;
    if (operatorNode && o.choices.empty() && (o.name == "Property" || o.name == "Input" || o.name == "File")) return false;
    return true;
}

namespace {

int bodyRows(const Graph& g, const Node& node) {
    const shadergraph::NodeDef* def = shadergraph::NodeLibrary::instance().find(node.type);
    int rows = 0;
    if (def)
        for (const shadergraph::OptionDef& o : def->options) rows += optionRow(o, false) ? 1 : 0;
    std::vector<shadergraph::PortDef> ins, outs;
    shadergraph::NodeLibrary::instance().portsOf(node, ins, outs, &g);
    const std::vector<bool> visible = visibleInputs(node, ins);
    for (size_t i = 0; i < ins.size(); ++i)
        if (visible[i] && ins[i].type != PortType::Flow) ++rows;
    return rows;
}

}  // namespace

float contextHeight(const VfxDocument& doc, NodeId context) {
    using namespace layout;
    const Node* n = doc.graph.find(context);
    if (!n) return 0;
    float h = kContextHeader + static_cast<float>(bodyRows(doc.graph, *n)) * kRow;
    if (auto it = doc.blocks.find(context); it != doc.blocks.end() && !it->second.empty()) {
        h += 4;  // (as the canvas lays a container's rows out: NodeCanvas, kRowsTop)
        for (NodeId b : it->second)
            if (const Node* block = doc.graph.find(b)) {
                const int rows = bodyRows(doc.graph, *block);
                h += kBlockHeader + static_cast<float>(rows) * kRow + (rows ? 4.0f : 0.0f) + kBlockGap;
            }
    }
    if (contextKind(n->type) != ContextKind::Event) h += kAddRow;
    return h + 6;
}

float operatorHeight(const Graph& g, const Node& node) {
    using namespace layout;
    const shadergraph::NodeDef* def = shadergraph::NodeLibrary::instance().find(node.type);
    int options = 0;
    if (def)
        for (const shadergraph::OptionDef& o : def->options) options += optionRow(o, true) ? 1 : 0;
    std::vector<shadergraph::PortDef> ins, outs;
    shadergraph::NodeLibrary::instance().portsOf(node, ins, outs, &g);
    return kHeader + static_cast<float>(options + static_cast<int>(std::max(ins.size(), outs.size()))) * kRow + 6;
}

void arrange(VfxDocument& doc) {
    using namespace layout;
    Graph& g = doc.graph;
    std::set<NodeId> blockIds;
    for (const auto& [c, list] : doc.blocks) blockIds.insert(list.begin(), list.end());
    auto flowFrom = [&](NodeId to) {  // contexts whose Flow reaches `to` (not trigger blocks)
        std::vector<NodeId> out;
        for (const shadergraph::Link& l : g.links)
            if (l.toNode == to && !blockIds.count(l.fromNode) && contextKind(g.find(l.fromNode) ? g.find(l.fromNode)->type : "") != ContextKind::None &&
                std::find(out.begin(), out.end(), l.fromNode) == out.end())
                out.push_back(l.fromNode);
        return out;
    };
    auto flowTo = [&](NodeId from) {
        std::vector<NodeId> out;
        for (const shadergraph::Link& l : g.links)
            if (l.fromNode == from && std::find(out.begin(), out.end(), l.toNode) == out.end()) {
                const Node* n = g.find(l.toNode);
                if (n && contextKind(n->type) != ContextKind::None) out.push_back(l.toNode);
            }
        return out;
    };
    // systems in their current order (left to right)
    std::vector<Node*> inits;
    for (Node& n : g.nodes)
        if (contextKind(n.type) == ContextKind::Initialize) inits.push_back(&n);
    std::stable_sort(inits.begin(), inits.end(), [](const Node* a, const Node* b) { return a->x < b->x; });

    std::set<NodeId> placed;
    float columnX = 0.0f;
    float bottom = 0.0f;
    constexpr float kGap = 56.0f, kLane = kOperatorWidth + 50.0f;
    for (Node* init : inits) {
        // the column, top to bottom
        std::vector<NodeId> column;
        std::vector<NodeId> spawns = flowFrom(init->id), events;
        for (NodeId s : spawns)
            for (NodeId e : flowFrom(s))
                if (!placed.count(e) && std::find(events.begin(), events.end(), e) == events.end()) events.push_back(e);
        for (NodeId e : events) column.push_back(e);
        for (NodeId s : spawns)
            if (!placed.count(s)) column.push_back(s);
        column.push_back(init->id);
        std::vector<NodeId> updates = flowTo(init->id);
        for (NodeId u : updates) {
            column.push_back(u);
            for (NodeId o : flowTo(u)) column.push_back(o);
        }
        // operators feeding the column (through its blocks too), by depth: depth 1 next to it
        std::map<NodeId, int> depth;
        std::map<NodeId, NodeId> owner;  // operator -> the context it feeds (its row)
        std::vector<NodeId> frontier;
        for (NodeId c : column) {
            std::vector<NodeId> targets = {c};
            if (auto it = doc.blocks.find(c); it != doc.blocks.end()) targets.insert(targets.end(), it->second.begin(), it->second.end());
            for (NodeId t : targets)
                for (const shadergraph::Link& l : g.links) {
                    if (l.toNode != t || placed.count(l.fromNode) || depth.count(l.fromNode)) continue;
                    const Node* from = g.find(l.fromNode);
                    if (!from || contextKind(from->type) != ContextKind::None || blockIds.count(l.fromNode)) continue;
                    depth[l.fromNode] = 1;
                    owner[l.fromNode] = c;
                    frontier.push_back(l.fromNode);
                }
        }
        int lanes = 0;
        for (size_t i = 0; i < frontier.size(); ++i) {
            const NodeId n = frontier[i];
            lanes = std::max(lanes, depth[n]);
            for (const shadergraph::Link& l : g.links) {
                if (l.toNode != n || placed.count(l.fromNode) || depth.count(l.fromNode)) continue;
                const Node* from = g.find(l.fromNode);
                if (!from || contextKind(from->type) != ContextKind::None || blockIds.count(l.fromNode)) continue;
                depth[l.fromNode] = depth[n] + 1;
                owner[l.fromNode] = owner[n];
                frontier.push_back(l.fromNode);
            }
        }
        const float contextX = columnX + static_cast<float>(lanes) * kLane;
        float y = 0.0f;
        std::map<NodeId, float> contextY;
        for (NodeId c : column) {
            if (placed.count(c)) continue;
            Node* n = g.find(c);
            n->x = contextX;
            n->y = y;
            contextY[c] = y;
            placed.insert(c);
            y += contextHeight(doc, c) + kGap;
        }
        bottom = std::max(bottom, y);
        // operators: in their lane, from the row of the context they feed, stacked downwards
        std::map<int, float> laneY;
        for (NodeId c : column)
            for (NodeId op : frontier) {
                if (owner[op] != c || placed.count(op)) continue;
                Node* n = g.find(op);
                const int d = depth[op];
                float& ly = laneY[d];
                ly = std::max(ly, contextY[c]);
                n->x = contextX - static_cast<float>(d) * kLane;
                n->y = ly;
                ly += operatorHeight(g, *n) + 24.0f;
                placed.insert(op);
            }
        for (const auto& [d, ly] : laneY) bottom = std::max(bottom, ly);
        columnX = contextX + kContextWidth + 120.0f;
    }
    // anything else (stray contexts, unlinked operators): a row below
    float x = 0.0f;
    for (Node& n : g.nodes) {
        if (placed.count(n.id) || blockIds.count(n.id)) continue;
        n.x = x;
        n.y = bottom + 80.0f;
        x += (contextKind(n.type) != ContextKind::None ? kContextWidth : kOperatorWidth) + 60.0f;
    }
    // notes: left of everything, top
    float noteY = 0.0f;
    for (shadergraph::Note& note : g.notes) {
        note.x = -note.w - 60.0f;
        note.y = noteY;
        noteY += note.h + 20.0f;
    }
}

// ------------------------------------------------------------------------------------ files

json toJson(const VfxDocument& doc) {
    json j;
    j["version"] = 1;
    j["graph"] = shadergraph::toJson(doc.graph);
    json blocks = json::object();
    for (const auto& [context, list] : doc.blocks)
        if (!list.empty()) blocks[std::to_string(context)] = list;
    j["blocks"] = std::move(blocks);
    return j;
}

bool fromJson(const json& j, VfxDocument& out, std::string* error) {
    if (!j.is_object() || !j.contains("graph")) {
        if (error) *error = "not a VFX Graph";
        return false;
    }
    VfxDocument doc;
    if (!shadergraph::fromJson(j["graph"], doc.graph, error)) return false;
    // shadergraph::fromJson adds the master nodes of a shader: an effect has none
    for (NodeId master : {doc.graph.master(true), doc.graph.master(false)})
        if (master != kNoNode) doc.graph.remove(master);
    // curves had an "Interpolation" beside them (Smooth or Linear); now it is part of the curve
    for (Node& n : doc.graph.nodes) {
        const auto old = n.choices.find("Interpolation");
        if (old == n.choices.end() || n.type.rfind("vfx.", 0) != 0) continue;
        const shadergraph::NodeDef* def = shadergraph::NodeLibrary::instance().find(n.type);
        if (def && old->second == 1)
            for (const shadergraph::OptionDef& o : def->options)
                if (o.name == "Curve") {
                    Curve curve = parseCurve(n.texts.count("Curve") ? n.texts["Curve"] : o.defaultText);
                    std::vector<std::pair<float, float>> points;
                    for (const CurveKey& k : curve.keys) points.emplace_back(k.time, k.value);
                    n.texts["Curve"] = formatCurve(Curve::lines(points));
                }
        n.choices.erase(old);
    }
    const json blocks = j.value("blocks", json::object());
    for (const auto& [key, list] : blocks.items()) {
        const NodeId context = static_cast<NodeId>(std::stoul(key));
        if (!doc.graph.find(context)) continue;
        for (const json& b : list)
            if (b.is_number_unsigned() && doc.graph.find(b.get<NodeId>())) doc.blocks[context].push_back(b.get<NodeId>());
    }
    out = std::move(doc);
    return true;
}

bool loadDocument(const std::filesystem::path& path, VfxDocument& out, std::string* error) {
    std::ifstream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    json j = json::parse(in, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = "not valid JSON: " + path.string();
        return false;
    }
    return fromJson(j, out, error);
}

bool saveDocument(const std::filesystem::path& path, const VfxDocument& doc, std::string* error) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    out << toJson(doc).dump(2);
    return static_cast<bool>(out);
}

// ------------------------------------------------------------------------------------ templates

namespace {

// Builds a template: contexts in a column per system, blocks with their values.
struct Builder {
    VfxDocument doc;
    float x = 0, y = 0;

    Node& node(NodeId id) { return *doc.graph.find(id); }
    NodeId context(const std::string& type) {
        const NodeId id = doc.addNode(type, x, y);
        y += 260.0f;
        return id;
    }
    void link(NodeId from, NodeId to, int input = 0, int output = 0) { doc.connect(from, output, to, input); }
    NodeId block(NodeId context, const std::string& type) { return doc.addBlock(context, type); }
    Builder& set(NodeId n, int input, std::array<float, 4> v) {
        node(n).values[input] = v;
        return *this;
    }
    Builder& choose(NodeId n, const std::string& option, int value) {
        Node& nd = node(n);
        nd.choices[option] = value;
        // ports may depend on choices (Set Attribute): defaults of the new ports
        std::vector<shadergraph::PortDef> ins, outs;
        shadergraph::NodeLibrary::instance().portsOf(nd, ins, outs, &doc.graph);
        nd.values.clear();
        for (size_t i = 0; i < ins.size(); ++i)
            if (ins[i].type != PortType::Texture2D) nd.values[static_cast<int>(i)] = ins[i].value;
        return *this;
    }
    Builder& text(NodeId n, const std::string& option, const std::string& value) {
        node(n).texts[option] = value;
        return *this;
    }
    // Set Attribute
    NodeId attribute(NodeId context, const char* attribute, int random, std::array<float, 4> a, std::array<float, 4> b = {}) {
        const NodeId n = block(context, "vfx.set");
        int index = 0;
        for (const Attribute& at : attributes()) {
            if (at.readOnly) continue;
            if (std::string(at.name) == attribute) break;
            ++index;
        }
        choose(n, "Attribute", index);
        choose(n, "Random", random);
        set(n, 0, a);
        if (random) set(n, 1, b);
        return n;
    }
    NodeId note(const std::string& text) {
        shadergraph::Note nt;
        nt.id = static_cast<uint32_t>(doc.graph.notes.size() + 1);
        nt.x = x - 260.0f;
        nt.y = 0;
        nt.w = 230;
        nt.h = 150;
        nt.text = text;
        doc.graph.notes.push_back(nt);
        return kNoNode;
    }
    // the usual chain: (Spawn ->) Initialize -> Update -> outputs
    struct System {
        NodeId spawn = kNoNode, init = kNoNode, update = kNoNode;
    };
    System system(const std::string& name, bool spawn = true, uint32_t capacity = 1024, bool world = false) {
        System s;
        y = 0;
        if (spawn) s.spawn = context("vfx.ctx.spawn");
        s.init = context("vfx.ctx.init");
        text(s.init, "Name", name).text(s.init, "Capacity", std::to_string(capacity));
        if (world) choose(s.init, "Space", 1);
        s.update = context("vfx.ctx.update");
        if (s.spawn) link(s.spawn, s.init);
        link(s.init, s.update);
        return s;
    }
    NodeId output(const System& s, const std::string& type) {
        const NodeId o = context(type);
        link(s.update, o);
        return o;
    }
    void nextColumn() { x += 420.0f; }
};

}  // namespace

const std::vector<TemplateInfo>& templates() {
    static const std::vector<TemplateInfo> t = {
        {Template::Simple, "Simple Loop", "Particles rising from a point and fading: the starting point for anything."},
        {Template::Fire, "Fire", "Flames (additive, turbulence, color over life) with a flickering particle light."},
        {Template::Smoke, "Smoke", "Lit, soft, sorted smoke puffs in world space that grow and fade."},
        {Template::Sparks, "Sparks", "Hot sparks stretched along their velocity, bouncing on the ground, each a tiny light."},
        {Template::Explosion, "Explosion (one-shot)", "A burst: fireball, debris with smoke trails (GPU events) and a flash of light. Plays once."},
        {Template::MagicOrb, "Magic Orb", "Particles swirling on a sphere around a pulsing light."},
        {Template::Rain, "Rain", "Rain in world space that splashes where it hits the scene (depth buffer collision + GPU events)."},
        {Template::Snow, "Snow", "Drifting snowflakes in world space that settle on the ground."},
        {Template::Fireflies, "Fireflies", "Glowing bugs wandering around, each a real light that fades in and out."},
        {Template::Fountain, "Fountain", "A water jet falling back and splashing on the ground."},
        {Template::Portal, "Portal", "A spinning ring of energy with a light in the middle."},
        {Template::Trails, "Trails", "Glowing comets on swirling paths, each drawing a ribbon trail (Output Particle Strip)."},
        {Template::Aura, "Aura", "Embers rising from the surface of the entity's model (put it on a character: follows its animation)."},
        {Template::Empty, "Empty", "Spawn, Initialize, Update and an Output, nothing in them."},
    };
    return t;
}

VfxDocument makeTemplate(Template which) {
    Builder b;
    Graph& g = b.doc.graph;
    auto rate = [&](NodeId spawn, float r) { b.set(b.block(spawn, "vfx.spawn.rate"), 0, {r, 0, 0, 0}); };
    auto lifetime = [&](NodeId init, float lo, float hi) { b.set(b.block(init, "vfx.init.lifetime"), 0, {lo, 0, 0, 0}).set(b.doc.blocks[init].back(), 1, {hi, 0, 0, 0}); };
    auto size = [&](NodeId ctx, float lo, float hi) { b.set(b.block(ctx, "vfx.init.size"), 0, {lo, 0, 0, 0}).set(b.doc.blocks[ctx].back(), 1, {hi, 0, 0, 0}); };
    auto colorOverLife = [&](NodeId ctx, const std::string& gradient, float intensity, int composition = 0) {
        const NodeId n = b.block(ctx, "vfx.life.color");
        b.text(n, "Gradient", gradient).set(n, 0, {intensity, 0, 0, 0});
        b.node(n).choices["Composition"] = composition;
        return n;
    };
    auto sizeOverLife = [&](NodeId ctx, const std::string& curve, float s, int composition) {
        const NodeId n = b.block(ctx, "vfx.life.size");
        b.text(n, "Curve", curve).set(n, 0, {s, 0, 0, 0});
        b.node(n).choices["Composition"] = composition;
        return n;
    };
    auto alphaOverLife = [&](NodeId ctx, const std::string& curve) {
        const NodeId n = b.block(ctx, "vfx.life.alpha");
        b.text(n, "Curve", curve);
        b.node(n).choices["Composition"] = 1;
        return n;
    };
    auto direction = [&](NodeId ctx, std::array<float, 4> dir, float spread, float lo, float hi) {
        const NodeId n = b.block(ctx, "vfx.vel.direction");
        b.set(n, 0, dir).set(n, 1, {spread, 0, 0, 0}).set(n, 2, {lo, 0, 0, 0}).set(n, 3, {hi, 0, 0, 0});
        return n;
    };
    auto ground = [&](NodeId update, float bounce, float friction) {
        const NodeId n = b.block(update, "vfx.col.plane");
        b.set(n, 2, {bounce, 0, 0, 0}).set(n, 3, {friction, 0, 0, 0});
        return n;
    };
    // Output quad: blend (0 additive, 1 alpha, 2 premultiplied, 3 opaque, 4 clip), lit, orientation
    auto quad = [&](const Builder::System& s, int blend, bool lit, int orientation = 0) {
        const NodeId o = b.output(s, "vfx.ctx.quad");
        b.node(o).choices["Blend"] = blend;
        b.node(o).choices["Lighting"] = lit ? 1 : 0;
        b.node(o).choices["Orientation"] = orientation;
        return o;
    };
    auto light = [&](const Builder::System& s, float lumens, float range) {
        const NodeId o = b.output(s, "vfx.ctx.light");
        b.set(o, 2, {lumens, 0, 0, 0}).set(o, 3, {range, 0, 0, 0});
        return o;
    };
    auto event = [&](const std::string& name, NodeId to, int input) {
        const NodeId e = g.add("vfx.ctx.event", b.x - 220.0f, -120.0f);
        b.text(e, "Name", name);
        b.link(e, to, input);
        return e;
    };

    switch (which) {
        case Template::Empty: {
            auto s = b.system("System");
            quad(s, 0, false);
            break;
        }
        case Template::Simple: {
            auto s = b.system("Particles");
            rate(s.spawn, 32);
            lifetime(s.init, 1.5f, 2.5f);
            direction(s.init, {0, 1, 0, 0}, 25, 1, 2.5f);
            size(s.init, 0.06f, 0.12f);
            b.set(b.block(s.init, "vfx.init.color"), 0, {0.45f, 0.75f, 1, 1}).set(b.doc.blocks[s.init].back(), 2, {2, 0, 0, 0});
            b.set(b.block(s.update, "vfx.force.turbulence"), 0, {0.6f, 0, 0, 0});
            const NodeId o = quad(s, 0, false);
            alphaOverLife(o, "0:0, 0.15:1, 0.7:1, 1:0");
            b.note("Spawn: how many, when. Initialize: where, how fast, how big, which color. Update: what happens over time. "
                   "Output: how it is drawn. Add blocks with the + of each context; values on blocks can come from operators "
                   "(right-click the canvas) or from blackboard properties (set per entity in VisualEffect).");
            break;
        }
        case Template::Fire: {
            auto s = b.system("Flames", true, 512);
            rate(s.spawn, 70);
            const NodeId circle = b.block(s.init, "vfx.pos.circle");
            b.set(circle, 1, {0.25f, 0, 0, 0}).set(circle, 2, {1, 0, 0, 0});
            lifetime(s.init, 0.6f, 1.1f);
            direction(s.init, {0, 1, 0, 0}, 10, 0.8f, 1.8f);
            size(s.init, 0.35f, 0.55f);
            const NodeId angle = b.block(s.init, "vfx.init.angle");
            b.set(angle, 1, {-60, 0, 0, 0}).set(angle, 2, {60, 0, 0, 0});
            const NodeId lift = b.block(s.update, "vfx.force.add");
            b.set(lift, 0, {0, 1.2f, 0, 0});
            const NodeId turb = b.block(s.update, "vfx.force.turbulence");
            b.set(turb, 0, {0.8f, 0, 0, 0}).set(turb, 1, {1.6f, 0, 0, 0}).set(turb, 5, {2.5f, 0, 0, 0});
            const NodeId o = quad(s, 0, false);
            colorOverLife(o, "0:1 0.95 0.7 1, 0.25:1 0.55 0.1 1, 0.6:0.8 0.18 0.02 0.8, 1:0.2 0.02 0 0", 3.0f);
            sizeOverLife(o, "0:0.5, 0.3:1, 1:0.15", 1, 1);
            b.text(o, "Soft Particles", "0.3");
            // the light of the fire: one long-lived particle, flickering
            b.nextColumn();
            auto glow = b.system("Glow", true, 4);
            b.set(b.block(glow.spawn, "vfx.spawn.burst"), 0, {1, 0, 0, 0});
            b.attribute(glow.init, "lifetime", 0, {1e9f, 0, 0, 0});
            b.attribute(glow.init, "position", 0, {0, 0.5f, 0, 0});
            b.attribute(glow.init, "color", 0, {1, 0.55f, 0.2f, 0});
            const NodeId l = light(glow, 900, 6);
            const NodeId flicker = g.add("vfx.op.noise3d", b.x - 330.0f, 820.0f);
            const NodeId time = g.add("vfx.op.time", b.x - 560.0f, 820.0f);
            const NodeId toVec = g.add("channel.combine", b.x - 450.0f, 920.0f);
            b.link(time, toVec, 0);
            b.link(toVec, flicker, 0, 1);
            b.set(flicker, 1, {6, 0, 0, 0});
            const NodeId remap = g.add("math.remap", b.x - 160.0f, 860.0f);
            b.link(flicker, remap, 0);
            b.set(remap, 1, {-1, 1, 0, 0}).set(remap, 2, {500, 1100, 0, 0});
            b.link(remap, l, 2);
            break;
        }
        case Template::Smoke: {
            auto s = b.system("Smoke", true, 256, true);
            rate(s.spawn, 10);
            const NodeId sphere = b.block(s.init, "vfx.pos.sphere");
            b.set(sphere, 1, {0.3f, 0, 0, 0});
            lifetime(s.init, 3.5f, 5.0f);
            direction(s.init, {0, 1, 0, 0}, 15, 0.5f, 1.0f);
            size(s.init, 0.7f, 1.0f);
            const NodeId angle = b.block(s.init, "vfx.init.angle");
            b.set(angle, 1, {-20, 0, 0, 0}).set(angle, 2, {20, 0, 0, 0});
            b.attribute(s.init, "color", 1, {0.55f, 0.55f, 0.55f, 0}, {0.75f, 0.75f, 0.75f, 0});
            b.set(b.block(s.update, "vfx.force.turbulence"), 0, {0.35f, 0, 0, 0});
            b.set(b.block(s.update, "vfx.force.drag"), 0, {0.3f, 0, 0, 0});
            const NodeId o = quad(s, 1, true);
            alphaOverLife(o, "0:0, 0.15:0.55, 0.6:0.4, 1:0");
            sizeOverLife(o, "0:0.5, 1:2.2", 1, 1);
            b.text(o, "Soft Particles", "0.6");
            b.set(o, 6, {0, 0, 0, 0}).set(o, 7, {0.1f, 0, 0, 0});
            break;
        }
        case Template::Sparks: {
            auto s = b.system("Sparks", true, 1024, true);
            rate(s.spawn, 45);
            b.set(b.block(s.init, "vfx.pos.sphere"), 1, {0.05f, 0, 0, 0});
            direction(s.init, {0, 1, 0, 0}, 55, 3, 7);
            lifetime(s.init, 0.5f, 1.3f);
            size(s.init, 0.02f, 0.035f);
            b.attribute(s.init, "color", 1, {1, 0.45f, 0.1f, 0}, {1, 0.8f, 0.4f, 0});
            b.block(s.update, "vfx.force.gravity");
            b.set(b.block(s.update, "vfx.force.drag"), 0, {0.4f, 0, 0, 0});
            ground(s.update, 0.35f, 0.3f);
            const NodeId o = quad(s, 0, false, 2);
            b.text(o, "Stretch", "0.06");
            colorOverLife(o, "0:1 1 1 1, 0.3:1 0.6 0.2 1, 1:0.6 0.1 0 0", 8.0f, 1);
            const NodeId l = light(s, 25, 1.2f);
            (void)l;
            break;
        }
        case Template::Explosion: {
            // fireball
            auto f = b.system("Fireball", true, 128);
            b.text(f.spawn, "Loop Duration", "2").text(f.spawn, "Loop Count", "1");
            b.set(b.block(f.spawn, "vfx.spawn.burst"), 0, {60, 0, 0, 0});
            const NodeId sph = b.block(f.init, "vfx.pos.sphere");
            b.set(sph, 1, {0.4f, 0, 0, 0}).set(sph, 4, {4, 0, 0, 0});
            lifetime(f.init, 0.6f, 1.1f);
            size(f.init, 0.9f, 1.6f);
            b.block(f.init, "vfx.init.angle");
            b.set(b.block(f.update, "vfx.force.drag"), 0, {3, 0, 0, 0});
            const NodeId lift = b.block(f.update, "vfx.force.add");
            b.set(lift, 0, {0, 3, 0, 0});
            const NodeId fo = quad(f, 0, false);
            colorOverLife(fo, "0:1 1 0.85 1, 0.2:1 0.6 0.15 1, 0.6:0.5 0.12 0.02 0.7, 1:0.1 0.05 0.05 0", 4.0f);
            sizeOverLife(fo, "0:0.4, 0.3:1, 1:1.4", 1, 1);
            // debris with smoke trails: a GPU event per debris particle into the trail system
            b.nextColumn();
            auto d = b.system("Debris", true, 256, true);
            b.text(d.spawn, "Loop Duration", "2").text(d.spawn, "Loop Count", "1");
            b.set(b.block(d.spawn, "vfx.spawn.burst"), 0, {70, 0, 0, 0});
            b.set(b.block(d.init, "vfx.pos.sphere"), 1, {0.3f, 0, 0, 0});
            direction(d.init, {0, 1, 0, 0}, 70, 6, 13);
            lifetime(d.init, 1.5f, 3.0f);
            size(d.init, 0.04f, 0.08f);
            b.attribute(d.init, "color", 0, {1, 0.6f, 0.2f, 0});
            b.block(d.update, "vfx.force.gravity");
            ground(d.update, 0.3f, 0.5f);
            const NodeId trigger = b.block(d.update, "vfx.trigger.rate");
            b.set(trigger, 0, {40, 0, 0, 0});
            const NodeId dout = quad(d, 0, false, 2);
            colorOverLife(dout, "0:1 1 1 1, 1:1 0.3 0.05 0", 6.0f, 1);
            b.nextColumn();
            Builder::System t;
            b.y = 0;
            t.init = b.context("vfx.ctx.init");
            b.text(t.init, "Name", "Trails").text(t.init, "Capacity", "8192");
            b.choose(t.init, "Space", 1);
            t.update = b.context("vfx.ctx.update");
            b.link(t.init, t.update);
            b.link(trigger, t.init);
            lifetime(t.init, 0.4f, 0.8f);
            size(t.init, 0.08f, 0.14f);
            b.attribute(t.init, "velocity", 0, {0, 0.3f, 0, 0});
            b.attribute(t.init, "color", 0, {0.35f, 0.33f, 0.3f, 0});
            const NodeId to = quad(t, 1, true);
            alphaOverLife(to, "0:0.5, 1:0");
            sizeOverLife(to, "0:0.6, 1:1.8", 1, 1);
            // flash
            b.nextColumn();
            auto fl = b.system("Flash", true, 4);
            b.text(fl.spawn, "Loop Duration", "2").text(fl.spawn, "Loop Count", "1");
            b.set(b.block(fl.spawn, "vfx.spawn.burst"), 0, {1, 0, 0, 0});
            b.attribute(fl.init, "lifetime", 0, {0.35f, 0, 0, 0});
            b.attribute(fl.init, "position", 0, {0, 0.8f, 0, 0});
            b.attribute(fl.init, "color", 0, {1, 0.7f, 0.35f, 0});
            alphaOverLife(fl.update, "0:1, 1:0");
            b.node(b.doc.blocks[fl.update].back()).choices["Composition"] = 0;
            light(fl, 40000, 14);
            break;
        }
        case Template::MagicOrb: {
            auto s = b.system("Orb", true, 2048);
            rate(s.spawn, 140);
            const NodeId sph = b.block(s.init, "vfx.pos.sphere");
            b.set(sph, 0, {0, 1, 0, 0}).set(sph, 1, {0.6f, 0, 0, 0}).set(sph, 2, {0, 0, 0, 0});
            lifetime(s.init, 1.0f, 2.0f);
            size(s.init, 0.02f, 0.05f);
            b.attribute(s.init, "color", 1, {0.2f, 0.8f, 1, 0}, {0.7f, 0.3f, 1, 0});
            b.attribute(s.init, "velocity", 0, {0, 0, 0, 0});
            const NodeId vortex = b.block(s.update, "vfx.force.vortex");
            b.set(vortex, 0, {0, 1, 0, 0}).set(vortex, 2, {2.5f, 0, 0, 0}).set(vortex, 3, {0, 0, 0, 0});
            const NodeId conform = b.block(s.update, "vfx.force.conform");
            b.set(conform, 0, {0, 1, 0, 0}).set(conform, 1, {0.6f, 0, 0, 0});
            b.set(b.block(s.update, "vfx.force.turbulence"), 0, {0.4f, 0, 0, 0});
            const NodeId o = quad(s, 0, false);
            alphaOverLife(o, "0:0, 0.2:1, 0.8:1, 1:0");
            const NodeId mul = b.block(o, "vfx.out.color");
            b.set(mul, 1, {5, 0, 0, 0});
            // the light inside: one particle, pulsing
            b.nextColumn();
            auto glow = b.system("Glow", true, 4);
            b.set(b.block(glow.spawn, "vfx.spawn.burst"), 0, {1, 0, 0, 0});
            b.attribute(glow.init, "lifetime", 0, {1e9f, 0, 0, 0});
            b.attribute(glow.init, "position", 0, {0, 1, 0, 0});
            b.attribute(glow.init, "color", 0, {0.45f, 0.6f, 1, 0});
            const NodeId l = light(glow, 1200, 7);
            const NodeId osc = g.add("vfx.op.oscillator", b.x - 300.0f, 820.0f);
            b.set(osc, 1, {0.7f, 0, 0, 0}).set(osc, 2, {400, 0, 0, 0}).set(osc, 4, {1000, 0, 0, 0});
            b.link(osc, l, 2);
            break;
        }
        case Template::Rain: {
            auto s = b.system("Rain", true, 16384, true);
            rate(s.spawn, 1500);
            const NodeId box = b.block(s.init, "vfx.pos.box");
            b.set(box, 0, {0, 12, 0, 0}).set(box, 1, {24, 0.2f, 24, 0});
            b.attribute(s.init, "velocity", 1, {-0.3f, -13, -0.3f, 0}, {0.3f, -15, 0.3f, 0});
            b.attribute(s.init, "lifetime", 0, {2.5f, 0, 0, 0});
            b.attribute(s.init, "size", 0, {0.015f, 0, 0, 0});
            b.attribute(s.init, "alpha", 0, {0.45f, 0, 0, 0});
            b.attribute(s.init, "color", 0, {0.75f, 0.8f, 0.9f, 0});
            const NodeId col = b.block(s.update, "vfx.col.depth");
            b.set(col, 2, {1, 0, 0, 0});  // a hit ends the drop
            const NodeId splash = b.block(s.update, "vfx.trigger.collide");
            b.set(splash, 0, {3, 0, 0, 0});
            const NodeId o = quad(s, 1, false, 2);
            b.text(o, "Stretch", "0.025");
            b.choose(o, "Sort", 2);
            b.text(o, "Soft Particles", "0");
            b.nextColumn();
            Builder::System t;
            b.y = 0;
            t.init = b.context("vfx.ctx.init");
            b.text(t.init, "Name", "Splashes").text(t.init, "Capacity", "8192");
            b.choose(t.init, "Space", 1);
            t.update = b.context("vfx.ctx.update");
            b.link(t.init, t.update);
            b.link(splash, t.init);
            direction(t.init, {0, 1, 0, 0}, 50, 1, 2.2f);
            lifetime(t.init, 0.2f, 0.4f);
            b.attribute(t.init, "size", 0, {0.012f, 0, 0, 0});
            b.attribute(t.init, "color", 0, {0.8f, 0.85f, 0.95f, 0});
            b.block(t.update, "vfx.force.gravity");
            const NodeId so = quad(t, 1, false, 2);
            alphaOverLife(so, "0:0.6, 1:0");
            b.choose(so, "Sort", 2);
            b.text(so, "Soft Particles", "0");
            break;
        }
        case Template::Snow: {
            auto s = b.system("Snow", true, 8192, true);
            rate(s.spawn, 350);
            const NodeId box = b.block(s.init, "vfx.pos.box");
            b.set(box, 0, {0, 9, 0, 0}).set(box, 1, {24, 0.2f, 24, 0});
            b.attribute(s.init, "velocity", 1, {-0.3f, -0.8f, -0.3f, 0}, {0.3f, -1.4f, 0.3f, 0});
            lifetime(s.init, 10, 14);
            size(s.init, 0.03f, 0.06f);
            const NodeId turb = b.block(s.update, "vfx.force.turbulence");
            b.set(turb, 0, {0.35f, 0, 0, 0}).set(turb, 1, {0.4f, 0, 0, 0}).set(turb, 6, {0, -0.2f, 0, 0});
            const NodeId lift = b.block(s.update, "vfx.force.add");
            b.set(lift, 0, {0, -1, 0, 0});
            const NodeId g0 = ground(s.update, 0, 1);
            b.set(g0, 4, {0.6f, 0, 0, 0});
            const NodeId o = quad(s, 1, false);
            alphaOverLife(o, "0:0, 0.05:1, 0.9:1, 1:0");
            b.choose(o, "Sort", 2);
            b.choose(o, "Shape", 2);
            break;
        }
        case Template::Fireflies: {
            auto s = b.system("Fireflies", true, 64);
            rate(s.spawn, 5);
            const NodeId box = b.block(s.init, "vfx.pos.box");
            b.set(box, 0, {0, 1.2f, 0, 0}).set(box, 1, {8, 2, 8, 0});
            lifetime(s.init, 4, 7);
            b.attribute(s.init, "size", 0, {0.04f, 0, 0, 0});
            b.attribute(s.init, "color", 1, {0.7f, 1, 0.2f, 0}, {1, 0.85f, 0.2f, 0});
            const NodeId turb = b.block(s.update, "vfx.force.turbulence");
            b.set(turb, 0, {0.6f, 0, 0, 0}).set(turb, 1, {0.5f, 0, 0, 0});
            alphaOverLife(s.update, "0:0, 0.25:1, 0.75:1, 1:0");
            b.node(b.doc.blocks[s.update].back()).choices["Composition"] = 0;
            const NodeId o = quad(s, 0, false);
            b.set(b.block(o, "vfx.out.color"), 1, {10, 0, 0, 0});
            light(s, 50, 2.5f);
            break;
        }
        case Template::Fountain: {
            auto s = b.system("Water", true, 4096, true);
            rate(s.spawn, 220);
            const NodeId cone = b.block(s.init, "vfx.pos.cone");
            b.set(cone, 0, {0.05f, 0, 0, 0}).set(cone, 1, {0.15f, 0, 0, 0}).set(cone, 2, {0.1f, 0, 0, 0}).set(cone, 4, {6.5f, 0, 0, 0});
            lifetime(s.init, 2.0f, 2.5f);
            size(s.init, 0.04f, 0.07f);
            b.attribute(s.init, "color", 0, {0.75f, 0.85f, 1, 0});
            b.block(s.update, "vfx.force.gravity");
            const NodeId g0 = ground(s.update, 0.15f, 0.2f);
            b.set(g0, 4, {0.5f, 0, 0, 0});
            const NodeId splash = b.block(s.update, "vfx.trigger.collide");
            b.set(splash, 0, {1, 0, 0, 0});
            const NodeId o = quad(s, 1, true, 2);
            b.text(o, "Stretch", "0.03");
            b.set(o, 3, {0.7f, 0, 0, 0}).set(o, 7, {0.9f, 0, 0, 0});
            b.nextColumn();
            Builder::System t;
            b.y = 0;
            t.init = b.context("vfx.ctx.init");
            b.text(t.init, "Name", "Splashes").text(t.init, "Capacity", "4096");
            b.choose(t.init, "Space", 1);
            t.update = b.context("vfx.ctx.update");
            b.link(t.init, t.update);
            b.link(splash, t.init);
            direction(t.init, {0, 1, 0, 0}, 60, 0.8f, 1.8f);
            lifetime(t.init, 0.25f, 0.5f);
            size(t.init, 0.02f, 0.04f);
            b.attribute(t.init, "color", 0, {0.85f, 0.9f, 1, 0});
            b.block(t.update, "vfx.force.gravity");
            const NodeId so = quad(t, 1, true);
            alphaOverLife(so, "0:0.8, 1:0");
            break;
        }
        case Template::Portal: {
            auto s = b.system("Ring", true, 4096);
            rate(s.spawn, 400);
            const NodeId torus = b.block(s.init, "vfx.pos.torus");
            b.set(torus, 0, {0, 1.5f, 0, 0}).set(torus, 1, {1.2f, 0, 0, 0}).set(torus, 2, {0.12f, 0, 0, 0});
            lifetime(s.init, 0.8f, 1.6f);
            size(s.init, 0.03f, 0.07f);
            b.attribute(s.init, "color", 1, {0.6f, 0.2f, 1, 0}, {0.2f, 0.5f, 1, 0});
            b.attribute(s.init, "velocity", 0, {0, 0, 0, 0});
            const NodeId vortex = b.block(s.update, "vfx.force.vortex");
            b.set(vortex, 0, {0, 1.5f, 0, 0}).set(vortex, 2, {4, 0, 0, 0}).set(vortex, 3, {0.5f, 0, 0, 0});
            b.set(b.block(s.update, "vfx.force.turbulence"), 0, {0.25f, 0, 0, 0});
            const NodeId o = quad(s, 0, false);
            alphaOverLife(o, "0:0, 0.2:1, 1:0");
            b.set(b.block(o, "vfx.out.color"), 1, {6, 0, 0, 0});
            b.nextColumn();
            auto glow = b.system("Glow", true, 4);
            b.set(b.block(glow.spawn, "vfx.spawn.burst"), 0, {1, 0, 0, 0});
            b.attribute(glow.init, "lifetime", 0, {1e9f, 0, 0, 0});
            b.attribute(glow.init, "position", 0, {0, 1.5f, 0, 0});
            b.attribute(glow.init, "color", 0, {0.55f, 0.35f, 1, 0});
            light(glow, 2000, 8);
            break;
        }
        case Template::Aura: {
            auto s = b.system("Embers", true, 2048, true);
            rate(s.spawn, 120);
            const NodeId mesh = b.block(s.init, "vfx.pos.mesh");
            b.choose(mesh, "Source", 1);
            b.set(mesh, 0, {0.02f, 0, 0, 0}).set(mesh, 1, {0.15f, 0, 0, 0});
            lifetime(s.init, 0.6f, 1.4f);
            size(s.init, 0.02f, 0.05f);
            b.attribute(s.init, "color", 1, {1, 0.45f, 0.1f, 0}, {1, 0.8f, 0.3f, 0});
            b.set(b.block(s.update, "vfx.force.add"), 0, {0, 1.2f, 0, 0});
            b.set(b.block(s.update, "vfx.force.turbulence"), 0, {0.8f, 0, 0, 0});
            const NodeId o = quad(s, 0, false);
            alphaOverLife(o, "0:0, 0.15:1, 0.7:1, 1:0");
            b.set(b.block(o, "vfx.out.color"), 1, {5, 0, 0, 0});
            break;
        }
        case Template::Trails: {
            auto s = b.system("Comets", true, 128, true);
            rate(s.spawn, 5);
            lifetime(s.init, 2.0f, 3.0f);
            direction(s.init, {0, 1, 0, 0}, 70, 2.5f, 4.5f);
            size(s.init, 0.1f, 0.16f);
            b.attribute(s.init, "color", 1, {0.25f, 0.6f, 1, 0}, {0.85f, 0.35f, 1, 0});
            const NodeId turb = b.block(s.update, "vfx.force.turbulence");
            b.set(turb, 0, {4, 0, 0, 0}).set(turb, 1, {0.35f, 0, 0, 0});
            b.set(b.block(s.update, "vfx.force.drag"), 0, {0.6f, 0, 0, 0});
            alphaOverLife(s.update, "0:1, 0.75:1, 1:0");
            b.node(b.doc.blocks[s.update].back()).choices["Composition"] = 0;
            const NodeId head = quad(s, 0, false);
            b.set(b.block(head, "vfx.out.color"), 1, {6, 0, 0, 0});
            const NodeId trail = b.output(s, "vfx.ctx.strip");
            b.text(trail, "Points", "32").text(trail, "Sample Interval", "0.02").text(trail, "Trail Time", "0.6");
            b.set(trail, 5, {0.8f, 0, 0, 0});
            b.set(b.block(trail, "vfx.out.color"), 1, {3, 0, 0, 0});
            break;
        }
    }
    // blackboard: nothing exposed by default; the view starts at the first column
    g.viewX = 280.0f;
    g.viewY = 60.0f;
    g.zoom = 0.8f;
    arrange(b.doc);
    return b.doc;
}

}  // namespace me::vfxgraph
