#pragma once
// Previews of the Terrain Graph window:
//
//   GraphImage     a texture ImGui draws (pixels written on the CPU, uploaded by the renderer
//                  backend): the thumbnails of the nodes (an atlas of slots) and the 2D view
//   PreviewWorker  evaluates the graph on its own thread at a low resolution while it is edited
//                  (the window never waits), for the selected terrain or a default area; its
//                  evaluator keeps the results of every node, so an edit recomputes only the
//                  edited node and what follows it. It also turns the results into images.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <imgui.h>

#include "GraphEvaluator.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/SerialJobs.h"

struct ImTextureData;

namespace me::terraingraph {

class GraphImage {
public:
    GraphImage(int width, int height);
    ~GraphImage();
    GraphImage(const GraphImage&) = delete;
    GraphImage& operator=(const GraphImage&) = delete;
    // Writes w x h RGBA pixels (0xAABBGGRR) at x, y and queues the upload.
    void write(int x, int y, int w, int h, const std::vector<uint32_t>& rgba);
    ImTextureRef texture() const;
    ImVec2 uv(int x, int y) const;  // texel corner -> 0..1

private:
    ImTextureData* data_ = nullptr;
};

inline constexpr int kThumbnail = 64;   // pixels of a node's thumbnail
inline constexpr int kViewSize = 256;   // pixels of the 2D view

// An image of a field over a region: grayscale from its range (masks: 0..1), optionally hillshaded.
std::vector<uint32_t> fieldImage(const Field& field, const Region& region, int size, bool mask, bool hillshade, float cell);

struct PreviewJob {
    Graph graph;
    EvalRequest request;
    std::vector<float> current;  // the terrain's generated layer (request.current points here)
    NodeId viewNode = kNoNode;   // the node of the 2D view
    bool hillshade = true;
    uint64_t revision = 0;
};

struct PreviewOutput {
    uint64_t revision = 0;
    EvalResult result;       // heights and masks at the preview resolution
    uint32_t resolution = 0;
    std::map<NodeId, std::vector<uint32_t>> thumbnails;  // kThumbnail^2 each
    std::vector<uint32_t> view;                          // kViewSize^2
    NodeId viewNode = kNoNode;
    Range viewRange;
    double milliseconds = 0.0;
    size_t computed = 0;     // nodes computed (the rest came from the cache)
};

// Reads the heightmap files of a project (Existing Heightmap).
Evaluator::HeightmapReader projectHeightmaps(AssetDatabase& assets);

class PreviewWorker {
public:
    PreviewWorker();
    ~PreviewWorker();
    void setHeightmapReader(Evaluator::HeightmapReader reader);
    void clearFiles();
    void request(PreviewJob job);  // replaces a job that has not started
    bool poll(PreviewOutput& out);  // a finished one
    bool busy() const { return busy_; }

private:
    void run();  // one piece of jobs_: the newest job asked for
    std::mutex mutex_;
    std::optional<PreviewJob> job_;
    std::optional<PreviewOutput> done_;
    Evaluator::HeightmapReader reader_;
    bool readerChanged_ = false, clearFiles_ = false;
    std::atomic<bool> busy_{false};
    std::unique_ptr<Evaluator> evaluator_;  // only the pieces of jobs_ use it; its cache lives as long as the window
    SerialJobs jobs_;  // (the last member: destroyed first, after the evaluation that runs)
};

}  // namespace me::terraingraph
