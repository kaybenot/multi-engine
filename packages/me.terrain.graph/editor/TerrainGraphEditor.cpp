#include "TerrainGraphEditor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainGenerator.h"
#include "me/world/World.h"

namespace me::terraingraph {
using json = nlohmann::json;
using editor::tr;
using editor::trf;

namespace {

constexpr const char* kClipboardTag = "MultiEngineTerrainGraph:";
constexpr uint32_t kResolutions[] = {65, 129, 257};
constexpr int kAtlas = 1024;  // thumbnails: kAtlas / kThumbnail slots per side
constexpr float kField = 46.0f;
constexpr float kBody = 70.0f;

ImU32 portColor(PortType t, int alpha = 255) {
    using editor::ui::Port;
    const Port port = t == PortType::Mask ? Port::Mask : t == PortType::Curve ? Port::Curve : Port::Scalar;
    return editor::ui::portColor(port, static_cast<float>(alpha) / 255.0f);
}

// The header of a node, by its category (the title on it is drawn in Role::OnFill).
ImU32 headerColor(const NodeDef* def) {
    using editor::ui::Hue;
    using editor::ui::hueFill;
    if (!def) return hueFill(Hue::Red);
    const std::string& c = def->category;
    if (c == "Input") return hueFill(Hue::Blue);
    if (c == "Generators") return hueFill(Hue::Amber);
    if (c == "Math") return hueFill(Hue::Green);
    if (c == "Filters") return hueFill(Hue::Teal);
    if (c == "Erosion") return hueFill(Hue::Violet);
    if (c == "Masks") return hueFill(Hue::Yellow);
    if (c == "Output") return hueFill(Hue::Coral);
    return hueFill(Hue::Gray);
}

bool isHeightmapFile(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".raw" || ext == ".r16" || ext == ".png";
}

// Bilinear copy of a square grid to another size (the current generated layer at the preview's resolution).
std::vector<float> resampled(const std::vector<float>& src, uint32_t from, uint32_t to) {
    std::vector<float> out(size_t{to} * to);
    const float scale = static_cast<float>(from - 1) / static_cast<float>(to - 1);
    for (uint32_t z = 0; z < to; ++z)
        for (uint32_t x = 0; x < to; ++x) {
            const float fx = static_cast<float>(x) * scale, fz = static_cast<float>(z) * scale;
            const uint32_t x0 = std::min(static_cast<uint32_t>(fx), from - 2), z0 = std::min(static_cast<uint32_t>(fz), from - 2);
            const float tx = fx - static_cast<float>(x0), tz = fz - static_cast<float>(z0);
            const float a = src[size_t{z0} * from + x0], b = src[size_t{z0} * from + x0 + 1], c = src[size_t{z0 + 1} * from + x0], d = src[size_t{z0 + 1} * from + x0 + 1];
            out[size_t{z} * to + x] = (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
        }
    return out;
}

int resizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = s->data();
    }
    return 0;
}

bool inputString(const char* label, std::string& s) {
    return ImGui::InputText(label, s.data(), s.capacity() + 1, ImGuiInputTextFlags_CallbackResize, resizeCallback, &s);
}

}  // namespace

// ==================================================================================== lifetime

TerrainGraphEditor::TerrainGraphEditor(editor::EditorContext& context, AssetId asset) : context_(context), asset_(asset) {
    if (const AssetInfo* info = context_.assets().find(asset)) {
        path_ = info->path;
        name_ = editor::pathToUtf8(info->path.stem());
    }
    windowId_ = "###tg" + AssetDatabase::idToString(asset);
    AssetDatabase* assets = &context_.assets();
    worker_.setFileResolver([assets](const std::string& id) {
        const AssetInfo* info = assets->find(AssetDatabase::idFromString(id));
        return info ? info->path : std::filesystem::path();
    });
    thumbnails_ = std::make_unique<GraphImage>(kAtlas, kAtlas);
    view_ = std::make_unique<GraphImage>(kViewSize, kViewSize);
}

TerrainGraphEditor::~TerrainGraphEditor() { stopLivePreview(); }

bool TerrainGraphEditor::load(std::string* error) {
    if (!loadGraph(path_, graph_, error)) return false;
    undo_.reset();
    revision_ = savedRevision_ = 1;
    requestPreview();
    previewAt_ = 0.0;  // right away
    return true;
}

bool TerrainGraphEditor::save() {
    commitUndo();
    std::string error;
    if (!saveGraph(path_, graph_, &error)) {
        logError("{}", trf("Cannot save {}: {}", name_, error));
        return false;
    }
    savedRevision_ = revision_;
    logInfo("{}", trf("Terrain graph saved: {}", name_));
    if (TerrainGeneratorHost* host = TerrainGenerators::instance().host()) {
        stopLivePreview();
        host->sourceSaved(asset_);  // terrains that regenerate on save
    }
    return true;
}

