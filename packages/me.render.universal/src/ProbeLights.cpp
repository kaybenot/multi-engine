#include "ProbeLights.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

#include "me/core/JobSystem.h"
#include "me/core/Log.h"

namespace me::render {
namespace {

constexpr uint32_t kHeaderRows = 6;          // of a volume in the table
constexpr float kAnchorRange = 1024.0f;      // the camera may be this far from a table's origin before it is made anew
constexpr uint32_t kCoarseCells[3] = {32, 16, 32};
constexpr uint64_t kKeepFrames = 600;        // a grid nobody asked for stays this long
constexpr uint32_t kMostLines = 16384;       // of the table: what every device takes
constexpr float kArrives = 1.0f / 24.0f;     // a tile that comes late is all there after this many frames
constexpr uint32_t kLightingAtOnce = 4;      // tiles lit at the same time
constexpr uint32_t kMostDepth = 2048;        // of a 3D texture, on every device
constexpr uint32_t kMostLayers = 256;
constexpr uint32_t kMapsABrick = 4;           // maps a side of a layer for each brick a side of one
constexpr uint32_t kMapSide = ProbeGrid::kMapSide;

struct Box {
    Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    void add(Vec3 p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    void add(const Box& b) {
        add(b.lo);
        add(b.hi);
    }
};

bool same(const ProbeVolume& a, const ProbeVolume& b) {
    return a.grid == b.grid && a.corner.x == b.corner.x && a.corner.y == b.corner.y && a.corner.z == b.corner.z && a.corner.rest.x == b.corner.rest.x &&
           a.corner.rest.y == b.corner.rest.y && a.corner.rest.z == b.corner.rest.z && a.rotation.x == b.rotation.x && a.rotation.y == b.rotation.y &&
           a.rotation.z == b.rotation.z && a.rotation.w == b.rotation.w && a.strength == b.strength && a.blendDistance == b.blendDistance && a.priority == b.priority && a.range == b.range && a.id == b.id;
}

float strongest(Vec3 v) { return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}); }

// The light changed so much that a tile lit by `a` shows it.
bool differs(const DistantLight& a, const DistantLight& b) {
    const float all = std::max({strongest(a.up), strongest(a.horizon), strongest(a.down), strongest(a.sun), strongest(b.up), strongest(b.horizon), strongest(b.down), strongest(b.sun)});
    const float apart = std::max({strongest(a.up - b.up), strongest(a.horizon - b.horizon), strongest(a.down - b.down), strongest(a.sun - b.sun)});
    if (apart > all * 0.01f) return true;
    return std::max(strongest(a.sun), strongest(b.sun)) > all * 0.01f && dot(a.toSun, b.toSun) < 0.99996f;  // (half a degree)
}

}  // namespace

// ================================================================================== textures

uint32_t ProbeLights::Slots::take() {
    if (free.empty()) return next++;
    const uint32_t slot = free.back();
    free.pop_back();
    return slot;
}

uint32_t ProbeLights::Rows::take(uint32_t rows) {
    const size_t count = std::max((rows + kBlock - 1) / kBlock, 1u);
    while (from < used.size() && used[from]) ++from;
    size_t run = 0;
    for (size_t i = from; i < used.size(); ++i) {
        run = used[i] ? 0 : run + 1;
        if (run == count) {
            std::fill(used.begin() + static_cast<std::ptrdiff_t>(i + 1 - count), used.begin() + static_cast<std::ptrdiff_t>(i + 1), true);
            return static_cast<uint32_t>((i + 1 - count) * kBlock);
        }
    }
    const size_t first = used.size() - run;
    used.resize(first + count);
    std::fill(used.begin() + static_cast<std::ptrdiff_t>(first), used.end(), true);
    return static_cast<uint32_t>(first * kBlock);
}
void ProbeLights::Rows::give(uint32_t first, uint32_t rows) {
    const size_t at = first / kBlock, count = std::max((rows + kBlock - 1) / kBlock, 1u);
    std::fill(used.begin() + static_cast<std::ptrdiff_t>(at), used.begin() + static_cast<std::ptrdiff_t>(at + count), false);
    from = std::min(from, at);
}

bool ProbeLights::createImage(Image& out, const char* name, rhi::TextureType type, rhi::Format format, uint32_t x, uint32_t y, uint32_t z, uint32_t layers) {
    rhi::TextureDesc desc;
    desc.name = name;
    desc.type = type;
    desc.format = format;
    desc.width = x;
    desc.height = y;
    desc.depth = z;
    desc.layers = layers;
    desc.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc;
    Image made;
    made.image = device_->createTexture(desc);
    if (!made.image) return false;
    made.desc = desc;
    rhi::ViewDesc view;
    view.type = type == rhi::TextureType::Tex3D ? rhi::ViewType::Tex3D : layers > 0 && format == rhi::Format::R16Float ? rhi::ViewType::Tex2DArray : rhi::ViewType::Tex2D;
    view.format = format;
    view.aspect = rhi::aspect::Color;
    view.mipCount = 1;
    view.layerCount = layers;
    made.view = device_->createView(made.image, view);
    if (!made.view) {
        device_->destroyTexture(made.image);
        return false;
    }
    // (the placeholder holds nothing)
    const uint32_t wide = &out == &light_ ? 4 : kMapsABrick * kMapSide;  // texels of a brick, across
    Grown& grown = &out == &table_ ? grownTable_ : &out == &light_ ? grownLight_ : grownVisibility_;
    destroyImage(grown.old);
    if (out.ready && out.desc.width > 1) grown = {out, out.desc.width / wide};
    else destroyImage(out);
    out = made;
    return true;
}

