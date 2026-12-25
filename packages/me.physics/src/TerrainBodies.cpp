#include "TerrainBodies.h"

#include <Jolt/Geometry/RayAABox.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>

#include <Jolt/Core/TempAllocator.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <string>

#include "GroundSeams.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/physics/HeightFieldCollision.h"

namespace me::physics {

namespace {

constexpr float kLeadSeconds = 3.0f;  // how long before something gets to a terrain it is asked for ...
constexpr float kLeadMeters = 48.0f;  // ... and how near, however slow it moves
constexpr double kKeepSeconds = 5.0;  // needed this lately: stays, also over the limit

constexpr uint32_t kBlockSize = 4;    // samples a side of a block of Jolt's height fields
// m a ground may be dug or raised while the game runs before its shape is made anew (tens of milliseconds): heights are
// kept in 65536 steps over the whole range, so this costs a few millimeters of precision.
constexpr float kChangeRoom = 64.0f;

void (*g_jolt)() = nullptr;

// 8 bits per sample also where the ground is flat and fewer would do: anybody may dig there.
JPH::ShapeSettings::ShapeResult makeShape(const std::vector<float>& heights, uint32_t samples, float cell) {
    float low = FLT_MAX, high = -FLT_MAX;
    for (const float h : heights)
        if (h != kHeightFieldHole) low = std::min(low, h), high = std::max(high, h);
    JPH::HeightFieldShapeSettings settings(heights.data(), JPH::Vec3::sZero(), JPH::Vec3(cell, 1.0f, cell), samples);
    settings.mUserData = kTerrainShape | samples;  // (GroundSeams.h)
    settings.mBlockSize = kBlockSize;
    settings.mBitsPerSample = 8;
    if (low <= high) {
        settings.mMinHeightValue = low - kChangeRoom;
        settings.mMaxHeightValue = high + kChangeRoom;
    }
    return settings.Create();
}

std::shared_ptr<HeightFieldShapeAsset> readShape(const std::filesystem::path& file, std::string* error) {
    if (g_jolt) g_jolt();
    HeightFieldCollision hf;
    if (!readHeightFieldCollision(file, hf, error)) return nullptr;
    const JPH::ShapeSettings::ShapeResult result = makeShape(hf.heights, hf.samples, hf.cellSize);
    if (result.HasError()) {
        if (error) *error = "terrain collider of " + file.filename().string() + ": " + result.GetError().c_str();
        return nullptr;
    }
    auto asset = std::make_shared<HeightFieldShapeAsset>();
    asset->shape = result.Get();
    return asset;
}

std::shared_ptr<HeightFieldInfoAsset> readInfo(const std::filesystem::path& file, std::string* error) {
    HeightFieldCollision hf;
    if (!readHeightFieldCollision(file, hf, error, true)) return nullptr;
    auto info = std::make_shared<HeightFieldInfoAsset>();
    info->samples = hf.samples;
    info->cellSize = hf.cellSize;
    info->minHeight = hf.minHeight;
    info->maxHeight = hf.maxHeight;
    return info;
}

// Along the ground only: heights do not matter for what is needed soon (things fall).
JPH::AABox column(JPH::AABox box, float margin) {
    box.mMin = JPH::Vec3(box.mMin.GetX() - margin, -FLT_MAX, box.mMin.GetZ() - margin);
    box.mMax = JPH::Vec3(box.mMax.GetX() + margin, FLT_MAX, box.mMax.GetZ() + margin);
    return box;
}

}  // namespace

void registerHeightFieldLoaders(AssetManager& manager, void (*jolt)()) {
    g_jolt = jolt;
    AssetLoaderOptions options;
    options.importedExtension = ".hcol";
    options.optional = true;  // not imported yet: no shape (the body is made when the file appears)
    options.label = "physics";
    manager.registerLoader<HeightFieldShapeAsset>(
        readShape, [](const HeightFieldShapeAsset& a) { return sizeof(a) + (a.shape ? a.shape->GetStats().mSizeBytes : 0); }, options);
    manager.registerLoader<HeightFieldInfoAsset>(readInfo, [](const HeightFieldInfoAsset& a) { return sizeof(a); }, options);
}

void unregisterHeightFieldLoaders(AssetManager& manager) {
    manager.unregisterLoader<HeightFieldShapeAsset>();
    manager.unregisterLoader<HeightFieldInfoAsset>();
}

TerrainBodies::~TerrainBodies() {
    for (const auto& t : tiles_)
        if (!t->body.IsInvalid()) destroy(t->body);
}

void TerrainBodies::destroy(JPH::BodyID id) {
    system_.GetBodyInterface().RemoveBody(id);
    system_.GetBodyInterface().DestroyBody(id);
}

// ================================================================================ the world's terrains

void TerrainBodies::beginSync() {
    for (auto& t : tiles_) t->seen = false;
}

// Returns the body that must go (what it was made from changed).
JPH::BodyID TerrainBodies::update(EntityId e, uint64_t asset, const WorldPosition& position, float friction) {
    AssetManager& manager = AssetManager::instance();
    auto [it, added] = byEntity_.try_emplace(e, static_cast<uint32_t>(tiles_.size()));
    if (added) {
        tiles_.push_back(std::make_unique<Tile>());
        tiles_.back()->entity = e;
        tiles_.back()->used = clock_;
    }
    Tile& t = *tiles_[it->second];
    t.seen = true;
    JPH::BodyID old;
    auto drop = [&] {
        if (t.body.IsInvalid()) return;
        old = t.body;
        t.body = {};
        --loaded_;
        bytes_ -= t.bytes;
    };
    if (t.asset != asset || t.friction != friction) {
        drop();
        if (t.asset != asset) {
            t.ref = {};
            t.version = t.infoVersion = 0;
        }
        t.asset = asset;
        t.friction = friction;
    }
    // a file that appears or changes: seen at once where there is a body (or nothing yet), otherwise when the
    // AssetManager looks at the files it knows
    const AssetRef<HeightFieldInfoAsset> info =
        t.body.IsInvalid() && t.size > 0.0f ? manager.loadNow<HeightFieldInfoAsset>(asset) : manager.loadFresh<HeightFieldInfoAsset>(asset);
    if (info.version() != t.infoVersion || (t.size == 0.0f && info.ready())) {
        t.infoVersion = info.version();
        const std::shared_ptr<const HeightFieldInfoAsset> i = info.get();
        t.samples = i ? i->samples : 0;
        t.size = i ? static_cast<float>(i->samples - 1) * i->cellSize : 0.0f;
        t.minHeight = i ? i->minHeight : 0.0f;
        t.maxHeight = i ? i->maxHeight : 0.0f;
        t.estimate = i ? uint64_t{i->samples} * i->samples * 3 / 2 : 0;
        gridDirty_ = true;
    }
    if (!t.body.IsInvalid()) {
        t.ref = manager.loadFresh<HeightFieldShapeAsset>(asset);
        if (t.ref.version() != t.version) drop();
    }
    if (position.x != t.position.x || position.y != t.position.y || position.z != t.position.z) {
        t.position = position;
        gridDirty_ = true;
        if (!t.body.IsInvalid()) system_.GetBodyInterface().SetPosition(t.body, JPH::RVec3(JPH::Real(position.exactX()), JPH::Real(position.exactY()), JPH::Real(position.exactZ())), JPH::EActivation::DontActivate);
    }
    return old;
}

void TerrainBodies::updateLive(EntityId e, uint64_t live, const LiveHeightField& field) {
    const auto it = byEntity_.find(e);
    if (it == byEntity_.end()) return;
    Tile& t = *tiles_[it->second];
    if (t.live != live) {  // changed for the first time, or changed in another copy: from the file again
        const bool had = t.liveVersion != 0;
        t.live = live;
        t.liveVersion = 0;
        if (had && !t.body.IsInvalid())
            if (const std::shared_ptr<const HeightFieldShapeAsset> asset = t.ref.get(); asset && asset->shape)
                system_.GetBodyInterface().SetShape(t.body, asset->shape, false, JPH::EActivation::DontActivate);
        if (!live) {
            t.infoVersion = 0;  // the heights of the file count again
            return;
        }
    }
    if (!live) return;
    t.minHeight = std::min(t.minHeight, field.minHeight);
    t.maxHeight = std::max(t.maxHeight, field.maxHeight);
    if (t.body.IsInvalid() || t.liveVersion == field.version) return;  // (without a body: makeBody() takes all of it)
    ME_PROFILE_SCOPE("Physics: changed ground");
    JPH::BodyInterface& bodies = system_.GetBodyInterface();
    JPH::AABox changed;
    const JPH::RefConst<JPH::Shape> old = bodies.GetShape(t.body), shape = changedShape(t, old, t.liveVersion, &changed);
    t.liveVersion = field.version;
    if (shape == old) return;
    bodies.SetShape(t.body, shape, false, JPH::EActivation::DontActivate);
    changed.ExpandBy(JPH::Vec3::sReplicate(0.5f));
    changed.Translate(JPH::Vec3(t.position.x, t.position.y, t.position.z));
    bodies.ActivateBodiesInAABox(changed, {}, {});  // what lies there falls, or is lifted
}

JPH::RefConst<JPH::Shape> TerrainBodies::changedShape(const Tile& t, const JPH::RefConst<JPH::Shape>& shape, uint64_t since, JPH::AABox* changed) {
    const LiveHeightFields* fields = liveHeightFields();
    if (!t.live || !fields || !shape || shape->GetSubType() != JPH::EShapeSubType::HeightField) return shape;
    HeightFieldPatch patch;
    fields->changes(t.live, since, kBlockSize, patch);
    if (patch.width == 0 || patch.height == 0) return shape;
    const auto* field = static_cast<const JPH::HeightFieldShape*>(shape.GetPtr());
    const uint32_t samples = field->GetSampleCount();
    if (patch.x + patch.width > samples || patch.z + patch.height > samples) return shape;
    float low = FLT_MAX, high = -FLT_MAX;
    for (const float h : patch.heights)
        if (h != kHeightFieldHole) low = std::min(low, h), high = std::max(high, h);
    if (changed) {
        const float cell = t.size > 0.0f ? t.size / static_cast<float>(t.samples - 1) : 1.0f;
        const float x0 = static_cast<float>(patch.x) * cell, z0 = static_cast<float>(patch.z) * cell;
        *changed = JPH::AABox(JPH::Vec3(x0, t.minHeight, z0),
                              JPH::Vec3(x0 + static_cast<float>(patch.width) * cell, t.maxHeight + 1.0f, z0 + static_cast<float>(patch.height) * cell));
    }
    JPH::TempAllocatorMalloc allocator;
    if (low < field->GetMinHeightValue() || high > field->GetMaxHeightValue()) {  // dug deeper than there is room
        std::vector<float> all(size_t{samples} * samples);
        field->GetHeights(0, 0, samples, samples, all.data(), static_cast<intptr_t>(samples));
        for (uint32_t z = 0; z < patch.height; ++z)
            std::copy_n(patch.heights.begin() + static_cast<std::ptrdiff_t>(size_t{z} * patch.width), patch.width,
                        all.begin() + static_cast<std::ptrdiff_t>(size_t{patch.z + z} * samples + patch.x));
        const JPH::ShapeSettings::ShapeResult result = makeShape(all, samples, t.size / static_cast<float>(t.samples - 1));
        if (result.HasError()) {
            logError("physics: the collision of a changed terrain cannot be made: {}", result.GetError().c_str());
            return shape;
        }
        return result.Get();
    }
    JPH::Ref<JPH::HeightFieldShape> copy = field->Clone();  // (queries on other threads may be looking at the old one)
    copy->SetHeights(patch.x, patch.z, patch.width, patch.height, patch.heights.data(), static_cast<intptr_t>(patch.width), allocator);
    return JPH::RefConst<JPH::Shape>(copy.GetPtr());
}

std::vector<JPH::BodyID> TerrainBodies::takeUnseen() {
    std::vector<JPH::BodyID> gone;
    for (size_t i = 0; i < tiles_.size();) {
        Tile& t = *tiles_[i];
        if (t.seen) {
            ++i;
            continue;
        }
        if (!t.body.IsInvalid()) {
            gone.push_back(t.body);
            --loaded_;
            bytes_ -= t.bytes;
        }
        byEntity_.erase(t.entity);
        if (i + 1 != tiles_.size()) {
            tiles_[i] = std::move(tiles_.back());
            byEntity_[tiles_[i]->entity] = static_cast<uint32_t>(i);
        }
        tiles_.pop_back();
        gridDirty_ = true;
    }
    return gone;
}

void TerrainBodies::finishSync() {
    uint64_t all = 0;
    for (const auto& t : tiles_) all += t->estimate;
    const bool streaming = limit_ > 0 && all > limit_;
    if (streaming != streaming_) {
        streaming_ = streaming;
        gridDirty_ = true;
        // shapes nobody holds are dropped by the AssetManager
        if (streaming) AssetManager::instance().setBudget<HeightFieldShapeAsset>(limit_);
    }
    if (!streaming_) {
        for (uint32_t i = 0; i < tiles_.size(); ++i)
            if (tiles_[i]->body.IsInvalid() && tiles_[i]->size > 0.0f) load(i);
        return;
    }
    if (gridDirty_) rebuildGrid();
    // a body whose shape changed is made again right away, like without a limit
    for (uint32_t i = 0; i < tiles_.size(); ++i) {
        Tile& t = *tiles_[i];
        if (!t.body.IsInvalid() || !t.ref) continue;
        if (t.version != 0) {
            load(i);
        } else if (t.ref.ready()) {  // asked for, and there now
            std::unique_lock lock(mutex_);
            makeBody(t);
        }
    }
}

void TerrainBodies::rebuildGrid() {
    gridDirty_ = false;
    grid_.clear();
    gridCell_ = 1.0f;
    for (const auto& t : tiles_) gridCell_ = std::max(gridCell_, t->size);
    for (uint32_t i = 0; i < tiles_.size(); ++i) {
        const Tile& t = *tiles_[i];
        if (!(t.size > 0.0f)) continue;
        const int x0 = static_cast<int>(std::floor(t.position.x / gridCell_)), x1 = static_cast<int>(std::floor((t.position.x + t.size) / gridCell_));
        const int z0 = static_cast<int>(std::floor(t.position.z / gridCell_)), z1 = static_cast<int>(std::floor((t.position.z + t.size) / gridCell_));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) grid_[cellKey(x, z)].push_back(i);
    }
}

