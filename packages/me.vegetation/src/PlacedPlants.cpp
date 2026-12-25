#include "me/vegetation/PlacedPlants.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "PlantScatter.h"
#include "me/core/JobSystem.h"
#include "me/core/Profiler.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {
namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kKeepGrass = std::chrono::seconds(5);  // nobody looked at it this long: dropped

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

WorldPosition positionOf(const World& world, EntityId entity) {
    const auto* t = static_cast<const Transform*>(world.get(world.registry().idOf(kTransformName), entity));
    return t ? t->position : WorldPosition{};
}

}  // namespace

// ================================================================================ the ground

bool GroundGrid::valid() const {
    const uint64_t samples = uint64_t{columns} * rows;
    return columns >= 2 && rows >= 2 && std::isfinite(step) && step > 0.0f && std::isfinite(x0) && std::isfinite(z0) && heights.size() == samples &&
           (amounts.empty() || amounts.size() == samples);
}

bool GroundGrid::at(float x, float z, float& height, Vec3& normal, float& amount) const {
    const float u = (x - x0) / step, v = (z - z0) / step;
    if (!(u >= 0.0f && v >= 0.0f && u <= static_cast<float>(columns - 1) && v <= static_cast<float>(rows - 1))) return false;
    const uint32_t i = std::min(static_cast<uint32_t>(u), columns - 2), j = std::min(static_cast<uint32_t>(v), rows - 2);
    const float s = u - static_cast<float>(i), t = v - static_cast<float>(j);
    const size_t k = size_t{j} * columns + i;
    const float a = heights[k], b = heights[k + 1], c = heights[k + columns], d = heights[k + columns + 1];
    height = (a * (1.0f - s) + b * s) * (1.0f - t) + (c * (1.0f - s) + d * s) * t;
    if (!std::isfinite(a + b + c + d)) return false;
    const float dx = ((b - a) * (1.0f - t) + (d - c) * t) / step, dz = ((c - a) * (1.0f - s) + (d - b) * s) / step;
    const float length = std::sqrt(dx * dx + 1.0f + dz * dz);
    normal = {-dx / length, 1.0f / length, -dz / length};
    amount = 1.0f;
    if (!amounts.empty()) amount = (amounts[k] * (1.0f - s) + amounts[k + 1] * s) * (1.0f - t) + (amounts[k + columns] * (1.0f - s) + amounts[k + columns + 1] * s) * t;
    return true;
}

// ================================================================================ a patch