void ProbeLights::destroyImage(Image& image) {
    if (image.view) device_->destroyView(image.view);
    if (image.image) device_->destroyTexture(image.image);
    image = {};
}

bool ProbeLights::init(rhi::Device& device, std::string* error) {
    device_ = &device;
    // placeholders: the shaders do not read them while there are no probes
    if (createImage(table_, "Light probes: table", rhi::TextureType::Tex2D, rhi::Format::RGBA32Float, 1, 1, 1, 1) &&
        createImage(light_, "Light probes: light", rhi::TextureType::Tex3D, rhi::Format::RGBA16Float, 1, 1, 1, 1) &&
        createImage(visibility_, "Light probes: visibility", rhi::TextureType::Tex2D, rhi::Format::R16Float, 1, 1, 1, 1)) {
        device.immediate([&](rhi::CommandList& cmd) {
            const uint32_t zero[4] = {};
            rhi::BufferTextureCopy copy;
            copy.texture.width = copy.texture.height = 1;
            stage(table_, zero, 16, copy);
            stage(light_, zero, 8, copy);
            stage(visibility_, zero, 4, copy);
            flush(cmd);
        });
        return true;
    }
    if (error) *error = "light probe textures";
    return false;
}

void ProbeLights::shutdown() {
    if (!device_) return;
    for (Image* i : {&table_, &light_, &visibility_}) destroyImage(*i);
    dropGrown();
    screen_.shutdown();
    tiles_.clear();
    grids_.clear();
    targets_.clear();
    lighting_ = 0;
    device_ = nullptr;
}

void ProbeLights::dropTarget(uint32_t target) {
    const auto it = targets_.find(target);
    if (it == targets_.end()) return;
    if (it->second.rowCount) rows_.give(it->second.row, it->second.rowCount);
    targets_.erase(it);
}

uint64_t ProbeLights::gpuBytes() const { return rhi::textureBytes(table_.desc) + rhi::textureBytes(light_.desc) + rhi::textureBytes(visibility_.desc); }

// Keeps the bytes until flush() copies them. (Offsets are multiples of 16: every format's texel fits.)
void ProbeLights::stage(Image& image, const void* data, uint64_t bytes, rhi::BufferTextureCopy copy) {
    copy.bufferOffset = staging_.size();
    staging_.resize((staging_.size() + bytes + 15) & ~size_t{15});
    std::memcpy(staging_.data() + copy.bufferOffset, data, bytes);
    uploads_.push_back({image.image, copy});
}

void ProbeLights::dropGrown() {
    for (Grown* g : {&grownTable_, &grownLight_, &grownVisibility_}) destroyImage(g->old);
}

// Copies what the smaller textures held to where the larger ones keep it. A row of slots stays together: a layer only ever gets
// wider by doubling.
void ProbeLights::copyGrown(rhi::CommandList& cmd) {
    const rhi::Stages shaders = rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader;
    const auto copy = [&](Grown& from, Image& to, uint32_t slots, uint32_t each, uint32_t width, uint32_t height, uint32_t depth) {
        if (!from.old.image) return;
        std::vector<rhi::TextureCopy> copies;
        const auto region = [&](uint32_t slot, uint32_t across, uint32_t many) {
            rhi::TextureRegion r;
            r.x = static_cast<int32_t>(slot % across * width);
            r.y = static_cast<int32_t>(slot / across % across * height);
            const uint32_t layer = slot / (across * across);
            if (depth > 1) r.z = static_cast<int32_t>(layer * depth);
            else r.baseLayer = layer;
            r.width = many * width;
            r.height = height;
            r.depth = depth;
            return r;
        };
        const uint32_t was = from.side * each, is = side_ * each;
        const uint32_t layers = depth > 1 ? from.old.desc.depth / depth : from.old.desc.layers;
        slots = std::min(slots, was * was * layers);
        for (uint32_t slot = 0; slot < slots; slot += was) {
            const uint32_t many = std::min(was, slots - slot);
            copies.push_back({region(slot, was, many), region(slot, is, many)});
        }
        rhi::imageBarrier(cmd, from.old.image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, shaders, 0, rhi::stage::Copy, rhi::access::TransferRead);
        rhi::imageBarrier(cmd, to.image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::TopOfPipe, 0, rhi::stage::Copy, rhi::access::TransferWrite);
        cmd.copyTexture(from.old.image, rhi::Layout::TransferSrc, to.image, rhi::Layout::TransferDst, copies);
        rhi::imageBarrier(cmd, to.image, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, rhi::access::TransferWrite, shaders,
                          rhi::access::ShaderSampledRead);
        to.ready = true;
    };
    if (grownTable_.old.image) {
        rhi::TextureCopy whole;
        whole.src.width = kRow;
        whole.src.height = grownTable_.old.desc.height;
        whole.dst = whole.src;
        rhi::imageBarrier(cmd, grownTable_.old.image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, shaders, 0, rhi::stage::Copy, rhi::access::TransferRead);
        rhi::imageBarrier(cmd, table_.image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::TopOfPipe, 0, rhi::stage::Copy, rhi::access::TransferWrite);
        cmd.copyTexture(grownTable_.old.image, rhi::Layout::TransferSrc, table_.image, rhi::Layout::TransferDst, {&whole, 1});
        rhi::imageBarrier(cmd, table_.image, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, rhi::access::TransferWrite, shaders,
                          rhi::access::ShaderSampledRead);
        table_.ready = true;
    }
    copy(grownLight_, light_, brickSlots_.next, 1, 4, 4, 12);
    copy(grownVisibility_, visibility_, mapSlots_.next, kMapsABrick, kMapSide, kMapSide, 1);
    dropGrown();
}

