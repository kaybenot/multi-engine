#include "ProbeLights.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"

namespace me::render {
namespace {

constexpr uint32_t kHeaderRows = 6;          // of a volume in the table
constexpr float kAnchorRange = 1024.0f;      // the camera may be this far from a table's origin before it is made anew
constexpr uint32_t kCoarseCells[3] = {32, 16, 32};
constexpr uint64_t kKeepFrames = 600;        // a grid nobody asked for stays this long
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
           a.rotation.z == b.rotation.z && a.rotation.w == b.rotation.w && a.strength == b.strength && a.blendDistance == b.blendDistance && a.priority == b.priority;
}

}  // namespace

// ================================================================================== textures

uint32_t ProbeLights::Slots::take() {
    if (free.empty()) return next++;
    const uint32_t slot = free.back();
    free.pop_back();
    return slot;
}

uint32_t ProbeLights::Lines::take(uint32_t count) {
    uint32_t run = 0;
    for (uint32_t i = 0; i < used.size(); ++i) {
        run = used[i] ? 0 : run + 1;
        if (run == count) {
            std::fill(used.begin() + (i + 1 - count), used.begin() + (i + 1), true);
            return i + 1 - count;
        }
    }
    const uint32_t first = static_cast<uint32_t>(used.size()) - run;
    used.resize(first + count);
    std::fill(used.begin() + first, used.end(), true);
    return first;
}
void ProbeLights::Lines::give(uint32_t first, uint32_t count) { std::fill(used.begin() + first, used.begin() + first + count, false); }

bool ProbeLights::createImage(Image& out, const char* name, rhi::TextureType type, rhi::Format format, uint32_t x, uint32_t y, uint32_t z, uint32_t layers) {
    rhi::TextureDesc desc;
    desc.name = name;
    desc.type = type;
    desc.format = format;
    desc.width = x;
    desc.height = y;
    desc.depth = z;
    desc.layers = layers;
    desc.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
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
    destroyImage(out);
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
    residents_.clear();
    targets_.clear();
    device_ = nullptr;
}