PlantPatch::PlantPatch(uint64_t name, EntityId on, Plant kind, std::span<const PlantPlace> places) : id(name), entity(on), plant(std::move(kind)) {
    ME_PROFILE_SCOPE("Vegetation: placing plants");
    std::vector<PlantInstance> plants;
    plants.reserve(places.size());
    float x1 = -INFINITY, z1 = -INFINITY;
    x0 = z0 = INFINITY;
    for (size_t i = 0; i < places.size(); ++i) {
        const PlantPlace& p = places[i];
        const float turn = p.rotation.x * p.rotation.x + p.rotation.y * p.rotation.y + p.rotation.z * p.rotation.z + p.rotation.w * p.rotation.w;
        if (!finite(p.position) || !std::isfinite(turn) || !std::isfinite(p.scale) || !(p.scale > 0.0f)) continue;
        PlantInstance& out = plants.emplace_back();
        out.position = p.position;
        if (turn > 1e-6f) {
            const float n = 1.0f / std::sqrt(turn);
            out.rotation = {p.rotation.x * n, p.rotation.y * n, p.rotation.z * n, p.rotation.w * n};
        }
        out.scale = p.scale;
        out.color = p.color;
        out.x = static_cast<int32_t>(i);
        // (from the place: a piece that comes back thins out the same way)
        out.order = PlantRandom(static_cast<uint32_t>(i), 1, std::bit_cast<int32_t>(p.position.x), std::bit_cast<int32_t>(p.position.z)).unit();
        if (plant.collision && plant.collisionRadius > 0.0f) {
            const Vec3 up = rotate(out.rotation, {0.0f, 1.0f, 0.0f});
            overhang_ = std::max(overhang_, p.scale * (plant.collisionRadius + plant.collisionHeight * std::sqrt(up.x * up.x + up.z * up.z)));
        }
        maxScale_ = std::max(maxScale_, p.scale);
        x0 = std::min(x0, p.position.x);
        z0 = std::min(z0, p.position.z);
        x1 = std::max(x1, p.position.x);
        z1 = std::max(z1, p.position.z);
    }
    listed_ = plants.size();
    if (plants.empty()) {
        x0 = z0 = 0.0f;
        return;
    }
    // cells of a few hundred plants, but not many more cells than plants
    const float width = x1 - x0, depth = z1 - z0, count = static_cast<float>(plants.size());
    cell = std::clamp(std::sqrt(width * depth / count) * 24.0f, 12.0f, 256.0f);
    while (std::ceil(width / cell) * std::ceil(depth / cell) > 16.0f + 4.0f * count || std::max(width, depth) / cell > 65535.0f) cell *= 2.0f;
    columns = static_cast<uint32_t>(std::max(std::ceil(width / cell), 1.0f));
    rows = static_cast<uint32_t>(std::max(std::ceil(depth / cell), 1.0f));
    std::vector<std::shared_ptr<PlantCell>> cells(size_t{columns} * rows);
    for (auto& c : cells) c = std::make_shared<PlantCell>();
    for (const PlantInstance& p : plants) {
        const uint32_t x = std::min(static_cast<uint32_t>((p.position.x - x0) / cell), columns - 1), z = std::min(static_cast<uint32_t>((p.position.z - z0) / cell), rows - 1);
        cells[size_t{z} * columns + x]->plants.push_back(p);
    }
    for (auto& c : cells) {
        sortByOrder(c->plants.begin(), c->plants.end());
        finishCell(*c);
        slots_.push_back({std::move(c), false, {}});
    }
}

PlantPatch::PlantPatch(uint64_t name, EntityId on, Plant kind, GroundGrid ground, const WorldPosition& corner, uint32_t seed)
    : id(name), entity(on), plant(std::move(kind)), ground_(std::move(ground)), cornerX_(corner.exactX()), cornerZ_(corner.exactZ()), seed_(seed), maxScale_(plant.scaleMax) {
    x0 = ground_.x0;
    z0 = ground_.z0;
    const float width = ground_.width(), depth = ground_.depth();
    cell = std::clamp(plant.spacing * 24.0f, 12.0f, 256.0f);
    // (whole cells: the last ones do not reach beyond the ground)
    cell = std::max(width, depth) / std::ceil(std::max(width, depth) / cell);
    columns = static_cast<uint32_t>(std::max(std::ceil(width / cell - 1e-3f), 1.0f));
    rows = static_cast<uint32_t>(std::max(std::ceil(depth / cell - 1e-3f), 1.0f));
    slots_.resize(size_t{columns} * rows);
}

PlantPatch::~PlantPatch() = default;

bool PlantPatch::heights(float& low, float& high) const {
    if (listed_ == 0) return false;
    low = INFINITY;
    high = -INFINITY;
    for (const Slot& s : slots_) {  // (a list's cells never change)
        if (s.cell->plants.empty()) continue;
        low = std::min(low, s.cell->minHeight);
        high = std::max(high, s.cell->maxHeight);
    }
    return true;
}

