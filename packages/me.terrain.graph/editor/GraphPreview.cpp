#include "GraphPreview.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <imgui_internal.h>  // RegisterUserTexture, ImTextureDataQueueUpload

namespace me::terraingraph {

// ================================================================================ images

GraphImage::GraphImage(int width, int height) {
    data_ = IM_NEW(ImTextureData)();
    data_->Create(ImTextureFormat_RGBA32, width, height);
    ImGui::RegisterUserTexture(data_);
}

GraphImage::~GraphImage() {
    if (!data_) return;
    if (data_->Status == ImTextureStatus_WantCreate || data_->Status == ImTextureStatus_Destroyed) {
        // never reached the GPU
        ImGui::UnregisterUserTexture(data_);
        IM_DELETE(data_);
        return;
    }
    // The renderer destroys it once it is no longer drawn. The small description stays registered
    // (ImGui keeps a pointer to it); without pixels it is never created again.
    data_->DestroyPixels();
    data_->WantDestroyNextFrame = true;
}

void GraphImage::write(int x, int y, int w, int h, const std::vector<uint32_t>& rgba) {
    if (!data_ || !data_->Pixels || rgba.size() < static_cast<size_t>(w) * static_cast<size_t>(h)) return;
    for (int row = 0; row < h; ++row)
        std::memcpy(data_->GetPixelsAt(x, y + row), rgba.data() + static_cast<size_t>(row) * static_cast<size_t>(w), static_cast<size_t>(w) * 4);
    ImTextureDataQueueUpload(data_, x, y, w, h);
}

ImTextureRef GraphImage::texture() const { return data_->GetTexRef(); }

ImVec2 GraphImage::uv(int x, int y) const { return ImVec2(static_cast<float>(x) / static_cast<float>(data_->Width), static_cast<float>(y) / static_cast<float>(data_->Height)); }

std::vector<uint32_t> fieldImage(const Field& f, const Region& r, int size, bool mask, bool hillshade, float cell) {
    std::vector<uint32_t> out(static_cast<size_t>(size) * static_cast<size_t>(size), 0xFF000000u);
    if (f.values.empty() || r.empty()) return out;
    const double sx = static_cast<double>(r.width() - 1) / std::max(size - 1, 1), sz = static_cast<double>(r.height() - 1) / std::max(size - 1, 1);
    float lo = 0.0f, hi = 1.0f;
    if (!mask) {
        lo = 1e30f;
        hi = -1e30f;
        for (int z = r.z0; z < r.z1; ++z)
            for (int x = r.x0; x < r.x1; ++x) {
                const float v = f.get(x, z);
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
    }
    const float inv = hi - lo > 1e-9f ? 1.0f / (hi - lo) : 0.0f;
    const float step = static_cast<float>(std::max(sx, 1.0));  // samples between pixels: the slope of what is shown
    for (int py = 0; py < size; ++py)
        for (int px = 0; px < size; ++px) {
            const double fi = r.x0 + px * sx, fj = r.z0 + py * sz;
            const float v = f.sample(fi, fj);
            float g = std::clamp((v - lo) * inv, 0.0f, 1.0f);
            if (hillshade && !mask) {
                const float dx = (f.sample(fi + step, fj) - f.sample(fi - step, fj)) / (2.0f * step * cell);
                const float dz = (f.sample(fi, fj + step) - f.sample(fi, fj - step)) / (2.0f * step * cell);
                // light from the north-west, above
                const float shade = std::clamp((-dx * 0.6f - dz * 0.6f + 1.0f) / std::sqrt(dx * dx + dz * dz + 1.0f), 0.0f, 1.0f);
                g = 0.35f * g + 0.65f * shade;
            }
            const uint32_t c = static_cast<uint32_t>(std::lround(g * 255.0f));
            out[static_cast<size_t>(py) * static_cast<size_t>(size) + static_cast<size_t>(px)] = 0xFF000000u | (c << 16) | (c << 8) | c;
        }
    return out;
}

// ================================================================================ worker

// The evaluations run one at a time as Background jobs of the process's job system (me/core/SerialJobs.h).
PreviewWorker::PreviewWorker() : evaluator_(std::make_unique<Evaluator>()) {}

PreviewWorker::~PreviewWorker() {
    jobs_.clear();
    jobs_.wait();
}

Evaluator::HeightmapReader projectHeightmaps(AssetDatabase& assets) {
    return [&assets](const std::string& id, Heightmap& out) {
        const AssetInfo* info = assets.find(AssetDatabase::idFromString(id));
        return info && readHeightmap(info->path, out);
    };
}

void PreviewWorker::setHeightmapReader(Evaluator::HeightmapReader reader) {
    std::lock_guard<std::mutex> lock(mutex_);
    reader_ = std::move(reader);
    readerChanged_ = true;
}

void PreviewWorker::clearFiles() {
    std::lock_guard<std::mutex> lock(mutex_);
    clearFiles_ = true;
}

void PreviewWorker::request(PreviewJob job) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = std::move(job);
        busy_ = true;
    }
    jobs_.run([this] { run(); });
}