void TerrainGraphEditor::filesChanged() {
    worker_.clearFiles();
    requestPreview();
}

// ==================================================================================== edits

void TerrainGraphEditor::changed() {
    ++revision_;
    undo_.changed();
    requestPreview();
}

void TerrainGraphEditor::commitUndo() { undo_.commit(); }

void TerrainGraphEditor::restore(json doc) {
    const editor::CanvasView v = view();
    fromJson(doc, graph_);
    setView(v);
    canvas_.selection().clear();
    ++revision_;
    requestPreview();
}

void TerrainGraphEditor::requestUndo() { undo_.undo(); }

void TerrainGraphEditor::requestRedo() { undo_.redo(); }

NodeId TerrainGraphEditor::addNode(const std::string& type, ImVec2 at) {
    const NodeId id = graph_.add(type, at.x, at.y);
    canvas_.selection() = {id};
    changed();
    return id;
}

void TerrainGraphEditor::deleteNodes(const std::set<editor::CanvasNodeId>& nodes) {
    bool any = false;
    for (NodeId id : std::set<NodeId>(nodes))
        if (graph_.find(id)) {
            graph_.remove(id);
            any = true;
        }
    canvas_.selection().clear();
    if (any) changed();
}

void TerrainGraphEditor::copyNodes(const std::set<editor::CanvasNodeId>& nodes) {
    Graph part;
    for (NodeId id : nodes)
        if (const Node* n = graph_.find(id)) part.nodes.push_back(*n);
    for (const Link& l : graph_.links)
        if (nodes.count(l.fromNode) && nodes.count(l.toNode)) part.links.push_back(l);
    if (!part.nodes.empty()) editor::copyGraphClipboard(kClipboardTag, toJson(part));
}

std::set<editor::CanvasNodeId> TerrainGraphEditor::paste(float x, float y) {
    json j;
    Graph part;
    if (!editor::readGraphClipboard(kClipboardTag, j) || !fromJson(j, part) || part.nodes.empty()) return {};
    float minX = 1e9f, minY = 1e9f;
    for (const Node& n : part.nodes) minX = std::min(minX, n.x), minY = std::min(minY, n.y);
    const bool hasHeightOutput = std::any_of(graph_.nodes.begin(), graph_.nodes.end(), [](const Node& n) { return n.type == "output.height"; });
    std::map<NodeId, NodeId> remap;
    std::set<editor::CanvasNodeId> added;
    for (const Node& n : part.nodes) {
        if (n.type == "output.height" && hasHeightOutput) continue;  // one per graph
        Node copy = n;
        copy.id = graph_.nextId++;
        copy.x = x + (n.x - minX);
        copy.y = y + (n.y - minY);
        remap[n.id] = copy.id;
        added.insert(copy.id);
        graph_.nodes.push_back(std::move(copy));
    }
    for (const Link& l : part.links)
        if (remap.count(l.fromNode) && remap.count(l.toNode)) graph_.links.push_back({remap[l.fromNode], l.fromPort, remap[l.toNode], l.toPort});
    if (!added.empty()) changed();
    return added;
}

// ==================================================================================== canvas

void TerrainGraphEditor::canvasNodes(std::vector<editor::CanvasNode>& nodes) {
    optionParams_.clear();
    for (const Node& node : graph_.nodes) {
        const NodeDef* def = NodeLibrary::instance().find(node.type);
        editor::CanvasNode& n = nodes.emplace_back();
        n.id = node.id;
        n.x = node.x;
        n.y = node.y;
        n.header = headerColor(def);
        n.marked = viewNode_ == node.id;
        if (auto e = errors_.find(node.id); e != errors_.end()) n.error = e->second;
        if (!def) {
            n.title = node.type;
            n.error = trf("Unknown node type: {}", node.type);
            continue;
        }
        n.title = def->name;
        if (node.type == "output.mask") {
            auto it = node.texts.find("Name");
            n.title += ": " + (it != node.texts.end() ? it->second : std::string());
        }
        n.description = def->description;
        for (const ParamDef& p : def->params)
            if (p.kind == ParamKind::Choice) {
                optionParams_[node.id].push_back(&p);
                n.options.push_back(p.name);
            }
        for (size_t i = 0; i < def->inputs.size(); ++i) {
            editor::CanvasPort& p = n.ins.emplace_back();
            p.name = def->inputs[i].name;
            p.color = portColor(def->inputs[i].type);
            p.connected = graph_.linkTo(node.id, static_cast<int>(i)) != nullptr;
            p.inlineWidth = def->inputs[i].type == PortType::Curve ? 0.0f : kField;
        }
        for (size_t i = 0; i < def->outputs.size(); ++i) {
            editor::CanvasPort& p = n.outs.emplace_back();
            p.name = def->outputs[i].name;
            p.color = portColor(def->outputs[i].type);
            for (const Link& l : graph_.links)
                if (l.fromNode == node.id && l.fromPort == static_cast<int>(i)) p.connected = true;
        }
        n.minWidth = 150.0f;
        if (node.thumbnail && hasThumbnail_.count(node.id)) n.bodyHeight = kBody;
    }
}

