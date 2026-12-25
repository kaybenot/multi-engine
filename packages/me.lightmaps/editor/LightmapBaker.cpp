#include "LightmapBaker.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

#include "TextureCompression.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Hash.h"
#include "me/lightbaking/Denoise.h"

namespace me::lightmaps {
using namespace raytracing;
namespace {

constexpr size_t kChunk = size_t{1} << 19;  // receivers traced at a time
constexpr float kLightScale = 0.25f;        // ME_LIGHTMAP_SCALE of the shaders
constexpr float kBendRange = 2.0f;          // what the direction layer can hold

float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

uint8_t unorm(float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

// Values without a surface take the average of the neighbours that have one, ring after ring. same: only of their own chart.
template <size_t N>
void grow(uint32_t w, uint32_t h, std::vector<std::array<float, N>>& values, std::vector<uint8_t>& valid, const std::vector<uint32_t>* charts, uint32_t rings) {
    std::vector<std::pair<uint32_t, std::array<float, N>>> found;
    for (uint32_t ring = 0; ring < rings; ++ring) {
        found.clear();
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t at = y * w + x;
                if (valid[at] || (charts && (*charts)[at] == Texel::kNone)) continue;
                std::array<float, N> sum{};
                float weight = 0.0f;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = static_cast<int>(x) + dx, ny = static_cast<int>(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= static_cast<int>(w) || ny >= static_cast<int>(h)) continue;
                        const uint32_t from = static_cast<uint32_t>(ny) * w + static_cast<uint32_t>(nx);
                        if (!valid[from] || (charts && (*charts)[from] != (*charts)[at])) continue;
                        const float k = dx && dy ? 0.7f : 1.0f;
                        for (size_t i = 0; i < N; ++i) sum[i] += values[from][i] * k;
                        weight += k;
                    }
                if (weight > 0.0f) {
                    for (float& v : sum) v /= weight;
                    found.emplace_back(at, sum);
                }
            }
        if (found.empty()) return;
        for (const auto& [at, v] : found) values[at] = v, valid[at] = 1;
    }
}

// What a texel of an object holds while a page is finished.
enum : size_t { kRed, kGreen, kBlue, kX, kY, kZ, kOpen, kMask, kValues = kMask + 4 };
using Values = std::array<float, kValues>;

}  // namespace

struct LightmapBake::Object {
    uint32_t index = 0;
    uint32_t width = 0, height = 0;
    std::vector<Texel> texels;
    std::vector<Values> values;
    std::vector<uint8_t> valid;
};

struct LightmapBake::Chunk {
    uint32_t page = 0;
    bool last = false;            // of its page
    std::vector<Receiver> receivers;
    std::vector<uint32_t> places;  // per receiver: the texel of the page
    uint64_t work = 0;
};

// Sums over the points looked at in every texel.
struct LightmapBake::Page {
    struct Sum {
        Vec3 light;
        Vec3 along;  // by luminance
        float back = 0.0f, open = 0.0f;
        std::array<float, 4> mask{};
        float count = 0.0f;
    };
    uint32_t index = 0;
    bool complete = false;
    std::vector<Sum> sums;
};

// The textures of a page, before compression.
struct LightmapBake::Images {
    TextureData layers[kLightmapLayers];
    explicit Images(const LightmapHeader& h) {
        for (uint32_t k = 0; k < kLightmapLayers; ++k) {
            if (!h.has[k]) continue;
            TextureData& t = layers[k];
            t.width = t.height = h.pageSize;
            t.srgb = false;
            t.format = k == static_cast<uint32_t>(LightmapLayer::Light) ? TextureFormat::RGBA16F : TextureFormat::RGBA8;
            t.mips.assign(1, std::vector<uint8_t>(textureLevelBytes(t.format, h.pageSize, h.pageSize)));
        }
    }
    void set(uint32_t x, uint32_t y, const Values& v, Vec3 bend) {
        const size_t at = size_t{y} * std::max({layers[0].width, layers[1].width, layers[2].width}) + x;
        if (TextureData& t = layers[static_cast<size_t>(LightmapLayer::Light)]; !t.mips.empty()) {
            const uint16_t texel[4] = {floatToHalf(std::clamp(v[kRed] * kLightScale, 0.0f, 65000.0f)), floatToHalf(std::clamp(v[kGreen] * kLightScale, 0.0f, 65000.0f)),
                                       floatToHalf(std::clamp(v[kBlue] * kLightScale, 0.0f, 65000.0f)), floatToHalf(1.0f)};
            std::memcpy(t.mips[0].data() + at * 8, texel, 8);
        }
        if (TextureData& t = layers[static_cast<size_t>(LightmapLayer::Direction)]; !t.mips.empty()) {
            const uint8_t texel[4] = {unorm(bend.x * 0.25f + 0.5f), unorm(bend.y * 0.25f + 0.5f), unorm(bend.z * 0.25f + 0.5f), unorm(v[kOpen])};
            std::memcpy(t.mips[0].data() + at * 4, texel, 4);
        }
        if (TextureData& t = layers[static_cast<size_t>(LightmapLayer::Mask)]; !t.mips.empty()) {
            const uint8_t texel[4] = {unorm(v[kMask]), unorm(v[kMask + 1]), unorm(v[kMask + 2]), unorm(v[kMask + 3])};
            std::memcpy(t.mips[0].data() + at * 4, texel, 4);
        }
    }
};