bool PreviewWorker::poll(PreviewOutput& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!done_) return false;
    out = std::move(*done_);
    done_.reset();
    return true;
}

void PreviewWorker::run() {
    Evaluator& evaluator = *evaluator_;
    {
        PreviewJob job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!job_.has_value()) return;  // a newer request replaced it and was evaluated already
            job = std::move(*job_);
            job_.reset();
            if (readerChanged_) evaluator.setHeightmapReader(reader_);
            if (clearFiles_) evaluator.clearFiles();
            readerChanged_ = clearFiles_ = false;
        }
        if (!job.current.empty()) job.request.current = &job.current;
        job.request.allNodes = true;  // every node's thumbnail
        PreviewOutput out;
        out.revision = job.revision;
        out.resolution = job.request.resolution;
        const auto start = std::chrono::steady_clock::now();
        evaluator.evaluate(job.graph, job.request, out.result);
        out.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        out.computed = evaluator.computedLast();
        const Region core = evaluator.core();
        const float cell = job.request.size / static_cast<float>(std::max(job.request.resolution, 2u) - 1);
        for (const Node& n : job.graph.nodes) {
            const NodeDef* def = NodeLibrary::instance().find(n.type);
            if (!def || !n.thumbnail) continue;
            // outputs show what goes into them
            const Field* f = nullptr;
            bool mask = false;
            if (def->output) {
                const Link* l = job.graph.linkTo(n.id, 0);
                f = l ? evaluator.output(l->fromNode, l->fromPort) : nullptr;
                mask = n.type == "output.mask";
            } else if (!def->outputs.empty() && def->outputs[0].type != PortType::Curve) {
                f = evaluator.output(n.id, 0);
                mask = def->outputs[0].type == PortType::Mask;
            }
            if (f) out.thumbnails[n.id] = fieldImage(*f, core, kThumbnail, mask, !mask && job.hillshade, cell);
        }
        if (const Node* n = job.graph.find(job.viewNode)) {
            const NodeDef* def = NodeLibrary::instance().find(n->type);
            const Field* f = nullptr;
            bool mask = false;
            NodeId from = n->id;
            int port = 0;
            if (def && def->output) {
                if (const Link* l = job.graph.linkTo(n->id, 0)) from = l->fromNode, port = l->fromPort;
                mask = n->type == "output.mask";
            } else if (def && !def->outputs.empty()) {
                mask = def->outputs[0].type == PortType::Mask;
            }
            f = evaluator.output(from, port);
            if (f) {
                out.view = fieldImage(*f, core, kViewSize, mask, !mask && job.hillshade, cell);
                out.viewNode = n->id;
                float lo = 1e30f, hi = -1e30f;
                for (int z = core.z0; z < core.z1; ++z)
                    for (int x = core.x0; x < core.x1; ++x) lo = std::min(lo, f->get(x, z)), hi = std::max(hi, f->get(x, z));
                out.viewRange = {lo, hi};
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        done_ = std::move(out);
        busy_ = job_.has_value();
    }
}

}  // namespace me::terraingraph