void TerrainGraphEditor::canvasLinks(std::vector<editor::CanvasLink>& links) {
    for (const Link& l : graph_.links) {
        const Node* from = graph_.find(l.fromNode);
        const NodeDef* def = from ? NodeLibrary::instance().find(from->type) : nullptr;
        const PortType t = def && l.fromPort < static_cast<int>(def->outputs.size()) ? def->outputs[static_cast<size_t>(l.fromPort)].type : PortType::Field;
        links.push_back({{l.fromNode, l.fromPort, true}, {l.toNode, l.toPort, false}, portColor(t)});
    }
}

void TerrainGraphEditor::drawNodeWidgets(const editor::CanvasNode& cn, const editor::CanvasNodeLayout& l, float z) {
    Node* node = graph_.find(cn.id);
    const NodeDef* def = node ? NodeLibrary::instance().find(node->type) : nullptr;
    if (!node || !def) return;
    // the thumbnail
    if (cn.bodyHeight > 0.0f) {
        auto slot = slots_.find(node->id);
        if (slot != slots_.end()) {
            const float side = std::min(l.bodyMax.y - l.bodyMin.y, l.bodyMax.x - l.bodyMin.x) - 4.0f * z;
            const ImVec2 at(l.bodyMin.x + (l.bodyMax.x - l.bodyMin.x - side) * 0.5f, l.bodyMin.y + 2.0f * z);
            const int per = kAtlas / kThumbnail, sx = slot->second % per * kThumbnail, sy = slot->second / per * kThumbnail;
            ImGui::GetWindowDrawList()->AddImage(thumbnails_->texture(), at, ImVec2(at.x + side, at.y + side), thumbnails_->uv(sx, sy),
                                                 thumbnails_->uv(sx + kThumbnail, sy + kThumbnail));
        }
    }
    if (z < 0.45f) return;
    bool c = false;
    const auto& options = optionParams_[node->id];
    for (size_t i = 0; i < options.size() && i < l.optionWidgets.size(); ++i) {
        const ParamDef& p = *options[i];
        ImGui::SetCursorScreenPos(ImVec2(l.optionWidgets[i].x, l.optionWidgets[i].y - ImGui::GetFrameHeight() * 0.5f));
        ImGui::SetNextItemWidth(l.optionWidths[i]);
        ImGui::PushID(p.name.c_str());
        int v = std::clamp(static_cast<int>(graph_.value(*node, p.name) + 0.5f), 0, static_cast<int>(p.choices.size()) - 1);
        if (ImGui::BeginCombo("##o", p.choices[static_cast<size_t>(v)].c_str())) {
            for (size_t k = 0; k < p.choices.size(); ++k)
                if (ImGui::Selectable(p.choices[k].c_str(), static_cast<int>(k) == v)) {
                    node->values[p.name] = static_cast<float>(k);
                    c = true;
                }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    }
    for (size_t i = 0; i < def->inputs.size() && i < cn.ins.size(); ++i) {
        if (cn.ins[i].connected || def->inputs[i].type == PortType::Curve) continue;
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorScreenPos(ImVec2(l.inValues[i].x, l.inValues[i].y - ImGui::GetFrameHeight() * 0.5f));
        ImGui::SetNextItemWidth((kField - 2.0f) * z);
        float v = graph_.value(*node, def->inputs[i].name);
        if (ImGui::DragFloat("##v", &v, 0.01f, 0.0f, 0.0f, "%.3g")) {
            node->values[def->inputs[i].name] = v;
            c = true;
        }
        ImGui::PopID();
    }
    if (c) changed();
}

void TerrainGraphEditor::moveNodes(const std::set<editor::CanvasNodeId>& nodes, float dx, float dy) {
    for (NodeId id : nodes)
        if (Node* n = graph_.find(id)) n->x += dx, n->y += dy;
    undo_.changed();
    ++revision_;  // positions are saved too (no preview needed)
}

void TerrainGraphEditor::bringToFront(editor::CanvasNodeId node) {
    auto it = std::find_if(graph_.nodes.begin(), graph_.nodes.end(), [&](const Node& n) { return n.id == node; });
    if (it != graph_.nodes.end()) std::rotate(it, it + 1, graph_.nodes.end());
}

bool TerrainGraphEditor::connect(editor::CanvasPin output, editor::CanvasPin input) {
    std::string why;
    if (graph_.connect(output.node, output.port, input.node, input.port, &why)) {
        changed();
        return true;
    }
    if (!why.empty()) logWarn("{}", trf("Cannot connect: {}", why));
    return false;
}

editor::CanvasPin TerrainGraphEditor::detachInput(editor::CanvasPin input) {
    const Link* l = graph_.linkTo(input.node, input.port);
    if (!l) return {};
    const editor::CanvasPin from{l->fromNode, l->fromPort, true};
    graph_.disconnectInput(input.node, input.port);
    changed();
    return from;
}

void TerrainGraphEditor::deleteLink(const editor::CanvasLink& link) {
    const auto it = std::find_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) {
        return l.fromNode == link.from.node && l.fromPort == link.from.port && l.toNode == link.to.node && l.toPort == link.to.port;
    });
    if (it == graph_.links.end()) return;
    graph_.links.erase(it);
    changed();
}