// The grass of a cell: a place in every square of `spacing`, counted from the world's origin (Scatter.h).
std::shared_ptr<PlantCell> PlantPatch::grow(uint32_t x, uint32_t z) const {
    ME_PROFILE_SCOPE("Vegetation: grass of a cell");
    auto made = std::make_shared<PlantCell>();
    const float left = x0 + static_cast<float>(x) * cell, back = z0 + static_cast<float>(z) * cell;
    const float right = x + 1 == columns ? x0 + ground_.width() : x0 + static_cast<float>(x + 1) * cell;
    const float front = z + 1 == rows ? z0 + ground_.depth() : z0 + static_cast<float>(z + 1) * cell;
    const double spacing = static_cast<double>(plant.spacing);
    const auto square = [&](double at) { return static_cast<int32_t>(std::clamp(std::floor(at / spacing), -2.0e9, 2.0e9)); };
    const int32_t firstX = square(cornerX_ + static_cast<double>(left)), lastX = square(cornerX_ + static_cast<double>(right));
    const int32_t firstZ = square(cornerZ_ + static_cast<double>(back)), lastZ = square(cornerZ_ + static_cast<double>(front));
    for (int32_t j = firstZ; j <= lastZ; ++j)
        for (int32_t i = firstX; i <= lastX; ++i) {
            PlantRandom random(plant.id, seed_, i, j);
            const float chance = random.unit(), jx = random.unit(), jz = random.unit();
            const auto place = [&](int32_t s, float r, double corner) {
                return static_cast<float>((s + 0.5 + (static_cast<double>(r) - 0.5) * static_cast<double>(plant.jitter)) * spacing - corner);
            };
            const float lx = place(i, jx, cornerX_), lz = place(j, jz, cornerZ_);
            if (!(lx >= left && lx < right && lz >= back && lz < front) || !(chance < plant.amount)) continue;
            float height = 0.0f, amount = 0.0f;
            Vec3 normal;
            if (!ground_.at(lx, lz, height, normal, amount) || !(chance < plant.amount * amount * onSlope(plant, normal))) continue;
            PlantInstance& p = made->plants.emplace_back();
            p.x = i;
            p.z = j;
            varyPlant(plant, random, lx, height, lz, normal, p);
        }
    sortByOrder(made->plants.begin(), made->plants.end());
    finishCell(*made);
    return made;
}

std::shared_ptr<const PlantCell> PlantPatch::at(uint32_t x, uint32_t z, bool wait) const {
    if (x >= columns || z >= rows) return nullptr;
    const size_t i = size_t{z} * columns + x;
    if (listed_ > 0) return slots_[i].cell;
    {
        std::lock_guard lock(mutex_);
        Slot& s = slots_[i];
        s.used = Clock::now();
        if (s.cell || (s.making && !wait)) return s.cell;
        if (!wait) {
            if (!PlacedPlants::instance().startJob()) return nullptr;  // (asked for again in the next frame)
            s.making = true;
        }
    }
    const auto make = [](const PlantPatch& p, uint32_t cx, uint32_t cz, size_t index) {
        std::shared_ptr<const PlantCell> made = p.grow(cx, cz);
        std::lock_guard lock(p.mutex_);
        Slot& s = p.slots_[index];
        s.making = false;
        if (!s.cell) s.cell = std::move(made);  // (somebody who waited may have been faster)
        return s.cell;
    };
    if (wait) return make(*this, x, z, i);
    JobSystem::instance().run(
        [self = shared_from_this(), make, x, z, i]() mutable {
            make(*self, x, z, i);
            self.reset();
            PlacedPlants::instance().endJob();
        },
        JobSystem::Priority::Background);
    return nullptr;
}

void PlantPatch::dropUnused(Clock::time_point before) const {
    if (listed_ > 0) return;
    std::lock_guard lock(mutex_);
    for (Slot& s : slots_)
        if (s.cell && s.used < before) s.cell.reset();
}

// ================================================================================ worlds

PlacedPlants& PlacedPlants::instance() {
    static PlacedPlants* placed = new PlacedPlants();  // never destroyed: jobs may still run while the process ends
    return *placed;
}