LightmapBakeSettings LightmapBakeSettings::usable() const {
    LightmapBakeSettings s = *this;
    s.texelsPerMeter = std::isfinite(texelsPerMeter) ? std::max(texelsPerMeter, 1e-3f) : 10.0f;
    s.pageSize = std::clamp(std::bit_ceil(std::max(pageSize, 1u)), 64u, 16384u);
    s.samples = std::max(samples, 1u);
    s.bounces = std::max(bounces, 1u);
    s.supersampling = std::max(supersampling, 1u);
    s.shadowSamples = std::max(shadowSamples, 1u);
    s.occlusionDistance = std::isfinite(occlusionDistance) ? std::max(occlusionDistance, 0.01f) : 10.0f;
    s.maxBackfaces = std::clamp(maxBackfaces, 0.01f, 1.0f);
    s.portionMs = std::max(portionMs, 0.5f);
    return s;
}

void assignMaskChannels(std::vector<RayLight>& lights, uint32_t& left) {
    left = 0;
    std::vector<uint32_t> order;
    for (uint32_t i = 0; i < lights.size(); ++i) {
        lights[i].channel = RayLight::kNoChannel;
        if (!lights[i].direct) order.push_back(i);
    }
    // the sun, then what reaches farthest: those are missed most
    const auto reach = [&](uint32_t i) { return lights[i].type == RayLight::Type::Directional ? 1e30f : lights[i].range; };
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return reach(a) > reach(b); });
    std::vector<uint32_t> placed;
    for (uint32_t i : order) {
        uint32_t taken = 0;
        for (uint32_t k : placed) {
            const float apart = reach(i) + reach(k);
            if (apart >= 1e30f || lengthSq(lights[i].position - lights[k].position) < apart * apart) taken |= 1u << lights[k].channel;
        }
        const uint32_t free = static_cast<uint32_t>(std::countr_one(taken));
        if (free >= 4) {
            ++left;
            continue;
        }
        lights[i].channel = free;
        placed.push_back(i);
    }
}

// The light around a texel is taken for one that comes from the direction d as much as it does and evenly for the rest: a
// share p from d, 1 - p from everywhere above. The even part has its middle at 2/3 of the normal, which is how p and d come
// out of where the light comes from on average (docs/design/lightmaps.md). Of the share from d, a normal n gets dot(n, d).
Vec3 lightmapBend(Vec3 m, Vec3 normal) {
    constexpr float k = 2.0f / 3.0f;
    const float size = std::sqrt(lengthSq(m));
    if (!(size > 1e-6f) || !std::isfinite(size)) return {};
    if (size > 0.999f) m = m * (0.999f / size);
    const Vec3 q = m - normal * k;
    const float up = dot(q, normal), q2 = lengthSq(q);
    const float p = std::clamp((k * up + std::sqrt(std::max(k * k * up * up + (1.0f - k * k) * q2, 0.0f))) / (1.0f - k * k), 0.0f, 1.0f);
    if (p < 1e-4f) return {};
    const Vec3 d = normalize((m - normal * ((1.0f - p) * k)) * (1.0f / p));
    Vec3 bend = d * (p / std::max(dot(normal, d), 0.25f));
    const float most = std::max({std::fabs(bend.x), std::fabs(bend.y), std::fabs(bend.z)});
    if (most > kBendRange) bend = bend * (kBendRange / most);
    return bend;
}