// ================================================================================ loading

bool TerrainBodies::makeBody(Tile& t) {
    if (!t.body.IsInvalid()) return true;
    const std::shared_ptr<const HeightFieldShapeAsset> asset = t.ref.get();
    t.version = 0;
    if (!asset || !asset->shape) return false;
    LiveHeightField live;
    const LiveHeightFields* changed = t.live ? liveHeightFields() : nullptr;
    const bool isLive = changed && changed->find(t.live, live);
    const JPH::RefConst<JPH::Shape> shape = isLive ? changedShape(t, asset->shape, 0, nullptr) : asset->shape;
    t.liveVersion = isLive ? live.version : 0;
    JPH::BodyCreationSettings s(shape, JPH::RVec3(JPH::Real(t.position.exactX()), JPH::Real(t.position.exactY()), JPH::Real(t.position.exactZ())), JPH::Quat::sIdentity(), JPH::EMotionType::Static, layer_);
    s.mUserData = t.entity;
    s.mFriction = t.friction;
    JPH::BodyInterface& bodies = system_.GetBodyInterface();
    const JPH::Body* body = bodies.CreateBody(s);
    if (!body) {
        logError("physics: body limit reached, terrain {} has no collision", t.entity);
        return false;
    }
    bodies.AddBody(body->GetID(), JPH::EActivation::DontActivate);
    t.version = t.ref.version();
    t.body = body->GetID();
    t.bytes = shape->GetStats().mSizeBytes;
    ++loaded_;
    bytes_ += t.bytes;
    return true;
}