void TerrainGraphEditor::disconnectNodes(const std::set<editor::CanvasNodeId>& nodes) {
    graph_.links.erase(std::remove_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return nodes.count(l.fromNode) || nodes.count(l.toNode); }),
                       graph_.links.end());
    changed();
}

void TerrainGraphEditor::nodeMenu(const std::set<editor::CanvasNodeId>& selection) {
    if (selection.size() != 1) return;
    Node* n = graph_.find(*selection.begin());
    if (!n) return;
    if (ImGui::MenuItem(tr("Show in the 2D View"), nullptr, viewNode_ == n->id)) {
        viewNode_ = n->id;
        requestPreview();
    }
    if (ImGui::MenuItem(tr("Thumbnail"), nullptr, n->thumbnail)) {
        n->thumbnail = !n->thumbnail;
        changed();
    }
}

// ==================================================================================== window

bool TerrainGraphEditor::draw() {
    pollPreview();
    // the 2D view follows the selected node
    if (canvas_.selection().size() == 1 && *canvas_.selection().begin() != viewNode_) {
        viewNode_ = *canvas_.selection().begin();
        requestPreview();
        previewAt_ = 0.0;
    }
    ImGui::SetNextWindowSize(ImVec2(1280, 760), ImGuiCond_FirstUseEver);
    if (focusRequested_) {
        ImGui::SetNextWindowFocus();
        focusRequested_ = false;
    }
    const std::string title = std::string(tr("Terrain Graph")) + ": " + name_ + (dirty() ? " *" : "") + windowId_;
    bool open = true;
    const bool visible = ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    undo_.setTitle(std::string(tr("Terrain Graph")) + ": " + name_);
    editor::undoService().bind(undo_);
    focused_ = visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!open) {
        if (dirty()) closePrompt_ = true;
        else open_ = false;
    }
    if (visible) {
        drawToolbar();
        ImGui::BeginChild("side", ImVec2(300.0f, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders);
        drawInspector();
        ImGui::EndChild();
        ImGui::SameLine(0, 2);
        editor::CanvasView v = view();
        canvas_.draw(*this, v, focused_);
        setView(v);
    }
    ImGui::End();
    drawSearchPopup();
    drawClosePrompt();
    if (undo_.pending() && !ImGui::IsAnyItemActive() && !canvas_.interacting()) commitUndo();
    if (!open_) stopLivePreview();
    return open_;
}