// ================================================================================== the course of a bake

LightmapBake::LightmapBake(PathTracer& tracer, const LightmapBakeSettings& settings, std::filesystem::path file)
    : tracer_(tracer), settings_(settings.usable()), file_(std::move(file)), started_(std::chrono::steady_clock::now()) {}

std::unique_ptr<LightmapBake> LightmapBake::start(PathTracer& tracer, lightbaking::BakeScene&& scene, BakeMeshes meshes, const LightmapBakeSettings& settings,
                                                  std::filesystem::path file) {
    std::unique_ptr<LightmapBake> bake(new LightmapBake(tracer, settings, std::move(file)));
    bake->scene_ = std::move(scene);
    bake->meshes_ = std::move(meshes);
    bake->prepareJob_ = JobSystem::instance().run([b = bake.get()] { b->prepare(); }, JobSystem::Priority::Background);
    return bake;
}

LightmapBake::~LightmapBake() {
    cancel_ = true;
    for (const JobSystem::Handle& job : {prepareJob_, chunkJob_, pageJob_})
        if (job.valid()) JobSystem::instance().wait(job);
}

void LightmapBake::fail(std::string why) {
    const std::lock_guard lock(failMutex_);
    if (failure_.empty()) failure_ = std::move(why);
}
std::string LightmapBake::failure() {
    const std::lock_guard lock(failMutex_);
    return failure_;
}

void LightmapBake::end(std::string error) {
    error_ = std::move(error);
    cancel_ = true;
    for (const JobSystem::Handle& job : {chunkJob_, pageJob_})
        if (job.valid()) JobSystem::instance().wait(job);
    light_.reset();
    visibility_.reset();
    rays_.reset();
    report_.texels = texels_;
    report_.gpuSeconds = gpuMs_ * 1e-3;
    report_.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
    std::error_code ec;
    if (error_.empty()) report_.fileBytes = std::filesystem::file_size(file_, ec);
    stage_ = Stage::Done;
}

float LightmapBake::progress() const {
    if (stage_ == Stage::Done) return 1.0f;
    if (stage_ == Stage::Prepare || !work_) return 0.0f;
    double done = static_cast<double>(workDone_);
    if (tracing_ && light_) done += static_cast<double>(tracing_->work) * 0.5 * (light_->progress() + (visibility_ ? visibility_->progress() : light_->progress()));
    return static_cast<float>(std::min(done / static_cast<double>(work_), 1.0) * 0.99);
}

bool LightmapBake::update() {
    if (stage_ == Stage::Done) return true;
    if (std::string why = failure(); !why.empty()) {
        end(std::move(why));
        return true;
    }
    JobSystem& jobs = JobSystem::instance();
    if (stage_ == Stage::Prepare) {
        if (!prepareJob_.done()) return false;
        if (std::string why = failure(); !why.empty()) {
            end(std::move(why));
            return true;
        }
        std::string error;
        rays_ = tracer_.createScene(std::move(data_), &error);
        if (!rays_) {
            end(std::move(error));
            return true;
        }
        stage_ = Stage::Trace;
        chunkJob_ = jobs.run([this] { nextChunk(); }, JobSystem::Priority::Background);
    }

    if (finishing_ && pageJob_.done()) finishing_.reset();
    if (page_ && page_->complete && !finishing_) {
        finishing_ = std::move(page_);
        pageJob_ = jobs.run([this] { finishPage(*finishing_); }, JobSystem::Priority::Background);
    }
    if (tracing_) {
        const bool lit = light_->update(), seen = !visibility_ || visibility_->update();
        if (!lit || !seen) return false;
        take(*tracing_);
        light_.reset();
        visibility_.reset();
        workDone_ += tracing_->work;
        tracing_.reset();
    }
    if (!tracing_ && chunkJob_.done()) {
        if (!coming_) {  // that was all
            if ((page_ && page_->complete) || finishing_) return false;
            std::string error;
            if (std::string why = failure(); !why.empty()) error = std::move(why);
            else writer_.finish(&error);
            end(std::move(error));
            return true;
        }
        if (page_ && page_->index != coming_->page) return false;  // (the page before still waits for its turn)
        if (!page_) {
            page_ = std::make_unique<Page>();
            page_->index = coming_->page;
            page_->sums.resize(size_t{settings_.pageSize} * settings_.pageSize);
        }
        tracing_ = std::move(coming_);
        chunkJob_ = jobs.run([this] { nextChunk(); }, JobSystem::Priority::Background);
        TraceSettings trace;
        const uint32_t points = settings_.supersampling * settings_.supersampling;
        trace.samples = (settings_.samples + points - 1) / points;
        trace.bounces = settings_.occlusionOnly ? 1 : settings_.bounces;
        if (settings_.occlusionOnly) trace.rayLength = settings_.occlusionDistance;
        trace.portionMs = settings_.portionMs;
        std::string error;
        light_ = tracer_.createJob(rays_, tracing_->receivers, trace, &error);
        if (light_ && header_.has[static_cast<size_t>(LightmapLayer::Mask)]) {
            trace.visibility = true;
            trace.samples = (settings_.shadowSamples + points - 1) / points;
            visibility_ = tracer_.createJob(rays_, tracing_->receivers, trace, &error);
            if (!visibility_) light_.reset();
        }
        if (!light_) {
            end(std::move(error));
            return true;
        }
        tracing_->receivers = {};
    }
    return false;
}