void ProbeLights::dropTarget(uint32_t target) {
    const auto it = targets_.find(target);
    if (it == targets_.end()) return;
    if (it->second.lines) lines_.give(it->second.line, it->second.lines);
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

void ProbeLights::flush(rhi::CommandList& cmd) {
    if (uploads_.empty()) return;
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
    if (buffer) device_->destroyBuffer(buffer);
    staging_.clear();
    uploads_.clear();
}

// ================================================================================== grids

ProbeLights::Resident* ProbeLights::resident(const std::shared_ptr<const ProbeGrid>& grid) {
    const auto found = residents_.find(grid.get());
    if (found != residents_.end()) return &found->second;
    if (!grid->valid()) return nullptr;
    Resident r;
    r.grid = grid;
    r.bricks.resize(grid->bricks.size());
    for (uint32_t& slot : r.bricks) slot = brickSlots_.take();
    r.maps.resize(grid->visibility.size() / ProbeGrid::kMapTexels);
    for (uint32_t& slot : r.maps) slot = mapSlots_.take();
    r.lines = std::max((grid->bricksX * grid->bricksY * grid->bricksZ + static_cast<uint32_t>(grid->corners.size()) + kRow - 1) / kRow, 1u);
    r.line = lines_.take(r.lines);
    return &residents_.emplace(grid.get(), std::move(r)).first->second;
}

void ProbeLights::dropUnused() {
    const uint64_t now = device_->frameNumber();
    for (auto it = residents_.begin(); it != residents_.end();) {
        Resident& r = it->second;
        if (r.lastUsed + kKeepFrames >= now) {
            ++it;
            continue;
        }
        for (const uint32_t slot : r.bricks) brickSlots_.give(slot);
        for (const uint32_t slot : r.maps) mapSlots_.give(slot);
        lines_.give(r.line, r.lines);
        // (a view that is not drawn any more keeps no grid alive; its table is made anew when it is)
        for (auto& [id, t] : targets_)
            if (std::any_of(t.volumes.begin(), t.volumes.end(), [&](const ProbeVolume& v) { return v.grid == r.grid; })) t.valid = false, t.volumes.clear();
        it = residents_.erase(it);
    }
}

bool ProbeLights::ensureTextures() {
    // layers of side x side bricks: small scenes take little, large ones stay inside what a texture may have
    const uint32_t bricks = std::max(brickSlots_.next, 1u), maps = std::max(mapSlots_.next, 1u);
    uint32_t side = side_;
    const auto layers = [&](uint32_t count, uint32_t each) { return (count + side * side * each - 1) / (side * side * each); };
    constexpr uint32_t kMapsLayer = kMapsABrick * kMapsABrick;
    while (side < 32 && std::max(layers(bricks, 1), layers(maps, kMapsLayer)) > 16) side *= 2;
    if (layers(bricks, 1) > kMostDepth / 12 || layers(maps, kMapsLayer) > kMostLayers) {
        if (!saidFull_) logError("light probes: more bricks of probes than the graphics card's textures can hold: the probes are not drawn (wider spacing or fewer volumes)");
        saidFull_ = true;
        return false;
    }
    const auto grown = [](uint32_t need, uint32_t have, uint32_t most) { return need <= have ? have : std::min(std::max(need, have + have / 2), most); };
    const bool anew = side != side_ || light_.desc.width != side * 4;
    const uint32_t lightLayers = grown(layers(bricks, 1), anew ? 0 : light_.desc.depth / 12, kMostDepth / 12);
    const uint32_t mapLayers = grown(layers(maps, kMapsLayer), anew ? 0 : visibility_.desc.layers, kMostLayers);
    const uint32_t lines = std::bit_ceil(std::max(static_cast<uint32_t>(lines_.used.size()), 1u));
    side_ = side;
    bool ok = true, lost = false;
    if (anew || lightLayers != light_.desc.depth / 12)
        ok &= createImage(light_, "Light probes: light", rhi::TextureType::Tex3D, rhi::Format::RGBA16Float, side * 4, side * 4, lightLayers * 12, 1), lost = true;
    if (anew || mapLayers != visibility_.desc.layers)
        ok &= createImage(visibility_, "Light probes: visibility", rhi::TextureType::Tex2D, rhi::Format::R16Float, side * kMapsABrick * kMapSide, side * kMapsABrick * kMapSide, 1, mapLayers), lost = true;
    if (table_.desc.width != kRow || table_.desc.height < lines)
        ok &= createImage(table_, "Light probes: table", rhi::TextureType::Tex2D, rhi::Format::RGBA32Float, kRow, lines, 1, 1), lost = true;
    if (lost) {
        for (auto& [grid, r] : residents_) r.uploaded = false;
        for (auto& [id, t] : targets_) t.valid = false;
    }
    if (!ok && !saidFull_) {
        logError("light probes: no graphics memory for their textures");
        saidFull_ = true;
    }
    return ok;
}

void ProbeLights::stageResident(const Resident& r) {
    const ProbeGrid& g = *r.grid;
    std::vector<float> index(size_t{r.lines} * kRow * 4, 0.0f);
    const uint32_t lists = g.bricksX * g.bricksY * g.bricksZ;  // the row where `corners` begin
    for (size_t i = 0; i < g.corners.size(); ++i) {
        const ProbeGrid::Corner& c = g.corners[i];
        const float of = c.map == ProbeGrid::kUnknown ? -2.0f : c.map == ProbeGrid::kInWall ? -1.0f : c.map == ProbeGrid::kOpen ? 0.0f : static_cast<float>(r.maps[c.map] + 1);
        const float row[4] = {of, c.moved.x, c.moved.y, c.moved.z};
        std::memcpy(&index[(lists + i) * 4], row, sizeof row);
    }
    for (size_t i = 0; i < g.bricks.size(); ++i) {
        const ProbeGrid::Brick& b = g.bricks[i];
        const uint32_t slot = r.bricks[i];
        rhi::BufferTextureCopy copy;
        copy.texture.x = static_cast<int32_t>(slot % side_ * 4);
        copy.texture.y = static_cast<int32_t>(slot / side_ % side_ * 4);
        copy.texture.z = static_cast<int32_t>(slot / (side_ * side_) * 12);
        copy.texture.width = copy.texture.height = 4;
        copy.texture.depth = 12;
        stage(light_, g.light.data() + i * ProbeGrid::kLightValues, ProbeGrid::kLightValues * 2, copy);
        const float entry[4] = {static_cast<float>(slot + 1), b.probes == ProbeGrid::kNone ? 0.0f : static_cast<float>(r.line * kRow + lists + b.probes * ProbeGrid::kBrickProbes),
                                static_cast<float>((b.guarded & 0x3FFFu) | (b.level << 14)), static_cast<float>(b.guarded >> 14)};
        const uint32_t covers = 1u << b.level;
        for (uint32_t z = b.z; z < std::min(b.z + covers, g.bricksZ); ++z)
            for (uint32_t y = b.y; y < std::min(b.y + covers, g.bricksY); ++y)
                for (uint32_t x = b.x; x < std::min(b.x + covers, g.bricksX); ++x)
                    std::memcpy(&index[(x + size_t{g.bricksX} * (y + size_t{g.bricksY} * z)) * 4], entry, sizeof entry);
    }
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
                std::memcpy(&texels[y * width + m * kMapSide], g.visibility.data() + (i + m) * ProbeGrid::kMapTexels + y * kMapSide, kMapSide * 2);
        rhi::BufferTextureCopy copy;
        copy.texture.x = static_cast<int32_t>(slot % across * kMapSide);
        copy.texture.y = static_cast<int32_t>(slot / across % across * kMapSide);
        copy.texture.baseLayer = slot / (across * across);
        copy.texture.width = static_cast<uint32_t>(width);
        copy.texture.height = kMapSide;
        stage(visibility_, texels.data(), texels.size() * 2, copy);
        i = end;
    }
    rhi::BufferTextureCopy copy;
    copy.texture.y = static_cast<int32_t>(r.line);
    copy.texture.width = kRow;
    copy.texture.height = r.lines;
    stage(table_, index.data(), index.size() * 4, copy);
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
    const size_t volumesAt = cells + lists, rows = volumesAt + placed.size() * kHeaderRows;
    const uint32_t lines = static_cast<uint32_t>((rows + kRow - 1) / kRow);
    if (lines != t.lines) {
        if (t.lines) lines_.give(t.line, t.lines);
        t.lines = lines;
        t.line = lines_.take(lines);
    }
    t.rows.assign(size_t{lines} * kRow * 4, 0.0f);
    const uint32_t first = t.line * kRow;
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
                                static_cast<float>(residents_.at(v.grid.get()).line * kRow),
                                static_cast<float>(g.bricksX), static_cast<float>(g.bricksY),
                                v.blendDistance > 0.0f ? g.spacing / v.blendDistance : 1e6f, std::max(v.strength, 0.0f) * g.scale,
                                ProbeGrid::kOffSurface, ProbeGrid::kHides, g.spacing, 0.0f};
        std::memcpy(row + 12, rest, sizeof rest);
    }
}

