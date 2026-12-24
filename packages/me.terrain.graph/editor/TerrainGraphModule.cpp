// Editor package me.terrain.graph: .terraingraph files (Create menu, opening them in the Terrain
// Graph window), the terrain generator it registers with the terrain editor
// (me/terrain/TerrainGenerator.h) and a tool for AI assistants (MCP).
#include <algorithm>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "GraphEvaluator.h"
#include "TerrainGraphEditor.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainGenerator.h"
#include "me/world/World.h"

namespace me::editor {
namespace {
namespace fs = std::filesystem;
using namespace me::terraingraph;

constexpr const char* kExtension = ".terraingraph";
constexpr const char* kGeneratorType = "me.terrain.graph";

class TerrainGraphModule;

// Generates terrains from terrain graphs: full resolution, the open window's graph when there is
// one (unsaved edits included), otherwise the file.
class GraphGenerator final : public TerrainGenerator {
public:
    explicit GraphGenerator(TerrainGraphModule& module) : module_(module) {}
    const char* type() const override { return kGeneratorType; }
    const char* displayName() const override { return "Terrain Graph"; }
    const char* assetExtension() const override { return kExtension; }
    bool generate(const TerrainGeneratorRequest& request, TerrainGeneratorResult& out) override;
    SharedEvaluator& evaluator() { return evaluator_; }

private:
    TerrainGraphModule& module_;
    SharedEvaluator evaluator_;  // play mode generates terrains on several threads at once
};

class TerrainGraphModule final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        generator_.evaluator().setHeightmapReader(projectHeightmaps(context.assets()));
        TerrainGenerators::instance().add(&generator_);
    }

    void detach() override {
        for (auto& w : windows_)
            if (w->dirty()) {
                w->save();
                logInfo("{}", trf("Terrain graph saved on close: {}", w->title()));
            }
        windows_.clear();
        TerrainGenerators::instance().remove(&generator_);
    }

    void onEvent(EditorEvent event) override {
        if (event != EditorEvent::FilesChanged) return;
        generator_.evaluator().clearFiles();
        for (auto& w : windows_) w->filesChanged();
    }

    bool openAsset(const AssetInfo& asset) override {
        if (asset.path.extension() != kExtension) return false;
        open(asset.id);
        return true;
    }

    void drawCreateMenu(const fs::path& folder) override {
        if (!ImGui::MenuItem(tr("Terrain Graph"))) return;
        fs::path file = folder / "New Terrain Graph.terraingraph";
        std::error_code ec;
        for (int i = 2; fs::exists(file, ec); ++i) file = folder / ("New Terrain Graph " + std::to_string(i) + kExtension);
        std::string error;
        if (!saveGraph(file, makeDefaultGraph(), &error)) {
            logError("{}", error);
            return;
        }
        open(context_->assets().ensure(file));
    }

    bool drawAssetInspector(const AssetInfo& asset) override {
        if (asset.path.extension() != kExtension) return false;
        ui::sectionHeader(tr("Terrain Graph"), ui::Icon::Grid, nullptr, true, 0, false);
        ui::hint(tr("Generates terrains: pick it in a terrain's Settings > Generator (or Use on Selected Terrain in the graph's window), then Generate."));
        if (ui::button(tr("Open"), ui::Icon::Up, nullptr, false, -1.0f)) open(asset.id);
        if (TerrainGeneratorHost* host = TerrainGenerators::instance().host()) {
            std::string names;
            for (const GeneratedTerrain& g : host->terrains(asset.id)) names += (names.empty() ? "" : ", ") + g.name;
            ImGui::TextDisabled("%s", names.empty() ? tr("No terrain of the scene uses it.") : trf("Used by: {}", names).c_str());
        }
        return true;
    }