void LightmapBake::finish() {
    while (!update()) {
        if (tracing_ && light_) {
            light_->finish();
            if (visibility_) visibility_->finish();
        } else if (stage_ == Stage::Prepare) {
            JobSystem::instance().wait(prepareJob_);
        } else {
            JobSystem::instance().wait(chunkJob_);
            if (pageJob_.valid()) JobSystem::instance().wait(pageJob_);
        }
    }
}

// ================================================================================== before: who lies where

void LightmapBake::prepare() {
    report_.notes = scene_.notes;
    uint32_t without = 0;
    for (size_t i = 0; i < scene_.desc.instances.size(); ++i) {
        if (!scene_.roles[i].lightmap || !scene_.meshes[i]) continue;
        const auto it = meshes_.find(scene_.meshes[i]);
        if (it == meshes_.end() || !it->second) continue;
        if (!it->second->hasLightUvs()) {
            ++without;
            continue;
        }
        const Mat4& m = scene_.desc.instances[i].objectToWorld;
        BakeObject o;
        o.mesh = scene_.meshes[i];
        o.data = it->second.get();
        o.position = scene_.origin + Vec3{m.m[3][0], m.m[3][1], m.m[3][2]};
        o.toBake = m;
        o.resolution = scene_.roles[i].resolution;
        objects_.push_back(o);
    }
    if (without)
        report_.notes.push_back(std::to_string(without) + (without == 1 ? " object has" : " objects have") +
                                " a mesh without places in a lightmap: turn on Lightmap UVs in the model's import settings");
    if (objects_.empty()) return fail("nothing here can have a lightmap: mark objects that never move as Static");

    const Layout layout = layoutObjects(objects_, {settings_.texelsPerMeter, settings_.pageSize});
    if (cancel_) return;
    report_.notes.insert(report_.notes.end(), layout.notes.begin(), layout.notes.end());

    header_.pageSize = settings_.pageSize;
    header_.name = settings_.name;
    header_.pages.resize(layout.pages);
    pageObjects_.resize(layout.pages);
    const uint32_t points = settings_.supersampling * settings_.supersampling;
    std::vector<uint8_t> started(layout.pages, 0);
    for (uint32_t i = 0; i < objects_.size(); ++i) {
        const BakeObject& o = objects_[i];
        LightmapObject out;
        out.mesh = o.mesh;
        out.position = o.position;
        for (int k = 0; k < 3; ++k)
            for (int c = 0; c < 3; ++c) out.axes[k * 3 + c] = o.toBake.m[k][c];
        out.rect = layout.rects[i];
        header_.objects.push_back(out);
        pageObjects_[out.rect.page].push_back(i);
        work_ += uint64_t{out.rect.width} * out.rect.height * points;
        // the page's bounds: of its objects' boxes
        Vec3 low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
        for (const MeshVertex& v : o.data->vertices)
            for (int c = 0; c < 3; ++c) {
                const float at = o.toBake.m[0][c] * v.position[0] + o.toBake.m[1][c] * v.position[1] + o.toBake.m[2][c] * v.position[2] + o.toBake.m[3][c];
                float& l = c == 0 ? low.x : c == 1 ? low.y : low.z;
                float& h = c == 0 ? high.x : c == 1 ? high.y : high.z;
                l = std::min(l, at), h = std::max(h, at);
            }
        LightmapPage& page = header_.pages[out.rect.page];
        const WorldPosition a = scene_.origin + low, b = scene_.origin + high;
        if (!started[out.rect.page]) {
            page.min = a, page.max = b;
            started[out.rect.page] = 1;
        } else {
            page.min = WorldPosition::at(std::min(page.min.exactX(), a.exactX()), std::min(page.min.exactY(), a.exactY()), std::min(page.min.exactZ(), a.exactZ()));
            page.max = WorldPosition::at(std::max(page.max.exactX(), b.exactX()), std::max(page.max.exactY(), b.exactY()), std::max(page.max.exactZ(), b.exactZ()));
        }
    }

    RaySceneDesc& desc = scene_.desc;
    if (settings_.occlusionOnly) {  // a white sky and nothing else: the light that arrives is how open a place is
        desc.lights.clear();
        desc.sky.up = desc.sky.horizon = desc.sky.down = {1, 1, 1};
        for (RayMaterial& m : desc.materials) m.emission = {};
    } else if (settings_.shadowMasks) {
        uint32_t left = 0;
        assignMaskChannels(desc.lights, left);
        if (left)
            report_.notes.push_back(std::to_string(left) + (left == 1 ? " Mixed light has" : " Mixed lights have") +
                                    " no place in the shadow masks: at most four may reach the same place");
        for (const RayLight& l : desc.lights) {
            if (l.channel == RayLight::kNoChannel) continue;
            LightmapLight out;
            out.type = static_cast<uint32_t>(l.type);
            out.position = l.type == RayLight::Type::Directional ? WorldPosition{} : scene_.origin + l.position;
            out.direction = l.direction;
            out.channel = l.channel;
            header_.lights.push_back(out);
        }
    }
    header_.has[static_cast<size_t>(LightmapLayer::Light)] = !settings_.occlusionOnly;
    header_.has[static_cast<size_t>(LightmapLayer::Direction)] = settings_.directional || settings_.occlusionOnly;
    header_.has[static_cast<size_t>(LightmapLayer::Mask)] = !header_.lights.empty();
    report_.objects = static_cast<uint32_t>(objects_.size());
    report_.pages = layout.pages;
    report_.masked = static_cast<uint32_t>(header_.lights.size());

    std::string error;
    if (!buildRayScene(desc, {.trees = tracer_.needsTrees()}, data_, &error)) return fail(std::move(error));
    desc = {};
    if (!writer_.begin(file_, header_, &error)) fail(std::move(error));
}