void ProbeLights::prepare(rhi::CommandList& cmd, uint32_t target, const std::vector<ProbeVolume>& volumes, Vec3 origin, Vec3 camera, float range) {
    std::fill(std::begin(frameData_), std::end(frameData_), 0.0f);
    if (volumes.empty()) {
        dropTarget(target);
        if (!residents_.empty()) dropUnused();
        return;
    }
    dropUnused();
    std::vector<ProbeVolume> usable;
    usable.reserve(volumes.size());
    for (const ProbeVolume& v : volumes) {
        if (!v.grid || v.grid->bricks.empty() || !(v.strength >= 0.0f)) continue;
        if (Resident* r = resident(v.grid)) {
            r->lastUsed = device_->frameNumber();
            usable.push_back(v);
        }
    }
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
    if (!ensureTextures()) return;
    if (!t.valid && !t.rows.empty()) {
        rhi::BufferTextureCopy copy;
        copy.texture.y = static_cast<int32_t>(t.line);
        copy.texture.width = kRow;
        copy.texture.height = t.lines;
        stage(table_, t.rows.data(), t.rows.size() * 4, copy);
    }
    t.valid = true;
    for (auto& [grid, r] : residents_) {
        if (r.uploaded) continue;
        stageResident(r);
        r.uploaded = true;
    }
    flush(cmd);
    if (t.rows.empty()) return;
    const Vec3 offset = origin - t.anchor;
    const float side = static_cast<float>(side_);
    // (the coarse grid's corner carries the first line of the table: cells are counted from there)
    const float data[16] = {offset.x, offset.y, offset.z, 1.0f / t.cell,
                            t.corner.x, t.corner.y, t.corner.z, static_cast<float>(t.dims[0] | (t.dims[1] << 8) | (t.dims[2] << 16)),
                            1.0f, side, 1.0f / (4.0f * side), 1.0f / static_cast<float>(light_.desc.depth),
                            1.0f / (static_cast<float>(kMapsABrick * kMapSide) * side), static_cast<float>(t.line * kRow), 0.0f, 0.0f};
    std::memcpy(frameData_, data, sizeof data);
}

}  // namespace me::render