void TerrainBodies::load(uint32_t index) {
    Tile& t = *tiles_[index];
    t.used.store(clock_, std::memory_order_relaxed);
    {
        std::shared_lock lock(mutex_);
        if (!t.body.IsInvalid()) return;
    }
    ME_PROFILE_SCOPE("Physics: load terrain");
    AssetRef<HeightFieldShapeAsset> shape = AssetManager::instance().loadFresh<HeightFieldShapeAsset>(t.asset);  // (other queries go on meanwhile)
    std::unique_lock lock(mutex_);
    if (!t.body.IsInvalid()) return;
    t.ref = std::move(shape);
    makeBody(t);
}

void TerrainBodies::ask(uint32_t index) {
    Tile& t = *tiles_[index];
    t.used.store(clock_, std::memory_order_relaxed);
    {
        std::shared_lock lock(mutex_);
        if (!t.body.IsInvalid() || (t.ref && !t.ref.ready())) return;
    }
    std::unique_lock lock(mutex_);
    if (!t.ref) t.ref = AssetManager::instance().load<HeightFieldShapeAsset>(t.asset);
    if (t.ref.ready()) makeBody(t);
}

bool TerrainBodies::overlaps(const Tile& t, const JPH::AABox& box) {
    const float kSlack = 0.05f + 2.4e-7f * std::max(std::abs(t.position.x), std::abs(t.position.z));  // (boxes are floats: 6 cm steps at 1000 km)
    return box.mMax.GetX() >= t.position.x - kSlack && box.mMin.GetX() <= t.position.x + t.size + kSlack && box.mMax.GetZ() >= t.position.z - kSlack &&
           box.mMin.GetZ() <= t.position.z + t.size + kSlack && box.mMax.GetY() >= t.position.y + t.minHeight - kSlack &&
           box.mMin.GetY() <= t.position.y + t.maxHeight + kSlack;
}