void TerrainGraphEditor::drawToolbar() {
    if (me::editor::ui::button(tr("Save"))) save();
    ImGui::SameLine();
    ImGui::BeginDisabled(!undo_.canUndo());
    if (me::editor::ui::button(tr("Undo"))) requestUndo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!undo_.canRedo());
    if (me::editor::ui::button(tr("Redo"))) requestRedo();
    ImGui::EndDisabled();
    ImGui::SameLine(0, 16);
    // the terrain the previews are for
    TerrainGeneratorHost* host = TerrainGenerators::instance().host();
    const Target t = target();
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::BeginCombo("##terrain", t.name.c_str())) {
        if (ImGui::Selectable(tr("The selected terrain"), chosenTerrain_ == 0)) {
            chosenTerrain_ = 0;
            requestPreview();
        }
        if (host)
            for (const GeneratedTerrain& g : host->terrains(0))
                if (ImGui::Selectable((g.name + "##" + std::to_string(g.entity)).c_str(), chosenTerrain_ == g.entity)) {
                    chosenTerrain_ = g.entity;
                    requestPreview();
                }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tr("Where the previews are computed: its position, size and seed (without a terrain: 1 km around the origin)."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    const char* resolutions[] = {"65", "129", "257"};
    if (ImGui::Combo("##resolution", &resolutionIndex_, resolutions, 3)) requestPreview();
    ImGui::SetItemTooltip("%s", tr("Samples per side of the previews (Generate always uses the terrain's own resolution)."));
    ImGui::SameLine();
    ImGui::BeginDisabled(!t.entity);
    bool live = live_;
    if (ImGui::Checkbox(tr("Live Preview"), &live)) {
        live_ = live;
        if (live_) requestPreview();
        else stopLivePreview();
    }
    ImGui::SetItemTooltip("%s", tr("Shows the preview on the terrain in the scene (nothing is kept: Generate keeps it)."));
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Hillshade"), &hillshade_)) requestPreview();
    ImGui::SameLine(0, 16);
    if (me::editor::ui::button(tr("Generate"))) generateTerrains();
    ImGui::SetItemTooltip("%s", tr("Generates every terrain that uses this graph, at full resolution (one undo step each)."));
    ImGui::SameLine();
    ImGui::BeginDisabled(!host || !host->selectedTerrain());
    if (me::editor::ui::button(tr("Use on Selected Terrain"))) {
        World& world = context_.editWorld();
        const ComponentId id = context_.registry().idOf(kTerrainName);
        if (auto* terrain = id != kInvalidComponent ? static_cast<Terrain*>(world.get(id, host->selectedTerrain())) : nullptr) {
            std::memset(terrain->generator, 0, sizeof(terrain->generator));
            std::strncpy(terrain->generator, "me.terrain.graph", sizeof(terrain->generator) - 1);
            terrain->generatorAsset = asset_;
            context_.markSceneChanged();
            status_ = tr("The selected terrain uses this graph now: Generate makes it.");
        }
    }
    ImGui::SetItemTooltip("%s", tr("Sets this graph as the selected terrain's generator (Settings > Generator)."));
    ImGui::EndDisabled();
    ImGui::SameLine(0, 16);
    if (worker_.busy() || previewWanted_) {
        ImGui::TextDisabled("%s", tr("computing..."));
    } else if (!graphError_.empty()) {
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", graphError_.c_str());
    } else if (!errors_.empty()) {
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", trf("{} errors", errors_.size()).c_str());
    } else {
        ImGui::TextDisabled("%s", trf("{:.0f} ms, {} nodes computed", lastMs_, lastComputed_).c_str());
    }
    if (!status_.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status_.c_str());
    }
    ImGui::Separator();
}

void TerrainGraphEditor::drawInspector() {
    Node* node = canvas_.selection().size() == 1 ? graph_.find(*canvas_.selection().begin()) : nullptr;
    if (node) {
        drawNodeSettings(*node);
    } else {
        ImGui::TextUnformatted(name_.c_str());
        ImGui::Spacing();
        editor::ui::hint(tr("The Height Output gives the terrain's generated heights (world meters); each Mask Output a named mask the "
                            "terrain material's layer rules can use. Right-click or Space adds a node."));
        std::string masks;
        for (const Node& n : graph_.nodes)
            if (n.type == "output.mask") {
                auto it = n.texts.find("Name");
                masks += (masks.empty() ? "" : ", ") + (it != n.texts.end() ? it->second : std::string());
            }
        if (!masks.empty()) ImGui::TextDisabled("%s", trf("Masks: {}", masks).c_str());
    }
    // the 2D view
    if (viewNode_ && graph_.find(viewNode_)) {
        ImGui::SeparatorText(tr("2D View"));
        const float side = std::min(ImGui::GetContentRegionAvail().x, 280.0f);
        ImGui::Image(view_->texture(), ImVec2(side, side));
        ImGui::TextDisabled("%s", trf("{:.2f} .. {:.2f}", viewRange_.min, viewRange_.max).c_str());
        ImGui::SetItemTooltip("%s", tr("The lowest and highest value over the terrain"));
    }
}