// ================================================================================== receivers

void LightmapBake::nextChunk() {
    coming_.reset();
    auto chunk = std::make_unique<Chunk>();
    const uint32_t axis = settings_.supersampling, points = axis * axis;
    while (atPage_ < pageObjects_.size() && !cancel_) {
        const std::vector<uint32_t>& objects = pageObjects_[atPage_];
        chunk->page = atPage_;
        while (atObject_ < objects.size() && chunk->receivers.size() < kChunk && !cancel_) {
            const LightmapRect& r = header_.objects[objects[atObject_]].rect;
            if (walked_.empty()) {
                const float step = 1.0f / static_cast<float>(axis);
                const float sx = (static_cast<float>(atPoint_ % axis) + 0.5f) * step - 0.5f, sy = (static_cast<float>(atPoint_ / axis) + 0.5f) * step - 0.5f;
                walked_ = objectTexels(objects_[objects[atObject_]], r.width, r.height, sx, sy);
                atTexel_ = 0;
            }
            for (; atTexel_ < walked_.size() && chunk->receivers.size() < kChunk; ++atTexel_) {
                ++chunk->work;
                const Texel& t = walked_[atTexel_];
                if (t.chart == Texel::kNone) continue;
                const uint32_t x = r.x + static_cast<uint32_t>(atTexel_ % r.width), y = r.y + static_cast<uint32_t>(atTexel_ / r.width);
                Receiver receiver;
                receiver.position = t.position;
                receiver.direction = t.normal;
                receiver.seed = static_cast<uint32_t>(hashCombine(hashCombine(atPage_, atPoint_), uint64_t{y} * settings_.pageSize + x));
                chunk->receivers.push_back(receiver);
                chunk->places.push_back(y * settings_.pageSize + x);
            }
            if (atTexel_ < walked_.size()) break;
            walked_.clear();
            if (++atPoint_ == points) atPoint_ = 0, ++atObject_;
        }
        if (atObject_ == objects.size()) {
            chunk->last = true;
            ++atPage_;
            atObject_ = 0;
        }
        break;
    }
    if (!cancel_ && (chunk->last || !chunk->receivers.empty())) coming_ = std::move(chunk);
}