uint64_t PlacedPlants::keep(const World& world, std::shared_ptr<const PlantPatch> patch) {
    std::lock_guard lock(mutex_);
    List& list = worlds_[&world];
    if (list.size() >= tidyAt_) {  // (a world nothing draws or bumps into: nobody else notices that its entities went)
        std::erase_if(list, [&](const auto& p) { return !world.alive(p->entity) && worldOf_.erase(p->id) > 0; });
        tidyAt_ = std::max<size_t>(256, list.size() * 2);
    }
    const uint64_t id = patch->id;
    list.insert(std::upper_bound(list.begin(), list.end(), id, [](uint64_t a, const auto& p) { return a < p->id; }), std::move(patch));
    worldOf_[id] = &world;
    return id;
}

uint64_t PlacedPlants::add(const World& world, EntityId entity, const Plant& kind, std::span<const PlantPlace> places) {
    if (!world.alive(entity) || places.empty()) return 0;
    uint64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        id = ++lastId_;
    }
    auto patch = std::make_shared<const PlantPatch>(id, entity, kind, places);
    return patch->listed() ? keep(world, std::move(patch)) : 0;
}

uint64_t PlacedPlants::addGrass(const World& world, EntityId entity, const Plant& kind, GroundGrid ground, uint32_t seed) {
    if (!world.alive(entity) || !ground.valid() || !std::isfinite(kind.spacing) || !(kind.spacing > 0.0f)) return 0;
    uint64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        id = ++lastId_;
    }
    return keep(world, std::make_shared<const PlantPatch>(id, entity, kind, std::move(ground), positionOf(world, entity), seed));
}

bool PlacedPlants::remove(uint64_t patch) {
    std::lock_guard lock(mutex_);
    const auto it = worldOf_.find(patch);
    if (it == worldOf_.end()) return false;
    List& list = worlds_[it->second];
    list.erase(std::lower_bound(list.begin(), list.end(), patch, [](const auto& p, uint64_t id) { return p->id < id; }));
    worldOf_.erase(it);
    return true;
}

bool PlacedPlants::has(uint64_t patch) const {
    std::lock_guard lock(mutex_);
    return worldOf_.contains(patch);
}

void PlacedPlants::forget(const World& world) {
    std::lock_guard lock(mutex_);
    const auto it = worlds_.find(&world);
    if (it == worlds_.end()) return;
    for (const auto& p : it->second) worldOf_.erase(p->id);
    worlds_.erase(it);
}

std::vector<PlacedPlants::Placed> PlacedPlants::in(const World& world) {
    std::vector<Placed> out;
    std::lock_guard lock(mutex_);
    const auto it = worlds_.find(&world);
    if (it == worlds_.end()) return out;
    std::erase_if(it->second, [&](const auto& p) { return !world.alive(p->entity) && worldOf_.erase(p->id) > 0; });
    out.reserve(it->second.size());
    for (const auto& p : it->second) out.push_back({p, positionOf(world, p->entity)});
    return out;
}

void PlacedPlants::trim() {
    const Clock::time_point now = Clock::now();
    std::lock_guard lock(mutex_);
    if (now - trimmed_ < std::chrono::seconds(1)) return;
    trimmed_ = now;
    for (const auto& [world, list] : worlds_)
        for (const auto& p : list) p->dropUnused(now - kKeepGrass);
}

bool PlacedPlants::startJob() {
    std::lock_guard lock(jobsMutex_);
    if (jobs_ >= std::max<size_t>(JobSystem::instance().workers(), 1) * 2) return false;
    ++jobs_;
    return true;
}

void PlacedPlants::endJob() {
    std::lock_guard lock(jobsMutex_);
    --jobs_;
    idle_.notify_all();
}

void PlacedPlants::finishJobs() {
    std::unique_lock lock(jobsMutex_);
    idle_.wait(lock, [&] { return jobs_ == 0; });
}

}  // namespace me