void ProbeLights::flush(rhi::CommandList& cmd) {
    copyGrown(cmd);
    for (auto& [key, t] : tiles_) t.lightStaged = false;
    // (one nothing is written into yet, such as the maps while no wall is near a probe: the shaders do not read it, but it is bound)
    const auto readable = [&] {
        for (Image* image : {&table_, &light_, &visibility_})
            if (!std::exchange(image->ready, true))
                rhi::imageBarrier(cmd, image->image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::ShaderReadOnly, rhi::stage::TopOfPipe, 0,
                                  rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader, rhi::access::ShaderSampledRead);
    };
    if (uploads_.empty()) return readable();
    const rhi::Buffer buffer = device_->createBuffer({staging_.size(), rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Light probes upload"});
    if (void* mapped = buffer ? device_->mapped(buffer) : nullptr) {
        std::memcpy(mapped, staging_.data(), staging_.size());
        device_->flush(buffer, 0, staging_.size());
        const rhi::Stages shaders = rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader;
        std::vector<rhi::BufferTextureCopy> copies;
        for (Image* image : {&table_, &light_, &visibility_}) {
            copies.clear();
            for (const Upload& u : uploads_)
                if (u.texture == image->image) copies.push_back(u.copy);
            if (copies.empty()) continue;
            rhi::imageBarrier(cmd, image->image, rhi::aspect::Color, image->ready ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined, rhi::Layout::TransferDst,
                              image->ready ? shaders : rhi::stage::TopOfPipe, 0, rhi::stage::Copy, rhi::access::TransferWrite);
            cmd.copyBufferToTexture(buffer, image->image, rhi::Layout::TransferDst, copies);
            rhi::imageBarrier(cmd, image->image, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, rhi::access::TransferWrite,
                              shaders, rhi::access::ShaderSampledRead);
            image->ready = true;
        }
    }
    readable();
    if (buffer) device_->destroyBuffer(buffer);
    staging_.clear();
    uploads_.clear();
}

// ================================================================================== grids and their tiles

ProbeLights::Stats ProbeLights::stats() const {
    Stats s;
    s.tiles = static_cast<uint32_t>(tiles_.size());
    const uint64_t now = device_ ? device_->frameNumber() : 0;
    for (const auto& [key, g] : grids_)
        if (g.lastUsed == now) s.waiting += g.waiting;
    for (const auto& [key, t] : tiles_) s.waiting += t.lighting != nullptr;
    return s;
}

ProbeLights::Grid* ProbeLights::gridOf(const ProbeVolume& volume) {
    const GridKey key = keyOf(volume);
    if (const auto found = grids_.find(key); found != grids_.end()) return &found->second;
    if (!volume.grid->valid()) return nullptr;
    Grid g;
    g.grid = volume.grid;
    g.id = volume.id;
    g.corner = volume.corner;
    const uint32_t count = g.grid->tileCount();
    g.tiles.assign(count, nullptr);
    g.before.assign(count, nullptr);
    g.late.assign(count, 0);
    g.there.assign(count, 0.0f);
    // The one it takes the place of: what was there is there, wherever the new one begins.
    const Grid* last = nullptr;
    for (const auto& [other, o] : grids_)
        if (volume.id != 0 && other.id == volume.id && o.lastUsed + 8 > device_->frameNumber() && o.grid->spacing == g.grid->spacing && o.grid->tileBricks == g.grid->tileBricks &&
            (!last || o.lastUsed > last->lastUsed))
            last = &o;
    if (last) {
        const float tile = 3.0f * g.grid->spacing * static_cast<float>(g.grid->tileBricks);
        const Vec3 way = rotate(conjugate(volume.rotation), volume.corner - last->corner) * (1.0f / tile);
        const auto step = [](float v) { return static_cast<int64_t>(std::llround(v)); };
        const int64_t by[3] = {step(way.x), step(way.y), step(way.z)};
        const uint32_t nx = g.grid->tilesX(), ny = g.grid->tilesY(), ox = last->grid->tilesX(), oy = last->grid->tilesY(), oz = last->grid->tilesZ();
        for (uint32_t i = 0; i < count; ++i) {
            const int64_t x = i % nx + by[0], y = i / nx % ny + by[1], z = i / nx / ny + by[2];
            g.late[i] = 1;
            if (x < 0 || y < 0 || z < 0 || x >= ox || y >= oy || z >= oz) continue;
            const auto was = static_cast<uint32_t>(x + ox * (y + int64_t{oy} * z));
            g.late[i] = last->late[was] || !last->grid->has(was);
            g.there[i] = last->there[was];
            g.before[i] = const_cast<Tile*>(last->shown(was));
        }
        g.fresh = false;
    }
    g.rows = std::max(count, 1u);
    g.row = rows_.take(g.rows);
    return &grids_.emplace(key, std::move(g)).first->second;
}

ProbeLights::Tile* ProbeLights::tileOf(const std::shared_ptr<const ProbeTile>& tile, const ProbeGrid& grid, uint64_t id) {
    const TileKey key{tile.get(), tile->followsDay() ? id : 0};
    if (const auto found = tiles_.find(key); found != tiles_.end()) return &found->second;
    if (!tile->valid(grid.tileBricks, grid.suns.size())) return nullptr;
    Tile t;
    t.tile = tile;
    t.lit = !tile->followsDay();
    t.bricks.resize(tile->bricks.size());
    for (uint32_t& slot : t.bricks) slot = brickSlots_.take();
    t.maps.resize(tile->visibility.size() / ProbeTile::kMapTexels);
    for (uint32_t& slot : t.maps) slot = mapSlots_.take();
    t.fine = static_cast<uint32_t>(std::countr_zero(grid.tileBricks));
    for (const ProbeTile::Brick& b : tile->bricks) t.fine = std::min(t.fine, b.level);
    t.tileBricks = grid.tileBricks;
    const uint32_t side = grid.tileBricks >> t.fine;
    t.indexRows = side * side * side;
    t.index = rows_.take(t.indexRows);
    t.cornerRows = static_cast<uint32_t>(tile->corners.size());
    if (t.cornerRows) t.corners = rows_.take(t.cornerRows);
    return &tiles_.emplace(key, std::move(t)).first->second;
}

// Has a tile lit by the sky and the sun of now, when its turn comes. True: it may be shown.
bool ProbeLights::follow(const std::shared_ptr<const ProbeGrid>& grid, Tile& t, const DistantLight& day) {
    if (!t.lighting && (!t.relit || differs(t.of, day))) wanted_.push_back({&t, grid, day});
    return t.lit;
}

// Some at once: those without any light first, then those that had theirs the longest ago. While the sun moves every tile wants new light
// in every frame: were the first ones always first, the others would keep the noon's until late at night.
void ProbeLights::lightNext() {
    if (lighting_ < kLightingAtOnce && !wanted_.empty()) {
        std::stable_sort(wanted_.begin(), wanted_.end(), [](const Wanted& a, const Wanted& b) { return a.tile->relit != b.tile->relit ? !a.tile->relit : a.tile->since < b.tile->since; });
        for (Wanted& w : wanted_) {
            if (lighting_ >= kLightingAtOnce) break;
            Tile& t = *w.tile;
            if (t.lighting) continue;  // (in two volumes)
            ++lighting_;
            t.next = w.day;
            t.since = device_->frameNumber();
            t.lighting = std::make_shared<Lighting>();
            JobSystem::instance().run([into = t.lighting, grid = std::move(w.grid), tile = t.tile, day = w.day] {
                into->out = relight(*grid, *tile, day);
                into->done.store(true, std::memory_order_release);
            });
        }
    }
    wanted_.clear();
}

void ProbeLights::takeLight(Tile& t) {
    if (!t.lighting || !t.lighting->done.load(std::memory_order_acquire)) return;
    t.light = std::move(t.lighting->out);
    t.lighting.reset();
    --lighting_;
    t.of = t.next;
    t.relit = t.lit = true;
    if (t.uploaded) stageLight(t);
    for (auto& [key, g] : grids_)
        if (std::find(g.tiles.begin(), g.tiles.end(), &t) != g.tiles.end() || std::find(g.before.begin(), g.before.end(), &t) != g.before.end()) g.changed = true;  // (its scale)
}

// The tiles of a volume within `range` of the camera (which is where in the grid: m from its corner, along its axes).
void ProbeLights::gather(Grid& g, const ProbeVolume& volume, Vec3 camera, float range, const DistantLight* day) {
    const ProbeGrid& grid = *g.grid;
    const uint64_t now = device_->frameNumber();
    if (g.lastUsed != now) g.waiting = 0;
    g.lastUsed = now;
    g.corner = volume.corner;
    const float tile = 3.0f * grid.spacing * static_cast<float>(grid.tileBricks);
    const uint32_t dims[3] = {grid.tilesX(), grid.tilesY(), grid.tilesZ()};
    const float at[3] = {camera.x, camera.y, camera.z};
    uint32_t lo[3], hi[3];
    for (int a = 0; a < 3; ++a) {
        const float from = std::floor((at[a] - range) / tile), to = std::floor((at[a] + range) / tile);
        if (!(to >= 0.0f) || !(from < static_cast<float>(dims[a]))) return;
        lo[a] = static_cast<uint32_t>(std::max(from, 0.0f));
        hi[a] = std::min(to < 1e6f ? static_cast<uint32_t>(to) : UINT32_MAX, dims[a] - 1);
    }
    struct Missing {
        float far;
        uint32_t index;
    };
    std::vector<Missing> missing;
    std::vector<Tile*> toLight;
    DistantLight local;
    if (day) {
        local = *day;
        local.toSun = rotate(conjugate(volume.rotation), day->toSun);
    }
    for (uint32_t z = lo[2]; z <= hi[2]; ++z)
        for (uint32_t y = lo[1]; y <= hi[1]; ++y)
            for (uint32_t x = lo[0]; x <= hi[0]; ++x) {
                const uint32_t p[3] = {x, y, z}, index = x + dims[0] * (y + dims[1] * z);
                float far = 0.0f;
                for (int a = 0; a < 3; ++a) {
                    const float low = static_cast<float>(p[a]) * tile, d = std::max({low - at[a], at[a] - low - tile, 0.0f});
                    far += d * d;
                }
                if (far > range * range) continue;
                Tile*& t = g.tiles[index];
                if (g.before[index]) g.before[index]->lastUsed = now;
                if (!t) {
                    if (const auto held = index < grid.tiles.size() ? grid.tiles[index] : nullptr) {
                        if (held->bricks.empty()) {
                            g.changed |= g.before[index] != nullptr;
                            g.before[index] = nullptr;
                            continue;
                        }
                        t = tileOf(held, grid, g.id);
                        g.changed = true;
                    } else if (grid.source && grid.source->has(index)) missing.push_back({far, index});
                }
                if (!t) continue;
                t->lastUsed = now;
                if (t->tile->followsDay()) {
                    followsDay_ = true;
                    if (!day) t->lit = true;  // (with the light of its bake until the sky is known)
                    else if (g.fresh && !t->relit) toLight.push_back(t);
                    else if (!follow(g.grid, *t, local)) ++g.waiting;
                }
            }
    std::sort(missing.begin(), missing.end(), [](const Missing& a, const Missing& b) { return a.far < b.far; });
    for (const Missing& m : missing) {
        const auto held = grid.source->tile(m.index);
        Tile* t = held ? tileOf(held, grid, g.id) : nullptr;
        if (!held) ++g.waiting;
        if (!t) continue;
        t->lastUsed = now;
        g.tiles[m.index] = t;
        g.changed = true;
        if (t->tile->followsDay()) {
            followsDay_ = true;
            if (!day) t->lit = true;
            else if (g.fresh) toLight.push_back(t);
            else follow(g.grid, *t, local);
        }
    }
    JobSystem::instance().parallelFor(toLight.size(), 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            Tile& t = *toLight[i];
            t.light = relight(*g.grid, *t.tile, local);
            t.of = local;
            t.since = now;
            t.relit = t.lit = true;
        }
    });
    for (Tile* t : toLight)
        if (t->uploaded) stageLight(*t);
}

