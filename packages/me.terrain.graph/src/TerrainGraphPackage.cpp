// Runtime object of package me.terrain.graph: generates terrains from .terraingraph files in games (servers and clients).
#include <memory>

#include "GraphEvaluator.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/terrain/TerrainGenerator.h"

namespace me {
namespace {

using namespace me::terraingraph;

// Several terrains may be generated at a time: every call has an evaluator of its own.
class GameGraphGenerator final : public TerrainGenerator {
public:
    const char* type() const override { return "me.terrain.graph"; }
    const char* displayName() const override { return "Terrain Graph"; }
    const char* assetExtension() const override { return ".terraingraph"; }

    bool generate(const TerrainGeneratorRequest& request, TerrainGeneratorResult& out) override {
        const AssetDatabase* assets = activeAssets();
        const AssetInfo* info = assets ? assets->find(request.asset) : nullptr;
        if (!info) {
            out.error = "the terrain graph file is missing";
            return false;
        }
        Graph graph;
        if (!loadGraph(info->path, graph, &out.error)) return false;
        EvalRequest r;
        r.origin = request.origin;
        r.size = request.size;
        r.resolution = request.resolution;
        r.maskResolution = request.maskResolution;
        r.seed = request.seed;
        r.current = request.current;
        r.currentResolution = request.resolution;
        EvalResult result;
        Evaluator evaluator;
        if (!evaluator.evaluate(graph, r, result)) {
            out.error = result.error;
            return false;
        }
        for (const auto& [node, error] : result.nodeErrors) {
            const Node* n = graph.find(node);
            logWarn("terrain graph {}: {}: {}", info->relative, n ? n->type : std::string("?"), error);
        }
        out.heights = std::move(result.heights);
        out.masks = std::move(result.masks);
        return true;
    }
};

class TerrainGraphPackage final : public Package {
public:
    TerrainGraphPackage() { TerrainGenerators::instance().add(&generator_); }
    ~TerrainGraphPackage() override { TerrainGenerators::instance().remove(&generator_); }

private:
    GameGraphGenerator generator_;
};

}  // namespace

std::unique_ptr<Package> createTerrainGraphPackage() { return std::make_unique<TerrainGraphPackage>(); }

}  // namespace me