void LightmapBake::take(Chunk& chunk) {
    const std::vector<TraceResult> results = light_->results();
    const std::vector<std::array<float, 4>> seen = visibility_ ? visibility_->visibility() : std::vector<std::array<float, 4>>{};
    gpuMs_ += light_->stats().gpuMs + (visibility_ ? visibility_->stats().gpuMs : 0.0);
    // (a texel occurs once per point looked at: ranges of one chunk may touch the same one, so one thread)
    for (size_t i = 0; i < results.size() && i < chunk.places.size(); ++i) {
        const TraceResult& r = results[i];
        Page::Sum& s = page_->sums[chunk.places[i]];
        if (!finite(r.light) || !finite(r.along[0]) || !finite(r.along[1]) || !finite(r.along[2])) continue;
        s.light = s.light + r.light;
        s.along = s.along + Vec3{luminance(r.along[0]), luminance(r.along[1]), luminance(r.along[2])};
        s.back += r.back;
        s.open += r.sky;
        for (size_t c = 0; c < 4; ++c) s.mask[c] += seen.empty() ? 1.0f : seen[i][c];
        s.count += 1.0f;
    }
    if (chunk.last) page_->complete = true;
}

// ================================================================================== a page's textures

void LightmapBake::finishPage(Page& page) {
    const std::vector<uint32_t>& list = pageObjects_[page.index];
    const uint32_t size = settings_.pageSize;
    std::vector<Object> objects(list.size());
    JobSystem& jobs = JobSystem::instance();
    jobs.parallelFor(objects.size(), 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end && !cancel_; ++i) {
            Object& o = objects[i];
            o.index = list[i];
            const LightmapRect& r = header_.objects[o.index].rect;
            o.width = r.width, o.height = r.height;
            o.texels = objectTexels(objects_[o.index], o.width, o.height);
            o.values.assign(o.texels.size(), Values{});
            o.valid.assign(o.texels.size(), 0);
            std::vector<uint32_t> charts(o.texels.size());
            uint32_t shown = 0, good = 0;
            for (size_t t = 0; t < o.texels.size(); ++t) {
                charts[t] = o.texels[t].chart;
                if (charts[t] == Texel::kNone) continue;
                ++shown;
                const Page::Sum& s = page.sums[(r.y + t / o.width) * size + r.x + t % o.width];
                if (!(s.count > 0.0f)) continue;
                const float k = 1.0f / s.count;
                Values& v = o.values[t];
                v[kRed] = s.light.x * k, v[kGreen] = s.light.y * k, v[kBlue] = s.light.z * k;
                const float bright = luminance(s.light);
                const Vec3 m = bright > 1e-12f ? s.along * (1.0f / bright) : Vec3{};
                v[kX] = m.x, v[kY] = m.y, v[kZ] = m.z;
                v[kOpen] = s.open * k;
                for (size_t c = 0; c < 4; ++c) v[kMask + c] = s.mask[c] * k;
                o.valid[t] = s.back * k <= settings_.maxBackfaces;
                good += o.valid[t];
            }
            texels_ += shown;
            if (!good)  // all of it is inside something (or its faces are): as it is
                for (size_t t = 0; t < o.texels.size(); ++t) o.valid[t] = charts[t] != Texel::kNone;
            else if (good < shown)
                grow(o.width, o.height, o.values, o.valid, &charts, o.width + o.height);
        }
    });
    if (cancel_) return;
    if (settings_.denoise && !settings_.occlusionOnly) denoisePage(objects);
    if (cancel_) return;

    Images images(header_);
    if (!low_) low_ = std::make_unique<Images>(header_);
    const uint32_t cell = page.index % kLowsPerLayer, lowSize = size / kLowScale;
    const uint32_t lowX = cell % kLowScale * lowSize, lowY = cell / kLowScale * lowSize;
    jobs.parallelFor(objects.size(), 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end && !cancel_; ++i) {
            Object& o = objects[i];
            const LightmapRect& r = header_.objects[o.index].rect;
            // both sides of a cut show the same: every point along it is moved to the middle of both, by as little as can be
            const std::vector<SeamPoint> seams = objectSeams(objects_[o.index], o.width, o.height);
            for (int pass = 0; pass < 16 && !seams.empty(); ++pass)
                for (const SeamPoint& s : seams) {
                    float squares[2] = {};
                    Values at[2] = {};
                    for (int side = 0; side < 2; ++side)
                        for (int k = 0; k < 4; ++k) {
                            const float w = s.weight[side][k];
                            squares[side] += w * w;
                            for (size_t c = 0; c < kValues; ++c) at[side][c] += o.values[s.texel[side][k]][c] * w;
                        }
                    for (int side = 0; side < 2; ++side)
                        for (int k = 0; k < 4; ++k) {
                            const float w = s.weight[side][k] / squares[side] * 0.5f;
                            if (w == 0.0f) continue;
                            Values& v = o.values[s.texel[side][k]];
                            for (size_t c = 0; c < kValues; ++c) v[c] += (at[1 - side][c] - at[side][c]) * w;
                        }
                }
            // the bend goes with the light when textures are filtered, so it is made last, and spread over what shows nothing
            std::vector<std::array<float, kValues + 3>> texels(o.values.size());
            for (size_t t = 0; t < texels.size(); ++t) {
                std::copy(o.values[t].begin(), o.values[t].end(), texels[t].begin());
                Vec3 bend{o.values[t][kX], o.values[t][kY], o.values[t][kZ]};
                if (!settings_.occlusionOnly) bend = lightmapBend(bend, o.texels[t].normal);
                else if (const float l = std::sqrt(lengthSq(bend)); l > 1e-4f) bend = bend * (1.0f / l);
                texels[t][kValues] = bend.x, texels[t][kValues + 1] = bend.y, texels[t][kValues + 2] = bend.z;
                o.valid[t] = o.texels[t].chart != Texel::kNone;
            }
            grow(o.width, o.height, texels, o.valid, nullptr, o.width + o.height);
            const auto put = [](Images& to, uint32_t x, uint32_t y, const std::array<float, kValues + 3>& t) {
                Values v;
                std::copy(t.begin(), t.begin() + kValues, v.begin());
                to.set(x, y, v, {t[kValues], t[kValues + 1], t[kValues + 2]});
            };
            for (uint32_t y = 0; y < o.height; ++y)
                for (uint32_t x = 0; x < o.width; ++x) put(images, r.x + x, r.y + y, texels[size_t{y} * o.width + x]);
            // the small version: its first and last texels lie where the large one's do
            const uint32_t w = o.width / kLowScale, h = o.height / kLowScale;
            const float sx = w > 1 ? static_cast<float>(o.width - 1) / static_cast<float>(w - 1) : static_cast<float>(o.width);
            const float sy = h > 1 ? static_cast<float>(o.height - 1) / static_cast<float>(h - 1) : static_cast<float>(o.height);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const float cx = w > 1 ? static_cast<float>(x) * sx : static_cast<float>(o.width - 1) * 0.5f;
                    const float cy = h > 1 ? static_cast<float>(y) * sy : static_cast<float>(o.height - 1) * 0.5f;
                    std::array<float, kValues + 3> sum{};
                    float weight = 0.0f;
                    const auto from = [](float c, float s) { return static_cast<uint32_t>(std::max(std::ceil(c - s), 0.0f)); };
                    const auto to = [](float c, float s, uint32_t n) { return std::min(static_cast<uint32_t>(std::floor(c + s)), n - 1); };
                    for (uint32_t ty = from(cy, sy); ty <= to(cy, sy, o.height); ++ty)
                        for (uint32_t tx = from(cx, sx); tx <= to(cx, sx, o.width); ++tx) {
                            const float k = std::max(1.0f - std::fabs(static_cast<float>(tx) - cx) / sx, 0.0f) * std::max(1.0f - std::fabs(static_cast<float>(ty) - cy) / sy, 0.0f) *
                                            (o.texels[size_t{ty} * o.width + tx].chart != Texel::kNone ? 1.0f : 1e-3f);
                            for (size_t c = 0; c < sum.size(); ++c) sum[c] += texels[size_t{ty} * o.width + tx][c] * k;
                            weight += k;
                        }
                    for (float& v : sum) v /= std::max(weight, 1e-12f);
                    put(*low_, lowX + r.x / kLowScale + x, lowY + r.y / kLowScale + y, sum);
                }
        }
    });
    if (cancel_) return;
    write(page.index, images);
    if (cell + 1 == kLowsPerLayer || page.index + 1 == header_.pages.size()) {
        write(static_cast<uint32_t>(header_.pages.size()) + page.index / kLowsPerLayer, *low_);
        low_.reset();
    }
}