// Tiles that were there from the start show at once, later ones over some frames.
void ProbeLights::arrive(Grid& g) {
    const uint64_t now = device_->frameNumber();
    if (g.lastStep == now && !g.fresh) return;
    g.lastStep = now;
    g.arriving = false;
    for (size_t i = 0; i < g.tiles.size(); ++i) {
        float& there = g.there[i];
        const float last = there;
        if (g.before[i] && (g.shown(i) != g.before[i] || !g.grid->has(static_cast<uint32_t>(i)))) g.before[i] = nullptr, g.changed = true;
        if (!g.shown(i)) there = 0.0f;
        else if (there < 1.0f) there = g.fresh ? 1.0f : std::min(there + kArrives, 1.0f);
        if (there >= 1.0f) g.late[i] = 0;
        g.changed |= there != last;
        g.arriving |= there > 0.0f && there < 1.0f;
    }
    g.fresh = false;
}

void ProbeLights::dropUnused() {
    const uint64_t now = device_->frameNumber();
    for (auto it = grids_.begin(); it != grids_.end();) {
        Grid& g = it->second;
        if (g.lastUsed + kKeepFrames >= now) {
            ++it;
            continue;
        }
        rows_.give(g.row, g.rows);
        // (a view that is not drawn any more keeps no grid alive; its table is made anew when it is)
        for (auto& [id, t] : targets_)
            if (std::any_of(t.volumes.begin(), t.volumes.end(), [&](const ProbeVolume& v) { return keyOf(v) == it->first; })) t.valid = false, t.volumes.clear();
        it = grids_.erase(it);
    }
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        Tile& t = it->second;
        if (t.lastUsed + kKeepFrames >= now) {
            ++it;
            continue;
        }
        for (const uint32_t slot : t.bricks) brickSlots_.give(slot);
        for (const uint32_t slot : t.maps) mapSlots_.give(slot);
        rows_.give(t.index, t.indexRows);
        if (t.cornerRows) rows_.give(t.corners, t.cornerRows);
        if (t.lighting) --lighting_;
        for (auto& [key, g] : grids_)
            for (std::vector<Tile*>* all : {&g.tiles, &g.before})
                for (Tile*& held : *all)
                    if (held == &t) held = nullptr, g.changed = true;
        it = tiles_.erase(it);
    }
}