void TerrainGraphEditor::drawNodeSettings(Node& node) {
    const NodeDef* def = NodeLibrary::instance().find(node.type);
    if (!def) {
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", trf("Unknown node type: {}", node.type).c_str());
        return;
    }
    ImGui::TextUnformatted(def->name.c_str());
    ImGui::TextDisabled("%s", def->category.c_str());
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(def->description.c_str());
    if (auto e = errors_.find(node.id); e != errors_.end()) ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", e->second.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    bool c = false;
    if (editor::ui::beginProperties("##params")) {
        for (const ParamDef& p : def->params) {
            ImGui::PushID(p.name.c_str());
            editor::ui::propertyRow(p.name.c_str(), p.tooltip.empty() ? nullptr : p.tooltip.c_str());
            float v = graph_.value(node, p.name);
            switch (p.kind) {
                case ParamKind::Float:
                    if (editor::ui::sliderFloat("##v", &v, p.min, p.max, "%.3g")) node.values[p.name] = v, c = true;
                    break;
                case ParamKind::Int: {
                    int i = static_cast<int>(std::lround(v));
                    if (editor::ui::sliderInt("##v", &i, static_cast<int>(p.min), static_cast<int>(p.max))) node.values[p.name] = static_cast<float>(i), c = true;
                    break;
                }
                case ParamKind::Bool: {
                    bool b = v > 0.5f;
                    if (ImGui::Checkbox("##v", &b)) node.values[p.name] = b ? 1.0f : 0.0f, c = true;
                    break;
                }
                case ParamKind::Choice: {
                    int i = std::clamp(static_cast<int>(v + 0.5f), 0, static_cast<int>(p.choices.size()) - 1);
                    if (ImGui::BeginCombo("##v", p.choices[static_cast<size_t>(i)].c_str())) {
                        for (size_t k = 0; k < p.choices.size(); ++k)
                            if (ImGui::Selectable(p.choices[k].c_str(), static_cast<int>(k) == i)) node.values[p.name] = static_cast<float>(k), c = true;
                        ImGui::EndCombo();
                    }
                    break;
                }
                case ParamKind::Text: {
                    std::string& text = node.texts[p.name];
                    if (inputString("##v", text)) c = true;
                    break;
                }
                case ParamKind::File: {
                    std::string& id = node.texts[p.name];
                    const AssetId current = AssetDatabase::idFromString(id);
                    const std::string shown = current ? context_.assets().displayName(current) : std::string(tr("(pick a .raw / .r16 / .png file)"));
                    if (ImGui::BeginCombo("##v", shown.c_str())) {
                        for (const AssetInfo* a : context_.assets().all())
                            if (isHeightmapFile(a->path) && ImGui::Selectable(a->relative.c_str(), a->id == current)) id = AssetDatabase::idToString(a->id), c = true;
                        ImGui::EndCombo();
                    }
                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("ME_ASSET")) {
                            const AssetId dropped = *static_cast<const AssetId*>(pl->Data);
                            const AssetInfo* info = context_.assets().find(dropped);
                            if (info && isHeightmapFile(info->path)) id = AssetDatabase::idToString(dropped), c = true;
                        }
                        ImGui::EndDragDropTarget();
                    }
                    break;
                }
            }
            ImGui::PopID();
        }
        // values of the inputs that are not connected
        for (size_t i = 0; i < def->inputs.size(); ++i) {
            if (def->inputs[i].type == PortType::Curve || graph_.linkTo(node.id, static_cast<int>(i))) continue;
            ImGui::PushID(static_cast<int>(i));
            editor::ui::propertyRow(def->inputs[i].name.c_str(), tr("The value when nothing is connected"));
            float v = graph_.value(node, def->inputs[i].name);
            if (ImGui::DragFloat("##in", &v, 0.01f)) node.values[def->inputs[i].name] = v, c = true;
            ImGui::PopID();
        }
        editor::ui::endProperties();
    }
    if (node.type == "input.curve" || node.type == "math.curve") {
        ImGui::SeparatorText(tr("Curve"));
        if (node.type == "math.curve" && graph_.linkTo(node.id, 1)) editor::ui::hint(tr("The connected Curve is used instead."));
        c |= drawCurve(node.curve);
    }
    if (c) changed();
}