// Every terrain that touches the box, once.
template <class Visit>
void TerrainBodies::visit(const JPH::AABox& box, Visit&& each) const {
    const double cells = ((static_cast<double>(box.mMax.GetX()) - box.mMin.GetX()) / gridCell_ + 1.0) *
                         ((static_cast<double>(box.mMax.GetZ()) - box.mMin.GetZ()) / gridCell_ + 1.0);
    const float farthest = std::max({std::abs(box.mMin.GetX()), std::abs(box.mMax.GetX()), std::abs(box.mMin.GetZ()), std::abs(box.mMax.GetZ())});
    if (!(cells < static_cast<double>(tiles_.size()) + 16.0) || !(farthest < 1e9f)) {  // (also what is not finite)
        for (uint32_t i = 0; i < tiles_.size(); ++i)
            if (tiles_[i]->size > 0.0f && overlaps(*tiles_[i], box)) each(i);
        return;
    }
    const int x0 = static_cast<int>(std::floor((box.mMin.GetX() - 0.05f) / gridCell_)), x1 = static_cast<int>(std::floor((box.mMax.GetX() + 0.05f) / gridCell_));
    const int z0 = static_cast<int>(std::floor((box.mMin.GetZ() - 0.05f) / gridCell_)), z1 = static_cast<int>(std::floor((box.mMax.GetZ() + 0.05f) / gridCell_));
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            const auto it = grid_.find(cellKey(x, z));
            if (it == grid_.end()) continue;
            for (const uint32_t i : it->second) {
                const Tile& t = *tiles_[i];
                if (!overlaps(t, box)) continue;
                // in several squares: only in the first of them that the box touches
                const int tx = static_cast<int>(std::floor(t.position.x / gridCell_)), tz = static_cast<int>(std::floor(t.position.z / gridCell_));
                if (x == std::max(tx, x0) && z == std::max(tz, z0)) each(i);
            }
        }
}