bool ProbeLights::ensureTextures() {
    // layers of side x side bricks: small scenes take little, large ones stay inside what a texture may have
    const uint32_t bricks = std::max(brickSlots_.next, 1u), maps = std::max(mapSlots_.next, 1u);
    uint32_t side = side_;
    const auto layers = [&](uint32_t count, uint32_t each) { return (count + side * side * each - 1) / (side * side * each); };
    constexpr uint32_t kMapsLayer = kMapsABrick * kMapsABrick;
    while (side < 128 && std::max(layers(bricks, 1), layers(maps, kMapsLayer)) > 16) side *= 2;
    const uint32_t lines = std::bit_ceil(std::max(static_cast<uint32_t>((rows_.used.size() * kBlock + kRow - 1) / kRow), 1u));
    if (layers(bricks, 1) > kMostDepth / 12 || layers(maps, kMapsLayer) > kMostLayers || lines > kMostLines) {
        if (!saidFull_) logError("light probes: more bricks of probes than the graphics card's textures can hold: the probes are not drawn (wider spacing, a shorter range or fewer volumes)");
        saidFull_ = true;
        return false;
    }
    const auto grown = [](uint32_t need, uint32_t have, uint32_t most) { return need <= have ? have : std::min(std::max(need, have + have / 2), most); };
    const bool anew = side != side_ || light_.desc.width != side * 4;
    const uint32_t lightLayers = grown(layers(bricks, 1), anew ? 0 : light_.desc.depth / 12, kMostDepth / 12);
    const uint32_t mapLayers = grown(layers(maps, kMapsLayer), anew ? 0 : visibility_.desc.layers, kMostLayers);
    side_ = side;
    bool ok = true, lost = false;
    if (anew || lightLayers != light_.desc.depth / 12)
        ok &= createImage(light_, "Light probes: light", rhi::TextureType::Tex3D, rhi::Format::RGBA16Float, side * 4, side * 4, lightLayers * 12, 1), lost = true;
    if (anew || mapLayers != visibility_.desc.layers)
        ok &= createImage(visibility_, "Light probes: visibility", rhi::TextureType::Tex2D, rhi::Format::R16Float, side * kMapsABrick * kMapSide, side * kMapsABrick * kMapSide, 1, mapLayers), lost = true;
    if (table_.desc.width != kRow || table_.desc.height < lines)
        ok &= createImage(table_, "Light probes: table", rhi::TextureType::Tex2D, rhi::Format::RGBA32Float, kRow, lines, 1, 1), lost = true;
    if (lost) {
        // (light staged this frame was for the texture before)
        for (auto& [key, t] : tiles_) t.uploaded &= !t.lightStaged;
        for (auto& [key, g] : grids_) g.changed = true;
        for (auto& [id, t] : targets_) t.valid = false;
    }
    if (!ok && !saidFull_) {
        logError("light probes: no graphics memory for their textures");
        saidFull_ = true;
    }
    return ok;
}