void LightmapBake::write(uint32_t texture, Images& images) {
    for (uint32_t k = 0; k < kLightmapLayers; ++k) {
        if (!header_.has[k] || cancel_) continue;
        std::string error;
        if (!compressTexture(images.layers[k], lightmapFormat(static_cast<LightmapLayer>(k)), TextureQuality::Normal, &error) ||
            !writer_.add(texture, static_cast<LightmapLayer>(k), images.layers[k].mips[0], &error))
            return fail(std::move(error));
    }
}

// The noise is taken out of images in which objects lie apart from each other, so that they do not mix.
void LightmapBake::denoisePage(std::vector<Object>& objects) {
    constexpr uint32_t kGap = 8;
    if (!lightbaking::hasDenoiser()) {
        report_.notes.push_back("no denoiser on this system: more samples take the noise out instead");
        settings_.denoise = false;
        return;
    }
    std::vector<uint32_t> order(objects.size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return objects[a].height != objects[b].height ? objects[a].height > objects[b].height : a < b; });
    const uint32_t size = settings_.pageSize + kGap;
    while (!order.empty() && !cancel_) {
        PagePacker packer(size, size);
        struct Placed {
            uint32_t object, x, y;
        };
        std::vector<Placed> placed;
        std::vector<uint32_t> rest;
        uint32_t used = 0;
        for (uint32_t i : order) {
            Placed p{i, 0, 0};
            if (packer.place(objects[i].width + kGap, objects[i].height + kGap, p.x, p.y)) placed.push_back(p), used = std::max(used, p.y + objects[i].height + kGap);
            else rest.push_back(i);
        }
        order = std::move(rest);
        const size_t texels = size_t{size} * used;
        std::vector<float> light(texels * 3), direction(texels * 3), out;
        std::vector<uint8_t> valid(texels);
        for (const Placed& p : placed) {
            const Object& o = objects[p.object];
            for (uint32_t y = 0; y < o.height; ++y)
                for (uint32_t x = 0; x < o.width; ++x) {
                    const size_t from = size_t{y} * o.width + x, to = size_t{p.y + y} * size + p.x + x;
                    valid[to] = o.valid[from];
                    for (size_t c = 0; c < 3; ++c) light[to * 3 + c] = o.values[from][kRed + c], direction[to * 3 + c] = o.values[from][kX + c];
                }
        }
        const auto run = [&](lightbaking::DenoiseKind kind, const std::vector<float>& pixels, size_t first) {
            std::string error;
            if (!lightbaking::denoise({kind, size, used, pixels, valid}, out, &error) || out.size() != pixels.size()) {
                report_.notes.push_back("not denoised: " + error);
                return false;
            }
            for (const Placed& p : placed) {
                Object& o = objects[p.object];
                for (uint32_t y = 0; y < o.height; ++y)
                    for (uint32_t x = 0; x < o.width; ++x)
                        if (o.valid[size_t{y} * o.width + x])
                            for (size_t c = 0; c < 3; ++c) o.values[size_t{y} * o.width + x][first + c] = out[(size_t{p.y + y} * size + p.x + x) * 3 + c];
            }
            return true;
        };
        if (!run(lightbaking::DenoiseKind::Light, light, kRed) || (settings_.directional && !run(lightbaking::DenoiseKind::Direction, direction, kX))) {
            settings_.denoise = false;
            return;
        }
    }
}

}  // namespace me::lightmaps