// ================================================================================ who needs what

void TerrainBodies::need(const JPH::AABox& box, JPH::Vec3 velocity, float dt) {
    if (!streaming_ || !std::isfinite(velocity.LengthSq())) return;
    JPH::AABox now = box, soon = box;
    now.Encapsulate(JPH::AABox(box.mMin + velocity * dt, box.mMax + velocity * dt));
    soon.Encapsulate(JPH::AABox(box.mMin + velocity * kLeadSeconds, box.mMax + velocity * kLeadSeconds));
    needBox(column(now, 1.0f));
    visit(column(soon, kLeadMeters), [&](uint32_t i) { ask(i); });
}

void TerrainBodies::needForBodies(float dt) {
    if (!streaming_) return;
    ME_PROFILE_SCOPE("Physics: terrain for bodies");
    // bodies near each other need the same: together
    struct Group {
        JPH::AABox now, soon;
    };
    std::unordered_map<uint64_t, Group> groups;
    for (const JPH::EBodyType type : {JPH::EBodyType::RigidBody, JPH::EBodyType::SoftBody}) {
        JPH::BodyIDVector ids;
        system_.GetActiveBodies(type, ids);
        for (const JPH::BodyID id : ids) {
            JPH::BodyLockRead lock(system_.GetBodyLockInterface(), id);
            if (!lock.Succeeded() || lock.GetBody().IsKinematic()) continue;  // (kinematic: nothing stops it)
            const JPH::AABox box = lock.GetBody().GetWorldSpaceBounds();
            const JPH::Vec3 v = lock.GetBody().GetLinearVelocity(), at = box.GetCenter();
            if (!(std::abs(at.GetX()) < 1e9f && std::abs(at.GetZ()) < 1e9f) || !std::isfinite(v.LengthSq())) continue;
            constexpr float kGroup = 32.0f;
            Group& g = groups[cellKey(static_cast<int>(std::floor(at.GetX() / kGroup)), static_cast<int>(std::floor(at.GetZ() / kGroup)))];
            g.now.Encapsulate(box);
            g.now.Encapsulate(JPH::AABox(box.mMin + v * dt, box.mMax + v * dt));
            g.soon.Encapsulate(box);
            g.soon.Encapsulate(JPH::AABox(box.mMin + v * kLeadSeconds, box.mMax + v * kLeadSeconds));
        }
    }
    std::vector<uint32_t> missing;
    for (const auto& [key, g] : groups) collectMissing(column(g.now, 1.0f), missing);
    loadAll(missing);
    for (const auto& [key, g] : groups) visit(column(g.soon, kLeadMeters), [&](uint32_t i) { ask(i); });
}