void ProbeLights::stageRows(uint32_t first, const float* rows, uint32_t count) {
    while (count > 0) {  // (to the end of a line, whole lines, the rest)
        const uint32_t x = first % kRow, wide = x || count < kRow ? std::min(count, kRow - x) : kRow, high = wide == kRow ? count / kRow : 1;
        rhi::BufferTextureCopy copy;
        copy.texture.x = static_cast<int32_t>(x);
        copy.texture.y = static_cast<int32_t>(first / kRow);
        copy.texture.width = wide;
        copy.texture.height = high;
        stage(table_, rows, uint64_t{wide} * high * 16, copy);
        first += wide * high;
        rows += size_t{wide} * high * 4;
        count -= wide * high;
    }
}

void ProbeLights::stageLight(Tile& t) {
    t.lightStaged = true;
    const std::vector<uint16_t>& light = t.relit ? t.light.light : t.tile->light;
    for (size_t i = 0; i < t.bricks.size(); ++i) {
        const uint32_t slot = t.bricks[i];
        rhi::BufferTextureCopy copy;
        copy.texture.x = static_cast<int32_t>(slot % side_ * 4);
        copy.texture.y = static_cast<int32_t>(slot / side_ % side_ * 4);
        copy.texture.z = static_cast<int32_t>(slot / (side_ * side_) * 12);
        copy.texture.width = copy.texture.height = 4;
        copy.texture.depth = 12;
        stage(light_, light.data() + i * ProbeTile::kLightValues, ProbeTile::kLightValues * 2, copy);
    }
}

// The directory: per tile its index, its scale, and how far the light goes at its corners.
void ProbeLights::stageGrid(const Grid& g) {
    const ProbeGrid& grid = *g.grid;
    const uint32_t nx = grid.tilesX(), ny = grid.tilesY(), nz = grid.tilesZ();
    // what a tile is worth to its neighbours: one that is empty or beside the box takes nothing away
    const auto worth = [&](uint32_t of, int64_t x, int64_t y, int64_t z) {
        if (x < 0 || y < 0 || z < 0 || x >= nx || y >= ny || z >= nz) return 1.0f;
        const auto i = static_cast<uint32_t>(x + int64_t{nx} * (y + int64_t{ny} * z));
        if (i != of && g.late[i]) return 1.0f;
        return g.tiles[i] || g.before[i] ? g.there[i] : grid.has(i) && !(i < grid.tiles.size() && grid.tiles[i]) ? 0.0f : 1.0f;
    };
    const bool whole = !g.arriving && g.waiting == 0 && !grid.source;
    std::vector<float> rows(size_t{g.rows} * 4, 0.0f);
    for (uint32_t i = 0; i < g.tiles.size(); ++i) {
        const Tile* t = g.shown(i);
        if (!t) continue;
        float* row = &rows[size_t{i} * 4];
        row[0] = static_cast<float>(t->index + t->fine + 1);
        row[1] = t->scale();
        uint32_t corners[2] = {0xFFFFFFu, 0xFFFFFFu};
        if (!whole)
            for (uint32_t c = 0; c < 8; ++c) {
                const int64_t x = i % nx + (c & 1), y = i / nx % ny + ((c >> 1) & 1), z = i / nx / ny + (c >> 2);
                float least = 1.0f;
                for (int k = 0; k < 8; ++k) least = std::min(least, worth(i, x - (k & 1), y - ((k >> 1) & 1), z - (k >> 2)));
                const uint32_t shift = (c & 3) * 6;
                corners[c >> 2] = (corners[c >> 2] & ~(63u << shift)) | (static_cast<uint32_t>(least * 63.0f + 0.5f) << shift);
            }
        row[2] = static_cast<float>(corners[0]);
        row[3] = static_cast<float>(corners[1]);
    }
    stageRows(g.row, rows.data(), g.rows);
}

void ProbeLights::stageTile(Tile& r, uint32_t tileBricks) {
    const ProbeTile& g = *r.tile;
    stageLight(r);
    std::vector<float> index(size_t{std::max(r.indexRows, r.cornerRows)} * 4, 0.0f);
    for (size_t i = 0; i < g.corners.size(); ++i) {
        const ProbeTile::Corner& c = g.corners[i];
        const float of = c.map == ProbeTile::kUnknown ? -2.0f : c.map == ProbeTile::kInWall ? -1.0f : c.map == ProbeTile::kOpen ? 0.0f : static_cast<float>(r.maps[c.map] + 1);
        const float row[4] = {of, c.moved.x, c.moved.y, c.moved.z};
        std::memcpy(&index[i * 4], row, sizeof row);
    }
    stageRows(r.corners, index.data(), r.cornerRows);
    std::fill(index.begin(), index.end(), 0.0f);
    const uint32_t side = tileBricks >> r.fine;
    for (size_t i = 0; i < g.bricks.size(); ++i) {
        const ProbeTile::Brick& b = g.bricks[i];
        const float entry[4] = {static_cast<float>(r.bricks[i] + 1), b.probes == ProbeTile::kNone ? 0.0f : static_cast<float>(r.corners + b.probes * ProbeTile::kBrickProbes),
                                static_cast<float>((b.guarded & 0x3FFFu) | (b.level << 14)), static_cast<float>(b.guarded >> 14)};
        const uint32_t covers = 1u << (b.level - r.fine), at[3] = {b.x >> r.fine, b.y >> r.fine, b.z >> r.fine};
        for (uint32_t z = at[2]; z < at[2] + covers; ++z)
            for (uint32_t y = at[1]; y < at[1] + covers; ++y)
                for (uint32_t x = at[0]; x < at[0] + covers; ++x) std::memcpy(&index[(x + size_t{side} * (y + size_t{side} * z)) * 4], entry, sizeof entry);
    }
    stageRows(r.index, index.data(), r.indexRows);
    // maps in slots beside each other go in one copy
    const uint32_t across = side_ * kMapsABrick;
    std::vector<uint16_t> texels;
    for (size_t i = 0; i < r.maps.size();) {
        const uint32_t slot = r.maps[i];
        size_t end = i + 1;
        while (end < r.maps.size() && r.maps[end] == slot + (end - i) && r.maps[end] % across != 0) ++end;
        const size_t count = end - i, width = count * kMapSide;
        texels.resize(width * kMapSide);
        for (size_t m = 0; m < count; ++m)
            for (size_t y = 0; y < kMapSide; ++y)
                std::memcpy(&texels[y * width + m * kMapSide], g.visibility.data() + (i + m) * ProbeTile::kMapTexels + y * kMapSide, kMapSide * 2);
        rhi::BufferTextureCopy copy;
        copy.texture.x = static_cast<int32_t>(slot % across * kMapSide);
        copy.texture.y = static_cast<int32_t>(slot / across % across * kMapSide);
        copy.texture.baseLayer = slot / (across * across);
        copy.texture.width = static_cast<uint32_t>(width);
        copy.texture.height = kMapSide;
        stage(visibility_, texels.data(), texels.size() * 2, copy);
        i = end;
    }
}