    void drawWindows() override {
        for (size_t i = 0; i < windows_.size();) {
            if (windows_[i]->draw()) ++i;
            else windows_.erase(windows_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "terrain_generate_from_graph",
            .title = "Generate a terrain from a terrain graph",
            .description = "Makes a terrain graph (.terraingraph) the generator of a terrain entity and generates it: the generated heights and the "
                           "graph's masks are replaced (sculpting, painting, holes and volumes stay on top); one undo step. The graph's open window "
                           "is used when there is one (unsaved edits too). Returns the terrain's height range.",
            .input = ToolSchema()
                         .integer("terrain", "The terrain entity", true)
                         .string("graph", "The graph file, relative to the project (e.g. Assets/Terrains/Mountains.terraingraph)", true)
                         .integer("seed", "Seed (default: the terrain's)")
                         .boolean("regenerateOnSave", "Generate it again whenever the graph is saved"),
            .handler = [this](const ToolArgs& args, ToolCall&) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                TerrainGeneratorHost* host = TerrainGenerators::instance().host();
                if (!host) throw ToolError("The Terrain package (me.terrain) is not enabled.");
                const AssetInfo* info = context_->assets().findByPath(context_->assets().root() / pathFromUtf8(args.string("graph")));
                if (!info || info->path.extension() != kExtension) throw ToolError("No terrain graph at " + args.string("graph"));
                const auto entity = static_cast<EntityId>(args.integer("terrain"));
                World& world = context_->editWorld();
                const ComponentId id = context_->registry().idOf(kTerrainName);
                auto* terrain = id != kInvalidComponent && world.alive(entity) ? static_cast<Terrain*>(world.get(id, entity)) : nullptr;
                if (!terrain) throw ToolError("Entity " + std::to_string(entity) + " has no Terrain component.");
                std::memset(terrain->generator, 0, sizeof(terrain->generator));
                std::strncpy(terrain->generator, kGeneratorType, sizeof(terrain->generator) - 1);
                terrain->generatorAsset = info->id;
                if (args.has("seed")) terrain->generatorSeed = static_cast<uint32_t>(args.integer("seed"));
                if (args.has("regenerateOnSave")) terrain->generatorAuto = args.boolean("regenerateOnSave", false) ? 1u : 0u;
                context_->markSceneChanged();
                if (!host->generate(entity)) throw ToolError("Generating failed (see the console log: editor_log).");
                float lo = 0.0f, hi = 0.0f;
                if (const std::vector<float>* heights = host->generatedLayer(entity); heights && !heights->empty()) {
                    lo = *std::min_element(heights->begin(), heights->end());
                    hi = *std::max_element(heights->begin(), heights->end());
                }
                return ToolResult::json({{"terrain", entity}, {"generatedMin", lo}, {"generatedMax", hi}});
            },
        });
    }

    // The graph of a source: the open window's, or the file's. A playing game always gets the file's: it generates on other
    // threads, and all its terrains must come from the same graph.
    bool graphOf(uint64_t asset, Graph& out, std::string& error) {
        if (std::this_thread::get_id() == uiThread_ && !context_->playSession())
            for (auto& w : windows_)
                if (w->asset() == asset) {
                    out = w->graph();
                    return true;
                }
        const AssetInfo* info = context_ ? context_->assets().find(asset) : nullptr;
        if (!info) {
            error = "the terrain graph file is missing";
            return false;
        }
        return loadGraph(info->path, out, &error);
    }

private:
    void open(AssetId id) {
        for (auto& w : windows_)
            if (w->asset() == id) {
                w->focus();
                return;
            }
        auto w = std::make_unique<TerrainGraphEditor>(*context_, id);
        std::string error;
        if (!w->load(&error)) {
            logError("{}", trf("Cannot open the terrain graph: {}", error));
            return;
        }
        windows_.push_back(std::move(w));
    }

    GraphGenerator generator_{*this};
    const std::thread::id uiThread_ = std::this_thread::get_id();
    std::vector<std::unique_ptr<TerrainGraphEditor>> windows_;
};

bool GraphGenerator::generate(const TerrainGeneratorRequest& request, TerrainGeneratorResult& out) {
    Graph graph;
    if (!module_.graphOf(request.asset, graph, out.error)) return false;
    EvalRequest r;
    r.origin = request.origin;
    r.size = request.size;
    r.resolution = request.resolution;
    r.maskResolution = request.maskResolution;
    r.seed = request.seed;
    r.current = request.current;
    r.currentResolution = request.resolution;
    EvalResult result;
    if (!evaluator_.evaluate(graph, r, result)) {
        out.error = result.error;
        return false;
    }
    for (const auto& [node, error] : result.nodeErrors) {
        const Node* n = graph.find(node);
        logWarn("{}", trf("terrain graph: {}: {}", n ? n->type : std::string("?"), error));
    }
    out.heights = std::move(result.heights);
    out.masks = std::move(result.masks);
    return true;
}

}  // namespace

std::unique_ptr<EditorPackage> createTerrainGraphEditor() { return std::make_unique<TerrainGraphModule>(); }

}  // namespace me::editor