void TerrainBodies::needBox(const JPH::AABox& box) {
    if (!streaming_) return;
    std::vector<uint32_t> missing;
    collectMissing(box, missing);
    loadAll(missing);
}

void TerrainBodies::collectMissing(const JPH::AABox& box, std::vector<uint32_t>& missing) {
    std::shared_lock lock(mutex_);
    visit(box, [&](uint32_t i) {
        tiles_[i]->used.store(clock_, std::memory_order_relaxed);
        if (tiles_[i]->body.IsInvalid()) missing.push_back(i);
    });
}

// Needed now. Several (objects spawned all over the map in one step): their files are read on all cores.
void TerrainBodies::loadAll(std::vector<uint32_t>& missing) {
    std::sort(missing.begin(), missing.end());
    missing.erase(std::unique(missing.begin(), missing.end()), missing.end());
    std::vector<AssetRef<HeightFieldShapeAsset>> shapes(missing.size());  // (held until the bodies are made)
    if (missing.size() > 1) {
        ME_PROFILE_SCOPE("Physics: load terrains");
        JobSystem::instance().parallelFor(missing.size(), 1, [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) shapes[i] = AssetManager::instance().loadNow<HeightFieldShapeAsset>(tiles_[missing[i]]->asset);
        });
    }
    for (const uint32_t i : missing) load(i);
}