bool TerrainGraphEditor::drawCurve(Curve& curve) {
    bool c = false;
    // the plot
    const float w = std::min(ImGui::GetContentRegionAvail().x, 280.0f), h = w * 0.6f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + w, at.y + h), editor::ui::color(editor::ui::Role::Canvas), ::me::editor::ui::rounding(::me::editor::ui::Shape::Card));
    float lo = 0.0f, hi = 1.0f, x0 = 0.0f, x1 = 1.0f;
    for (const auto& [x, y] : curve.points) lo = std::min(lo, y), hi = std::max(hi, y), x0 = std::min(x0, x), x1 = std::max(x1, x);
    auto toScreen = [&](float x, float y) {
        return ImVec2(at.x + 6 + (x - x0) / std::max(x1 - x0, 1e-6f) * (w - 12), at.y + h - 6 - (y - lo) / std::max(hi - lo, 1e-6f) * (h - 12));
    };
    for (int k = 0; k < 64; ++k) {
        const float a = x0 + (x1 - x0) * static_cast<float>(k) / 64.0f, b = x0 + (x1 - x0) * static_cast<float>(k + 1) / 64.0f;
        dl->AddLine(toScreen(a, curve.evaluate(a)), toScreen(b, curve.evaluate(b)), editor::ui::portColor(editor::ui::Port::Curve), 2.0f);
    }
    for (const auto& [x, y] : curve.points) dl->AddCircleFilled(toScreen(x, y), 3.5f, editor::ui::color(editor::ui::Role::Handle));
    ImGui::Dummy(ImVec2(w, h));
    // the points
    int remove = -1;
    for (size_t i = 0; i < curve.points.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        float p[2] = {curve.points[i].first, curve.points[i].second};
        ImGui::SetNextItemWidth(w - 30.0f);
        if (ImGui::DragFloat2("##p", p, 0.005f)) {
            curve.points[i] = {p[0], p[1]};
            c = true;
        }
        ImGui::SameLine();
        if (curve.points.size() > 2 && me::editor::ui::smallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) {
        curve.points.erase(curve.points.begin() + remove);
        c = true;
    }
    if (me::editor::ui::button(tr("Add Point"))) {
        const float x = curve.points.empty() ? 0.5f : (curve.points[curve.points.size() / 2].first + curve.points[(curve.points.size() - 1) / 2].first) * 0.5f;
        curve.points.emplace_back(x + 0.05f, curve.evaluate(x + 0.05f));
        c = true;
    }
    if (c && !ImGui::IsItemActive()) curve.sort();
    return c;
}

void TerrainGraphEditor::drawSearchPopup() {
    if (!search_.isOpen()) return;
    const editor::CanvasPin pin = search_.pin();
    PortType pinType = PortType::Field;
    if (pin.valid())
        if (const Node* n = graph_.find(pin.node))
            if (const NodeDef* d = NodeLibrary::instance().find(n->type)) {
                const auto& ports = pin.output ? d->outputs : d->inputs;
                if (pin.port < static_cast<int>(ports.size())) pinType = ports[static_cast<size_t>(pin.port)].type;
            }
    const bool hasHeightOutput = std::any_of(graph_.nodes.begin(), graph_.nodes.end(), [](const Node& n) { return n.type == "output.height"; });
    std::vector<const NodeDef*> defs;
    std::vector<editor::NodeSearchEntry> entries;
    for (const NodeDef& d : NodeLibrary::instance().all()) {
        if (d.unique && hasHeightOutput) continue;
        if (pin.valid()) {
            const auto& ports = pin.output ? d.inputs : d.outputs;
            if (!std::any_of(ports.begin(), ports.end(), [&](const PortDef& p) { return pin.output ? canConnect(pinType, p.type) : canConnect(p.type, pinType); }))
                continue;
        }
        defs.push_back(&d);
        entries.push_back({d.name, d.category, d.description, d.keywords, d.id});
    }
    const int picked = search_.draw("##tgsearch", entries, pin.valid());
    if (picked < 0) return;
    const NodeDef& d = *defs[static_cast<size_t>(picked)];
    const NodeId id = addNode(d.id, ImVec2(search_.x(), search_.y()));
    if (pin.valid()) {
        if (pin.output) {
            for (size_t i = 0; i < d.inputs.size(); ++i)
                if (canConnect(pinType, d.inputs[i].type) && graph_.connect(pin.node, pin.port, id, static_cast<int>(i))) break;
        } else {
            for (size_t i = 0; i < d.outputs.size(); ++i)
                if (canConnect(d.outputs[i].type, pinType) && graph_.connect(id, static_cast<int>(i), pin.node, pin.port)) break;
            graph_.find(id)->x -= 240;  // to the left of the input it feeds
        }
        changed();
    }
}