// ================================================================================== a view's table

void ProbeLights::buildTable(TargetTable& t, Vec3 origin, Vec3 camera, float range) {
    const auto round = [](float v) { return std::round(v / kAnchorRange) * kAnchorRange; };
    t.anchor = Vec3{round(origin.x + camera.x), round(origin.y + camera.y), round(origin.z + camera.z)};
    t.camera = origin + camera - t.anchor;
    // the volumes near the camera, as boxes around them
    struct Placed {
        const ProbeVolume* volume;
        Vec3 corner;
        Box box;
    };
    std::vector<Placed> placed;
    Box all;
    for (const ProbeVolume& v : t.volumes) {
        Placed p{&v, v.corner - t.anchor, {}};
        const Vec3 size = v.grid->size();
        for (int i = 0; i < 8; ++i) p.box.add(p.corner + rotate(v.rotation, Vec3{i & 1 ? size.x : 0.0f, i & 2 ? size.y : 0.0f, i & 4 ? size.z : 0.0f}));
        const Vec3 near{std::clamp(t.camera.x, p.box.lo.x, p.box.hi.x), std::clamp(t.camera.y, p.box.lo.y, p.box.hi.y), std::clamp(t.camera.z, p.box.lo.z, p.box.hi.z)};
        if (lengthSq(near - t.camera) > range * range) continue;
        all.add(p.box);
        placed.push_back(p);
    }
    t.rows.clear();
    t.dims[0] = t.dims[1] = t.dims[2] = 0;
    if (placed.empty()) return;
    // asked first: the higher priority, then the closer probes, then the smaller box
    std::stable_sort(placed.begin(), placed.end(), [](const Placed& a, const Placed& b) { return probeVolumeBefore(*a.volume, *b.volume); });
    all.lo = Vec3{std::max(all.lo.x, t.camera.x - range), std::max(all.lo.y, t.camera.y - range), std::max(all.lo.z, t.camera.z - range)};
    all.hi = Vec3{std::min(all.hi.x, t.camera.x + range), std::min(all.hi.y, t.camera.y + range), std::min(all.hi.z, t.camera.z + range)};
    const Vec3 extent = all.hi - all.lo;
    t.cell = std::max({extent.x / kCoarseCells[0], extent.y / kCoarseCells[1], extent.z / kCoarseCells[2], 1.0f}) * 1.001f;
    t.corner = all.lo;
    const float size[3] = {extent.x, extent.y, extent.z};
    for (int a = 0; a < 3; ++a) t.dims[a] = std::clamp(static_cast<uint32_t>(std::floor(size[a] / t.cell)) + 1u, 1u, kCoarseCells[a]);
    const size_t cells = size_t{t.dims[0]} * t.dims[1] * t.dims[2];
    std::vector<std::vector<uint32_t>> found(cells);
    const auto cellOf = [&](float v, float lo, uint32_t dim) {
        return static_cast<uint32_t>(std::clamp(static_cast<int64_t>(std::floor((v - lo) / t.cell)), int64_t{0}, int64_t{dim} - 1));
    };
    for (uint32_t i = 0; i < placed.size(); ++i) {
        const Box& b = placed[i].box;
        for (uint32_t z = cellOf(b.lo.z, t.corner.z, t.dims[2]); z <= cellOf(b.hi.z, t.corner.z, t.dims[2]); ++z)
            for (uint32_t y = cellOf(b.lo.y, t.corner.y, t.dims[1]); y <= cellOf(b.hi.y, t.corner.y, t.dims[1]); ++y)
                for (uint32_t x = cellOf(b.lo.x, t.corner.x, t.dims[0]); x <= cellOf(b.hi.x, t.corner.x, t.dims[0]); ++x)
                    found[x + t.dims[0] * (y + size_t{t.dims[1]} * z)].push_back(i);
    }
    size_t lists = 0;
    for (const auto& f : found)
        if (f.size() > 3) lists += (f.size() + 3) / 4;
    const size_t volumesAt = cells + lists;
    const auto rows = static_cast<uint32_t>(volumesAt + placed.size() * kHeaderRows);
    if (rows != t.rowCount) {
        if (t.rowCount) rows_.give(t.row, t.rowCount);
        t.rowCount = rows;
        t.row = rows_.take(rows);
    }
    t.rows.assign(size_t{rows} * 4, 0.0f);
    const uint32_t first = t.row;
    const auto header = [&](uint32_t volume) { return static_cast<float>(first + volumesAt + size_t{volume} * kHeaderRows); };
    size_t list = cells;
    for (size_t c = 0; c < cells; ++c) {
        const auto& f = found[c];
        float* row = &t.rows[c * 4];
        row[0] = static_cast<float>(f.size());
        if (f.size() <= 3) {
            for (size_t i = 0; i < f.size(); ++i) row[1 + i] = header(f[i]);
            continue;
        }
        row[1] = static_cast<float>(first + list);
        for (size_t i = 0; i < f.size(); ++i) t.rows[list * 4 + i] = header(f[i]);
        list += (f.size() + 3) / 4;
    }
    for (size_t i = 0; i < placed.size(); ++i) {
        const ProbeVolume& v = *placed[i].volume;
        const ProbeGrid& g = *v.grid;
        const float k = 1.0f / g.spacing;
        float* row = &t.rows[(volumesAt + i * kHeaderRows) * 4];
        const Vec3 axes[3] = {rotate(v.rotation, {1, 0, 0}), rotate(v.rotation, {0, 1, 0}), rotate(v.rotation, {0, 0, 1})};
        for (int a = 0; a < 3; ++a) {
            const float r[4] = {axes[a].x * k, axes[a].y * k, axes[a].z * k, -dot(axes[a], placed[i].corner) * k};
            std::memcpy(row + a * 4, r, sizeof r);
        }
        const float rest[12] = {static_cast<float>(g.bricksX * 3), static_cast<float>(g.bricksY * 3), static_cast<float>(g.bricksZ * 3),
                                static_cast<float>(grids_.at(keyOf(v)).row),
                                static_cast<float>(g.tilesX()), static_cast<float>(g.tilesY() * 256 + g.tileBricks),
                                v.blendDistance > 0.0f ? g.spacing / v.blendDistance : 1e6f, std::max(v.strength, 0.0f),
                                ProbeGrid::kOffSurface, ProbeTile::kHides, g.spacing, std::max(v.range, 0.0f)};
        std::memcpy(row + 12, rest, sizeof rest);
    }
}