void TerrainBodies::needSweep(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent) {
    if (!streaming_) return;
    for (const auto& [at, i] : missingAlong(from, to, extent)) load(i);
}

// What the sweep passes through and is not loaded, nearest first, with the fraction of the way where it begins.
std::vector<std::pair<float, uint32_t>> TerrainBodies::missingAlong(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent) {
    std::vector<std::pair<float, uint32_t>> missing;
    const JPH::Vec3 way = to - from;
    const JPH::RayInvDirection inverse(way);
    // in pieces no longer than a square, so that a long diagonal does not look at the whole map
    const float length = std::max(std::abs(way.GetX()), std::abs(way.GetZ()));
    const int pieces = length < gridCell_ * 4096.0f ? static_cast<int>(std::max(std::ceil(length / gridCell_), 1.0f)) : 1;
    std::shared_lock lock(mutex_);
    for (int p = 0; p < pieces; ++p) {
        const JPH::Vec3 a = from + way * (static_cast<float>(p) / static_cast<float>(pieces)), b = from + way * (static_cast<float>(p + 1) / static_cast<float>(pieces));
        JPH::AABox box = JPH::AABox::sFromTwoPoints(a, b);
        box.ExpandBy(extent);
        visit(box, [&](uint32_t i) {
            Tile& t = *tiles_[i];
            const JPH::Vec3 lo(t.position.x, t.position.y + t.minHeight, t.position.z), hi(t.position.x + t.size, t.position.y + t.maxHeight, t.position.z + t.size);
            const float at = JPH::RayAABox(from, inverse, lo - extent - JPH::Vec3::sReplicate(0.05f), hi + extent + JPH::Vec3::sReplicate(0.05f));
            if (at > 1.0f) return;
            t.used.store(clock_, std::memory_order_relaxed);
            if (t.body.IsInvalid()) missing.emplace_back(std::max(at, 0.0f), i);
        });
    }
    std::sort(missing.begin(), missing.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second < b.second; });
    missing.erase(std::unique(missing.begin(), missing.end(), [](const auto& a, const auto& b) { return a.second == b.second; }), missing.end());
    return missing;
}

JPH::BodyID TerrainBodies::bodyOf(EntityId e) {
    const auto it = byEntity_.find(e);
    if (it == byEntity_.end()) return {};
    load(it->second);
    return tiles_[it->second]->body;
}

void TerrainBodies::trim(float dt) {
    clock_ += dt;
    AssetManager::instance().pollChanges();  // (the clock by which it drops what nobody holds, terrain data read by scripts too)
    if (!streaming_) return;
    if (bytes_.load(std::memory_order_relaxed) <= limit_) return;
    std::vector<std::pair<double, uint32_t>> old;
    for (uint32_t i = 0; i < tiles_.size(); ++i)
        if (const double used = tiles_[i]->used.load(std::memory_order_relaxed); tiles_[i]->ref && used + kKeepSeconds < clock_) old.emplace_back(used, i);
    std::sort(old.begin(), old.end());
    std::unique_lock lock(mutex_);
    for (const auto& [used, i] : old) {
        if (bytes_.load(std::memory_order_relaxed) <= limit_) break;
        Tile& t = *tiles_[i];
        t.ref = {};
        t.version = 0;
        if (t.body.IsInvalid()) continue;
        destroy(t.body);  // what sleeps on it sleeps on
        t.body = {};
        --loaded_;
        bytes_ -= t.bytes;
    }
}

}  // namespace me::physics