void TerrainGraphEditor::drawClosePrompt() {
    const std::string id = std::string(tr("Unsaved terrain graph")) + windowId_ + "close";
    if (closePrompt_) {
        ImGui::OpenPopup(id.c_str());
        closePrompt_ = false;
    }
    if (ImGui::BeginPopupModal(id.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(trf("Save the changes to {}?", name_).c_str());
        if (me::editor::ui::button(tr("Save"), me::editor::ui::Icon::None, nullptr, false, 110)) {
            if (save()) open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (me::editor::ui::button(tr("Don't save"), me::editor::ui::Icon::None, nullptr, false, 110)) {
            open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (me::editor::ui::button(tr("Cancel"), me::editor::ui::Icon::None, nullptr, false, 110)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ==================================================================================== previews

TerrainGraphEditor::Target TerrainGraphEditor::target() const {
    Target t;
    const uint32_t resolution = kResolutions[std::clamp(resolutionIndex_, 0, 2)];
    if (TerrainGeneratorHost* host = TerrainGenerators::instance().host()) {
        const std::vector<GeneratedTerrain> all = host->terrains(0);
        const uint32_t wanted = chosenTerrain_ ? chosenTerrain_ : host->selectedTerrain();
        const GeneratedTerrain* found = nullptr;
        for (const GeneratedTerrain& g : all)
            if (g.entity == wanted) found = &g;
        if (!found)  // the first one using this graph
            for (const GeneratedTerrain& g : all)
                if (!found && g.request.asset == asset_) found = &g;
        if (found) {
            t.entity = found->entity;
            t.name = found->name;
            t.request.origin = found->request.origin;
            t.request.size = found->request.size;
            t.request.seed = found->request.seed;
            t.current = found->request.current;
            t.request.currentResolution = found->request.resolution;
        }
    }
    if (!t.entity) {
        t.name = tr("No terrain: 1 km around the origin");
        t.request.origin = {-512.0f, 0.0f, -512.0f};
        t.request.size = 1024.0f;
    }
    t.request.resolution = resolution;
    t.request.maskResolution = resolution - 1;
    return t;
}

void TerrainGraphEditor::requestPreview() {
    if (!previewWanted_) previewAt_ = ImGui::GetTime() + 0.15;  // a moment after the last edit
    previewWanted_ = true;
}

void TerrainGraphEditor::pollPreview() {
    if (previewWanted_ && ImGui::GetTime() >= previewAt_ && !worker_.busy()) {
        previewWanted_ = false;
        const Target t = target();
        PreviewJob job;
        job.graph = graph_;
        job.request = t.request;
        if (t.current && t.request.currentResolution >= 2 && t.current->size() == size_t{t.request.currentResolution} * t.request.currentResolution) {
            job.current = resampled(*t.current, t.request.currentResolution, t.request.resolution);
            job.request.currentResolution = t.request.resolution;
        }
        job.viewNode = viewNode_;
        job.hillshade = hillshade_;
        job.revision = revision_;
        requestedEntity_ = t.entity;
        previewRevision_ = revision_;
        worker_.request(std::move(job));
    }
    PreviewOutput out;
    if (!worker_.poll(out)) return;
    lastMs_ = out.milliseconds;
    lastComputed_ = out.computed;
    errors_ = out.result.nodeErrors;
    graphError_ = out.result.error;
    const int per = kAtlas / kThumbnail;
    hasThumbnail_.clear();
    for (auto& [id, pixels] : out.thumbnails) {
        auto slot = slots_.find(id);
        if (slot == slots_.end()) {
            int free = 0;
            std::set<int> used;
            for (const auto& [n, s] : slots_) used.insert(s);
            while (used.count(free)) ++free;
            if (free >= per * per) continue;  // out of slots: no thumbnail
            slot = slots_.emplace(id, free).first;
        }
        thumbnails_->write(slot->second % per * kThumbnail, slot->second / per * kThumbnail, kThumbnail, kThumbnail, pixels);
        hasThumbnail_.insert(id);
    }
    for (auto it = slots_.begin(); it != slots_.end();) it = graph_.find(it->first) ? std::next(it) : slots_.erase(it);
    if (!out.view.empty()) {
        view_->write(0, 0, kViewSize, kViewSize, out.view);
        viewRange_ = out.viewRange;
    }
    // on the terrain
    TerrainGeneratorHost* host = TerrainGenerators::instance().host();
    if (live_ && host && requestedEntity_ && out.result.ok()) {
        if (liveEntity_ && liveEntity_ != requestedEntity_) host->endPreview(liveEntity_);
        TerrainGeneratorResult r;
        r.heights = std::move(out.result.heights);
        r.masks = std::move(out.result.masks);
        host->preview(requestedEntity_, r, out.resolution);
        liveEntity_ = requestedEntity_;
    }
}

void TerrainGraphEditor::stopLivePreview() {
    if (!liveEntity_) return;
    if (TerrainGeneratorHost* host = TerrainGenerators::instance().host()) host->endPreview(liveEntity_);
    liveEntity_ = 0;
}

void TerrainGraphEditor::generateTerrains() {
    TerrainGeneratorHost* host = TerrainGenerators::instance().host();
    if (!host) {
        status_ = tr("The Terrain package is not enabled.");
        return;
    }
    stopLivePreview();
    int count = 0, failed = 0;
    for (const GeneratedTerrain& g : host->terrains(asset_)) (host->generate(g.entity) ? count : failed)++;
    status_ = count + failed == 0 ? std::string(tr("No terrain uses this graph: pick it in a terrain's Settings > Generator, or Use on Selected Terrain."))
              : failed ? trf("{} terrains generated, {} failed (see the console).", count, failed)
                       : trf("{} terrains generated.", count);
    if (live_) requestPreview();
}

}  // namespace me::terraingraph