void ProbeLights::prepare(rhi::CommandList& cmd, uint32_t target, const std::vector<ProbeVolume>& volumes, Vec3 origin, Vec3 camera, float range, const DistantLight* day) {
    std::fill(std::begin(frameData_), std::end(frameData_), 0.0f);
    followsDay_ = false;
    if (volumes.empty()) {
        dropTarget(target);
        if (!grids_.empty() || !tiles_.empty()) dropUnused();
        return;
    }
    dropUnused();
    for (auto& [key, t] : tiles_) takeLight(t);
    std::vector<ProbeVolume> usable;
    usable.reserve(volumes.size());
    for (const ProbeVolume& v : volumes) {
        if (!v.grid || !(v.strength >= 0.0f)) continue;
        if (Grid* g = gridOf(v)) {
            const float seen = v.range > 0.0f ? std::min(v.range, range) : range;
            gather(*g, v, rotate(conjugate(v.rotation), (origin - v.corner) + camera), seen, day);
            usable.push_back(v);
        }
    }
    lightNext();
    for (const ProbeVolume& v : usable) arrive(grids_.at(keyOf(v)));
    TargetTable& t = targets_[target];
    const auto stale = [&] {
        if (!t.valid || t.volumes.size() != usable.size() || !std::equal(usable.begin(), usable.end(), t.volumes.begin(), same)) return true;
        const Vec3 moved = origin + camera - t.anchor;
        // (the coarse grid ends at the range: it follows the camera in steps)
        return std::max({std::abs(moved.x), std::abs(moved.y), std::abs(moved.z)}) > kAnchorRange || lengthSq(moved - t.camera) > range * range * 0.01f;
    };
    if (stale()) {
        t.volumes = usable;
        buildTable(t, origin, camera, range * 1.1f);
        t.valid = false;
    }
    if (!ensureTextures()) {
        staging_.clear();
        uploads_.clear();
        dropGrown();
        for (auto& [key, tile] : tiles_) tile.uploaded = tile.lightStaged = false;
        return;
    }
    for (auto& [key, tile] : tiles_) {
        if (tile.uploaded || !tile.lit) continue;
        stageTile(tile, tile.tileBricks);
        tile.uploaded = true;
    }
    for (auto& [key, g] : grids_) {
        if (!g.changed || g.lastUsed != device_->frameNumber()) continue;
        stageGrid(g);
        g.changed = false;
    }
    if (!t.valid) stageRows(t.row, t.rows.data(), static_cast<uint32_t>(t.rows.size() / 4));
    t.valid = true;
    flush(cmd);
    if (t.rows.empty()) return;
    const Vec3 offset = origin - t.anchor;
    const float side = static_cast<float>(side_);
    // (the coarse grid's corner carries the first line of the table: cells are counted from there)
    const float data[16] = {offset.x, offset.y, offset.z, 1.0f / t.cell,
                            t.corner.x, t.corner.y, t.corner.z, static_cast<float>(t.dims[0] | (t.dims[1] << 8) | (t.dims[2] << 16)),
                            1.0f, side, 1.0f / (4.0f * side), 1.0f / static_cast<float>(light_.desc.depth),
                            1.0f / (static_cast<float>(kMapsABrick * kMapSide) * side), static_cast<float>(t.row), 0.0f, 0.0f};
    std::memcpy(frameData_, data, sizeof data);
}

}  // namespace me::render
