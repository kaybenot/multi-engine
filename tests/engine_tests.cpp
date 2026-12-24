// Minimal self-contained test runner (no external deps). Run: build/bin/engine_tests
#include <algorithm>
#include <chrono>
#include <atomic>
#include <cmath>
#include <csignal>
#include <future>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "NativeDemo.h"
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/EngineVersion.h"
#include "me/core/Hash.h"
#include "me/core/Input.h"
#include "me/core/InputControls.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/net/BitStream.h"
#ifndef __EMSCRIPTEN__  // the UDP transport (me.net.enet) is not part of the web build
#include "me/net/EnetTransport.h"
#include "me/net/PortMapping.h"
#include "me/net/Rendezvous.h"
#endif
#include "me/net/HttpServer.h"
#include "me/net/SecureChannel.h"
#include "me/net/JoinedTransport.h"
#include "me/runtime/RemoteProfiler.h"
#include "me/maps/CellStreamer.h"
#include "me/maps/MapCells.h"
#include "me/maps/Maps.h"
#include "me/net/LoopbackTransport.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/netcode/NetworkSettings.h"
#include "me/physics/PhysicsSettings.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/profiler/Recorder.h"
#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/rendering/Foliage.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/HostSystem.h"
#include "me/runtime/ProjectSettings.h"
#include "me/replication/AdaptiveBudget.h"
#include "me/replication/CrowdSheets.h"
#include "me/replication/InterestGrid.h"
#include "me/replication/Protocol.h"
#include "me/replication/ServerAdmin.h"
#include "me/replication/SimulationCells.h"
#include "me/runtime/GameSession.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/SaveGames.h"
#include "me/world/Builtins.h"
#include "me/world/EventBus.h"
#include "me/testing/Check.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/replication/WorkerPool.h"
#include "../packages/me.navigation/tests/CrashReport.h"

using namespace me;

// ---------------------------------------------------------------- the world's storage

// Lookups go through sparse pages (both id ranges, pages come and go), handles resolve a component once,
// views join components.
static void testWorldStorage() {
    struct EcsA {
        int value = 7;
    };
    struct EcsB {
        float x = 1.5f;
    };
    struct EcsC {
        uint8_t flag = 1;
    };
    ComponentRegistry reg;
    reg.add<EcsA>("Ecs.A", {});
    reg.add<EcsB>("Ecs.B", {});
    reg.add<EcsC>("Ecs.C", {});
    reg.finalize();
    CHECK(reg.id<EcsA>() == reg.idOf("Ecs.A") && reg.id<EcsA>() != kInvalidComponent);
    CHECK(reg.id<EcsB>() == reg.idOf("Ecs.B") && reg.id<EcsC>() == reg.idOf("Ecs.C"));
    CHECK(reg.id<int>() == kInvalidComponent);  // not a component
    {  // another registry that does not know the type
        ComponentRegistry other;
        other.add<EcsB>("Other.B", {});
        other.finalize();
        CHECK(other.id<EcsA>() == kInvalidComponent);
        CHECK(other.id<EcsB>() == other.idOf("Other.B"));
    }
    const ComponentHandle<EcsA> a(reg);
    const ComponentHandle<EcsB> b(reg, "Ecs.B");
    const ComponentHandle<EcsC> c(reg);
    CHECK(a && b && c && a.id == reg.id<EcsA>() && b.id == reg.id<EcsB>());
    CHECK(!ComponentHandle<EcsA>() && !ComponentHandle<EcsA>(reg, "Ecs.Missing"));

    World w(reg);
    // ids of both ranges, far apart (several pages), with defaults
    std::vector<EntityId> ids;
    for (int i = 0; i < 5000; ++i) ids.push_back(w.create());
    CHECK(w.createWithId(1000000));
    CHECK(!w.createWithId(1000000) && !w.createWithId(kInvalidEntity));
    CHECK(w.createWithId(kFirstLocalEntity + 5));
    CHECK(w.createWithId((kFirstLocalEntity + 3000000u)));
    ids.push_back(1000000);
    ids.push_back(kFirstLocalEntity + 5);
    ids.push_back((kFirstLocalEntity + 3000000u));
    CHECK(w.entityCount() == ids.size());
    CHECK(w.alive(1) && w.alive(5000) && !w.alive(5001) && w.alive(1000000) && !w.alive(999999) && w.alive((kFirstLocalEntity + 3000000u)) && !w.alive(kFirstLocalEntity));
    for (size_t i = 0; i < ids.size(); ++i) {
        EcsA* pa = w.add(a, ids[i]);
        CHECK(pa && pa->value == 7);
        if (pa) pa->value = static_cast<int>(i);
        if (i % 2 == 0) w.add(b, ids[i])->x = static_cast<float>(i);
        if (i % 5 == 0) w.add(c, ids[i]);
    }
    bool same = true;
    for (size_t i = 0; i < ids.size(); ++i) {
        const EcsA* pa = w.get(a, ids[i]);
        same = same && pa && pa->value == static_cast<int>(i) && pa == w.get<EcsA>(ids[i]) && pa == w.get(a.id, ids[i]);
        same = same && w.has(b, ids[i]) == (i % 2 == 0) && w.has(c, ids[i]) == (i % 5 == 0);
        same = same && w.denseIndex(a.id, ids[i]) == static_cast<int64_t>(i);
    }
    CHECK(same);
    CHECK(!w.get(a, 5001) && !w.get(a, kInvalidEntity) && !w.get(a, 0x90000000u) && !w.add(a, 5001));
    CHECK(w.get(ComponentHandle<EcsA>(), 1) == nullptr);  // an invalid handle finds nothing
    CHECK(w.add(a, 1) == w.get(a, 1));                    // adding again returns the one that is there

    // views: every entity that has all of the components, once
    {
        size_t n = 0;
        bool right = true;
        w.view(a, b).each([&](EntityId e, EcsA& va, EcsB& vb) {
            ++n;
            right = right && &va == w.get(a, e) && &vb == w.get(b, e) && static_cast<float>(va.value) == vb.x;
        });
        CHECK(n == (ids.size() + 1) / 2 && right);
        CHECK(w.view(a, b).sizeHint() == n);
        size_t three = 0;
        w.view(a, b, c).each([&](EntityId, EcsA& va, EcsB&, EcsC& vc) {
            ++three;
            right = right && va.value % 10 == 0 && vc.flag == 1;
        });
        CHECK(three == (ids.size() + 9) / 10 && right);
        size_t one = 0;
        w.view(c).each([&](EntityId, EcsC&) { ++one; });
        CHECK(one == (ids.size() + 4) / 5);
        // a view writes
        w.view(b).each([](EntityId, EcsB& vb) { vb.x += 1.0f; });
        CHECK(w.get(b, ids[0])->x == 1.0f && w.get(b, ids[2])->x == 3.0f);
        // const worlds read
        const World& cw = w;
        size_t constCount = 0;
        cw.view(a, c).each([&](EntityId, const EcsA&, const EcsC&) { ++constCount; });
        CHECK(constCount == one);
        // a component nobody has, an invalid handle: nothing
        size_t none = 0;
        w.view(a, ComponentHandle<EcsB>()).each([&](EntityId, EcsA&, EcsB&) { ++none; });
        CHECK(none == 0);
    }

    // removing keeps the rest reachable (swap-remove moves the last one), pages are freed and made again
    const size_t bytesFull = w.approximateBytes();
    for (size_t i = 0; i < ids.size(); i += 2) w.remove(b, ids[i]);
    CHECK(w.entitiesWith(b.id).empty() && !w.has(b, ids[0]));
    for (size_t i = 1; i < ids.size(); i += 3) w.remove(a, ids[i]);
    same = true;
    for (size_t i = 0; i < ids.size(); ++i) {
        const EcsA* pa = w.get(a, ids[i]);
        same = same && (i % 3 == 1 ? pa == nullptr : (pa && pa->value == static_cast<int>(i)));
    }
    CHECK(same);
    for (size_t i = 0; i < 4096; ++i) w.destroy(ids[i]);  // the first four pages of ids empty out
    CHECK(!w.alive(1) && !w.alive(4096) && w.alive(4097) && w.entityCount() == ids.size() - 4096);
    CHECK(!w.get(a, 1) && w.get(a, ids[4097]) && w.owner(1) == kNoClient && !w.componentsOf(1));
    CHECK(w.approximateBytes() < bytesFull);
    w.destroy(1);  // (again: nothing)
    // ids are not reused, new entities get new pages
    const EntityId next = w.create();
    CHECK(next == 5001 && w.alive(next));
    w.add(a, next)->value = 42;
    CHECK(w.get(a, next)->value == 42);
    CHECK(w.createWithId(3) && w.alive(3) && !w.has(a, 3));  // a client may be told about an old id again
    w.add(b, 3)->x = 9.0f;
    CHECK(w.get(b, 3)->x == 9.0f && w.entitiesWith(b.id).size() == 1);
    // owners and structural changes go through the same lookups
    w.setOwner(next, 4);
    CHECK(w.owner(next) == 4 && w.owner(0x90000000u) == kNoClient);
    w.trackStructuralChanges(true);
    w.add(c, next);
    w.destroy(3);
    const std::vector<EntityId> changed = w.takeStructuralChanges();
    CHECK(changed.size() == 2 && changed[0] == next && changed[1] == 3);
    // local ids (clients)
    World local(reg);
    local.useLocalIdRange();
    const EntityId l1 = local.create(), l2 = local.create();
    CHECK(l1 == kFirstLocalEntity && l2 == kFirstLocalEntity + 1);
    CHECK(local.createWithId(17));
    local.add(a, l2)->value = 5;
    local.add(a, 17)->value = 6;
    int sum = 0;
    local.view(a).each([&](EntityId, EcsA& va) { sum += va.value; });
    CHECK(sum == 11 && local.get(a, l2)->value == 5 && !local.get(a, l1));
}

// ---------------------------------------------------------------- the job system and the asset manager

// Jobs run, wait() helps, parallelFor covers every item once with distinct worker values, Background jobs
// never run on a thread that waits.
static void testJobSystem() {
    JobSystem& jobs = JobSystem::instance();
    jobs.ensureWorkers(3);
    CHECK(jobs.workers() >= 3);
    CHECK(jobs.workerSlots() == jobs.workers() + 1);
    CHECK(jobs.currentWorker() == jobs.workers());  // this thread is not a worker

    {  // run + wait
        std::atomic<int> ran{0};
        std::vector<JobSystem::Handle> handles;
        for (int i = 0; i < 200; ++i) handles.push_back(jobs.run([&] { ran.fetch_add(1); }));
        for (const auto& h : handles) jobs.wait(h);
        CHECK(ran.load() == 200);
        CHECK(handles.front().valid() && handles.front().done());
        CHECK(!JobSystem::Handle().valid() && JobSystem::Handle().done());
    }
    {  // jobs that start jobs (a worker's own queue, others steal from it)
        std::atomic<int> ran{0};
        std::vector<JobSystem::Handle> inner(64);
        std::mutex mutex;
        JobSystem::Handle outer = jobs.run([&] {
            for (int i = 0; i < 64; ++i) {
                JobSystem::Handle h = jobs.run([&] { ran.fetch_add(1); });
                std::lock_guard lock(mutex);
                inner[static_cast<size_t>(i)] = h;
            }
        });
        jobs.wait(outer);
        for (int i = 0; i < 64; ++i) {
            JobSystem::Handle h;
            {
                std::lock_guard lock(mutex);
                h = inner[static_cast<size_t>(i)];
            }
            jobs.wait(h);
        }
        CHECK(ran.load() == 64);
    }
    {  // parallelFor: every item once, chunks are fixed ranges, worker values are in range and not shared
        const size_t count = 10007;
        std::vector<std::atomic<int>> hits(count);
        std::vector<std::atomic<int>> busy(jobs.workerSlots());
        std::atomic<bool> shared{false}, badRange{false}, badWorker{false};
        jobs.parallelFor(count, 64, [&](size_t begin, size_t end, unsigned worker) {
            if (worker >= busy.size()) {
                badWorker = true;
                return;
            }
            if (busy[worker].fetch_add(1) != 0) shared = true;
            if (begin % 64 != 0 || end > count || end - begin > 64) badRange = true;
            for (size_t i = begin; i < end; ++i) hits[i].fetch_add(1);
            busy[worker].fetch_sub(1);
        });
        bool once = true;
        for (auto& h : hits) once = once && h.load() == 1;
        CHECK(once);
        CHECK(!shared.load());
        CHECK(!badRange.load());
        CHECK(!badWorker.load());
    }
    {  // maxThreads 1 and a nested parallelFor run on the calling thread as one range
        int calls = 0;
        jobs.parallelFor(1000, 10, [&](size_t begin, size_t end, unsigned) {
            ++calls;
            CHECK(begin == 0 && end == 1000);
        }, 1);
        CHECK(calls == 1);
        std::atomic<int> nestedRanges{0}, items{0};
        std::atomic<bool> outside{false};
        jobs.parallelFor(8, 1, [&](size_t begin, size_t end, unsigned) {
            if (!JobSystem::insideParallelFor()) outside = true;
            for (size_t i = begin; i < end; ++i)
                jobs.parallelFor(100, 10, [&](size_t b, size_t e, unsigned) {
                    nestedRanges.fetch_add(1);
                    items.fetch_add(static_cast<int>(e - b));
                });
        });
        CHECK(nestedRanges.load() == 8);
        CHECK(!outside.load());
        CHECK(items.load() == 800);
        CHECK(!JobSystem::insideParallelFor());
    }
    {  // a Background job does not run on the thread that waits for something else
        const std::thread::id self = std::this_thread::get_id();
        std::atomic<bool> onWaiter{false};
        std::atomic<int> background{0};
        std::vector<JobSystem::Handle> slow;
        for (int i = 0; i < 16; ++i)
            slow.push_back(jobs.run([&] {
                if (std::this_thread::get_id() == self) onWaiter = true;
                background.fetch_add(1);
            }, JobSystem::Priority::Background));
        std::vector<JobSystem::Handle> quick;
        for (int i = 0; i < 64; ++i) quick.push_back(jobs.run([] {}));
        for (const auto& h : quick) jobs.wait(h);
        CHECK(!onWaiter.load());
        // waiting for a Background job itself does not run it here either: a worker does
        for (const auto& h : slow) jobs.wait(h);
        CHECK(background.load() == 16);
        CHECK(!onWaiter.load());
    }
    {  // the server's worker pool on top of it: jobs of a batch, parallelFor inside them
        WorkerPool pool(2);
        CHECK(pool.workers() == 2);
        std::vector<std::atomic<int>> ran(5);
        std::atomic<int> items{0};
        std::atomic<bool> badWorker{false};
        pool.run(5, [&](size_t job) {
            ran[job].fetch_add(1);
            const unsigned slots = WorkerPool::maxWorkers();  // (of the thread that calls parallelFor)
            if (slots < 2) badWorker = true;
            WorkerPool::parallelFor(300, 16, [&, slots](size_t begin, size_t end, unsigned worker) {
                if (worker >= slots) badWorker = true;
                items.fetch_add(static_cast<int>(end - begin));
            });
        });
        bool once = true;
        for (auto& r : ran) once = once && r.load() == 1;
        CHECK(once);
        CHECK(items.load() == 5 * 300);
        CHECK(!badWorker.load());
        // without a pool: on this thread, as one range
        CHECK(WorkerPool::maxWorkers() == 1);
        int calls = 0;
        WorkerPool::parallelFor(100, 10, [&](size_t begin, size_t end, unsigned worker) {
            ++calls;
            CHECK(begin == 0 && end == 100 && worker == 0);
        });
        CHECK(calls == 1);
        {
            WorkerPool::Scope scope(&pool);
            CHECK(WorkerPool::maxWorkers() >= 3);
            std::atomic<int> scoped{0};
            WorkerPool::parallelFor(1000, 10, [&](size_t begin, size_t end, unsigned) { scoped.fetch_add(static_cast<int>(end - begin)); });
            CHECK(scoped.load() == 1000);
        }
        CHECK(WorkerPool::maxWorkers() == 1);
    }
    const JobSystem::Stats stats = jobs.stats();
    CHECK(stats.jobs >= 200 + 64 + 16 + 64);
    CHECK(stats.parallelFors >= 2);
    std::printf("  %u workers, %llu jobs (%llu stolen), %llu parallelFors\n", jobs.workers(), static_cast<unsigned long long>(stats.jobs),
                static_cast<unsigned long long>(stats.stolen), static_cast<unsigned long long>(stats.parallelFors));
    // shutdown joins the workers; the next use starts them again
    jobs.shutdown();
    CHECK(jobs.workers() == 0);
    std::atomic<int> again{0};
    jobs.wait(jobs.run([&] { again = 1; }));
    CHECK(again.load() == 1 && jobs.workers() >= 1);
}

// The game's own data files (MultiEngine.Assets): the assets of a type in a folder, and a text asset's content.
static void testAssetListing() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_test_asset_listing";
    fs::remove_all(root);
    fs::create_directories(root / "Assets" / "Items" / "Weapons");
    fs::create_directories(root / "Assets" / "ItemsOld");
    std::ofstream(root / "Assets" / "Items" / "b.json", std::ios::binary) << "{\"name\":\"b\"}";
    std::ofstream(root / "Assets" / "Items" / "Weapons" / "a.json", std::ios::binary) << "\xEF\xBB\xBF{\"name\":\"a\"}";
    std::ofstream(root / "Assets" / "Items" / "icon.png", std::ios::binary) << "png";
    std::ofstream(root / "Assets" / "ItemsOld" / "c.json", std::ios::binary) << "{}";
    std::ofstream(root / "Assets" / "notes.txt", std::ios::binary) << "";
    AssetDatabase db;
    CHECK(db.open(root));

    // one type in a folder and the folders in it, sorted by path; another folder starting the same is not it
    auto paths = [](const std::vector<const AssetInfo*>& list) {
        std::string s;
        for (const AssetInfo* i : list) s += i->relative + ";";
        return s;
    };
    CHECK(paths(db.list(AssetType::Text, "Assets/Items")) == "Assets/Items/Weapons/a.json;Assets/Items/b.json;");
    CHECK(paths(db.list(AssetType::Text, "assets\\items\\")) == "Assets/Items/Weapons/a.json;Assets/Items/b.json;");
    CHECK(paths(db.list(AssetType::Text, "Assets/Items/Weapons")) == "Assets/Items/Weapons/a.json;");
    CHECK(db.list(AssetType::Text).size() == 4);
    CHECK(paths(db.list(AssetType::Texture, "Assets/Items")) == "Assets/Items/icon.png;");
    CHECK(db.list(AssetType::Text, "Assets/Missing").empty());
    CHECK(db.list(AssetType::Unknown, "Assets/Items/Weapons").size() == 1);

    // a text asset's content (no byte order mark); other types and unknown ids are refused
    std::string text = "?";
    const AssetInfo* a = db.findByPath(root / "Assets" / "Items" / "Weapons" / "a.json");
    const AssetInfo* icon = db.findByPath(root / "Assets" / "Items" / "icon.png");
    const AssetInfo* empty = db.findByPath(root / "Assets" / "notes.txt");
    CHECK(a && icon && empty);
    if (a && icon && empty) {
        CHECK(db.readText(a->id, text) && text == "{\"name\":\"a\"}");
        CHECK(db.readText(empty->id, text) && text.empty());
        CHECK(!db.readText(icon->id, text));
        CHECK(!db.readText(0x1234, text));
    }
    db.close();
    fs::remove_all(root);
}

// A refresh in two parts (the editor reads the folders on a worker): reading writes nothing, taking it over gives new
// files their .meta and removes orphaned ones, ids stay.
static void testAssetScan() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_test_asset_scan";
    fs::remove_all(root);
    fs::create_directories(root / "Assets" / "Items");
    auto write = [](const fs::path& file) { std::ofstream(file) << "x"; };
    const fs::path kept = root / "Assets" / "Items" / "kept.txt", deleted = root / "Assets" / "deleted.txt";
    const fs::path added = root / "Assets" / "Items" / "added.txt", brief = root / "Assets" / "brief.txt";
    write(kept);
    write(deleted);
    AssetDatabase db;
    CHECK(db.open(root));
    const AssetInfo* before = db.findByPath(kept);
    CHECK(before && db.findByPath(deleted));
    const AssetId id = before ? before->id : 0;

    write(added);
    write(brief);
    fs::remove(deleted);
    const uint64_t revision = db.revision();
    AssetDatabase::Scan scan = AssetDatabase::scan(db.root());
    CHECK(db.revision() == revision && db.findByPath(deleted) && !db.findByPath(added));  // the index is as it was
    CHECK(!fs::exists(added.string() + ".meta") && fs::exists(deleted.string() + ".meta"));
    CHECK(scan.orphans.size() == 1);
    fs::remove(brief);  // gone again before the scan is taken over
    db.apply(std::move(scan));
    CHECK(db.revision() != revision);
    CHECK(db.findByPath(kept) && db.findByPath(kept)->id == id);
    CHECK(db.findByPath(added) && fs::exists(added.string() + ".meta"));
    CHECK(!db.findByPath(deleted) && !fs::exists(deleted.string() + ".meta"));
    CHECK(!db.findByPath(brief) && !fs::exists(brief.string() + ".meta"));

    // a file copied together with its .meta: the copy gets an id of its own
    const fs::path copy = root / "Assets" / "Items" / "zcopy.txt";
    fs::copy_file(kept, copy);
    fs::copy_file(kept.string() + ".meta", copy.string() + ".meta");
    db.apply(AssetDatabase::scan(db.root()));
    CHECK(db.findByPath(kept) && db.findByPath(kept)->id == id);
    CHECK(db.findByPath(copy) && db.findByPath(copy)->id != id);

    // a file the editor registers meanwhile: the revision says that a scan started before is old
    const uint64_t started = db.revision();
    write(root / "Assets" / "registered.txt");
    CHECK(db.ensure(root / "Assets" / "registered.txt") != 0 && db.revision() != started);
    db.close();
    fs::remove_all(root);
}

// Assets are loaded once, shared, loaded in the background, read again when their file changes (hot reload
// on) and never looked at again when it is off (a built game).
static void testAssetManager() {
    namespace fs = std::filesystem;
    struct Note {
        std::string text;
    };
    fs::path root = fs::temp_directory_path() / "me_test_asset_manager";
    fs::remove_all(root);
    fs::create_directories(root / "Assets");
    const fs::path file = root / "Assets" / "a.txt", other = root / "Assets" / "b.txt", broken = root / "Assets" / "broken.txt";
    std::ofstream(file) << "one";
    std::ofstream(other) << "two";
    std::ofstream(broken) << "!";
    AssetDatabase db;
    CHECK(db.open(root));
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&db);
    const AssetId a = db.ensure(file), b = db.ensure(other), bad = db.ensure(broken);
    CHECK(a != 0 && b != 0 && bad != 0);

    AssetManager& manager = AssetManager::instance();
    const bool hotReloadBefore = manager.hotReload();
    manager.setHotReload(true);
    std::atomic<int> reads{0};
    manager.registerLoader<Note>(
        [&reads](const fs::path& path, std::string* error) -> std::shared_ptr<Note> {
            reads.fetch_add(1);
            std::ifstream in(path);
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (text == "!") {
                if (error) *error = "broken note";
                return nullptr;
            }
            auto note = std::make_shared<Note>();
            note->text = text;
            return note;
        },
        [](const Note& n) { return n.text.size(); });

    // in the background: a reference at once, the asset a little later; asked twice, loaded once
    AssetRef<Note> ref = manager.load<Note>(a);
    AssetRef<Note> same = manager.load<Note>(a);
    CHECK(ref && ref.id() == a);
    manager.waitIdle();
    CHECK(ref.ready() && same.ready());
    CHECK(ref.get() && ref.get()->text == "one");
    CHECK(ref.get().get() == same.get().get());
    CHECK(reads.load() == 1);
    const uint64_t firstVersion = ref.version();
    // now: loaded before it returns
    auto two = manager.get<Note>(b);
    CHECK(two && two->text == "two");
    CHECK(reads.load() == 2);
    CHECK(manager.get<Note>(b).get() == two.get());
    CHECK(reads.load() == 2);
    // preload
    std::vector<AssetRef<Note>> refs = manager.preload<Note>({a, b});
    manager.waitIdle();
    CHECK(refs.size() == 2 && refs[0].ready() && refs[1].ready());
    CHECK(reads.load() == 2);
    // what cannot be loaded says why
    AssetRef<Note> failed = manager.load<Note>(bad);
    manager.waitIdle();
    CHECK(failed.state() == AssetState::Failed && !failed.get());
    CHECK(failed.error() == "broken note");
    AssetRef<Note> missing = manager.load<Note>(0x1234567812345678ull);
    CHECK(missing.state() == AssetState::Failed && !missing.error().empty());
    CHECK(!manager.get<int>(a));  // no loader for this type
    {
        const AssetManager::Stats s = manager.stats();
        CHECK(s.assets == 2 && s.bytes == 6 && s.loading == 0 && s.failed >= 2);
    }

    // a file that changed is read again (hot reload on); holders keep what they have until they ask again
    auto rewrite = [&](const fs::path& path, const char* text, int secondsAhead) {
        std::ofstream(path, std::ios::trunc) << text;
        std::error_code ec;
        fs::last_write_time(path, fs::file_time_type::clock::now() + std::chrono::seconds(secondsAhead), ec);
    };
    auto pollUntil = [&](const std::function<bool()>& done) {
        for (int i = 0; i < 300 && !done(); ++i) {
            manager.pollChanges();
            manager.waitIdle();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return done();
    };
    std::shared_ptr<const Note> held = ref.get();
    manager.pollChanges();  // takes the files' times
    rewrite(file, "three", 5);
    CHECK(pollUntil([&] { return ref.version() != firstVersion; }));
    CHECK(ref.get() && ref.get()->text == "three");
    CHECK(held->text == "one");
    CHECK(manager.stats().reloads >= 1);
    // a file that broke keeps its last good version
    const uint64_t goodVersion = ref.version();
    rewrite(file, "!", 10);
    CHECK(pollUntil([&] { return ref.version() != goodVersion; }));
    CHECK(ref.get() && ref.get()->text == "three");
    CHECK(ref.error() == "broken note");

    // fileChanged(): for code that keeps its own data of a file
    FileStamp stamp = 0;
    CHECK(!manager.fileChanged(other, stamp));  // takes the time
    CHECK(stamp != 0);
    rewrite(other, "four", 5);
    bool changed = false;
    for (int i = 0; i < 100 && !changed; ++i) {
        changed = manager.fileChanged(other, stamp);
        if (!changed) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(changed);
    CHECK(!manager.fileChanged(other, stamp));

    // hot reload off (a built game): nothing is looked at again
    manager.setHotReload(false);
    const int readsBefore = reads.load();
    const uint64_t versionBefore = ref.version();
    rewrite(file, "five", 20);
    rewrite(other, "six", 20);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    manager.pollChanges();
    manager.waitIdle();
    CHECK(reads.load() == readsBefore && ref.version() == versionBefore);
    CHECK(!manager.fileChanged(other, stamp));
    // ... until somebody says so
    manager.invalidate(a);
    CHECK(manager.get<Note>(a) && manager.get<Note>(a)->text == "five");
    CHECK(ref.get()->text == "three");  // the old reference keeps the old asset

    // memory: what nobody holds goes away at trim()
    ref = {};
    same = {};
    refs.clear();
    failed = {};
    missing = {};
    held.reset();
    two.reset();
    manager.trim();
    CHECK(manager.stats().assets == 0);
    AssetRef<Note> kept = manager.load<Note>(b);
    manager.waitIdle();
    manager.trim();
    CHECK(manager.stats().assets == 1);  // held
    CHECK(kept.get() && kept.get()->text == "six");
    kept = {};
    manager.trim(2);
    CHECK(manager.stats().assets == 1);  // used a moment ago
    manager.trim(2);
    manager.trim(2);
    CHECK(manager.stats().assets == 0);

    // put(): the asset is what somebody says; without a file it stays until its type is cleared
    {
        const AssetId manual = 0x7777000011112222ull;
        auto made = std::make_shared<Note>();
        made->text = "made";
        const uint64_t generation = manager.generation<Note>();
        manager.put<Note>(manual, made);
        CHECK(manager.isPut<Note>(manual) && manager.get<Note>(manual).get() == made.get());
        CHECK(manager.generation<Note>() != generation);  // what was made from assets of the type is looked up again
        manager.trim();
        manager.invalidateAll();
        CHECK(manager.get<Note>(manual).get() == made.get());
        manager.invalidateAll<Note>(true);
        CHECK(!manager.get<Note>(manual));
        CHECK(!manager.find<Note>(a));  // find() never loads
    }
    // loadFresh() looks at the file first; refresh() does the same for everything loaded, on this thread
    manager.setHotReload(true);
    manager.invalidateAll<Note>(true);
    CHECK(manager.get<Note>(a) && manager.get<Note>(a)->text == "five");
    rewrite(file, "seven", 30);
    CHECK(manager.get<Note>(a)->text == "five");
    {
        const uint64_t generation = manager.generation<Note>();
        AssetRef<Note> fresh = manager.loadFresh<Note>(a);
        CHECK(fresh.get() && fresh.get()->text == "seven");
        CHECK(manager.generation<Note>() != generation);
    }
    CHECK(manager.get<Note>(b) && manager.get<Note>(b)->text == "six");
    rewrite(other, "eight", 30);
    manager.refresh();
    CHECK(manager.get<Note>(b)->text == "eight");
    // a file that is no asset: asked for by its path
    {
        auto byFile = manager.getFile<Note>(other);
        CHECK(byFile && byFile->text == "eight");
        CHECK(manager.getFile<Note>(other).get() == byFile.get());
    }
    // budgets: beyond one, assets nobody holds and nobody used lately go, least recently used first
    {
        manager.invalidateAll<Note>(true);
        manager.setBudget<Note>(8);
        AssetRef<Note> heldRef = manager.loadNow<Note>(a);  // 5 bytes, held
        CHECK(manager.get<Note>(b) != nullptr);          // 5 bytes, nobody holds it
        CHECK(manager.typeStats<Note>().assets == 2);    // used a moment ago: both stay
        for (int i = 0; i < 3; ++i) manager.pollChanges();  // frames pass
        manager.trim(1000);
        const AssetManager::TypeStats s = manager.typeStats<Note>();
        CHECK(s.assets == 1 && s.bytes == 5 && s.budget == 8 && s.evicted == 1);
        CHECK(heldRef.get() && heldRef.get()->text == "seven");
        CHECK(manager.get<Note>(b) && manager.get<Note>(b)->text == "eight");  // read again when asked for
        manager.setBudget<Note>(0);
    }
    // derived data (Library/Imported/<id>.ext) and the assets of a list, whatever their types
    {
        struct Derived {
            std::string text;
        };
        struct Listed {
            std::string text;
        };
        AssetLoaderOptions derived;
        derived.importedExtension = ".note";
        derived.optional = true;
        manager.registerLoader<Derived>(
            [](const fs::path& path, std::string*) -> std::shared_ptr<Derived> {
                std::ifstream in(path);
                auto d = std::make_shared<Derived>();
                d->text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                return d;
            },
            nullptr, derived);
        const AssetId loose = 0x5555000000000001ull;  // derived data needs no asset
        std::ofstream(db.importedPath(loose, ".note")) << "derived";
        CHECK(manager.get<Derived>(loose) && manager.get<Derived>(loose)->text == "derived");
        AssetRef<Derived> later = manager.loadNow<Derived>(a);
        CHECK(later.state() == AssetState::Failed);  // not there yet
        std::ofstream(db.importedPath(a, ".note")) << "now";
        manager.refresh();
        CHECK(later.get() && later.get()->text == "now");

        AssetLoaderOptions listed;
        listed.kind = AssetType::Text;
        manager.registerLoader<Listed>(
            [](const fs::path& path, std::string*) -> std::shared_ptr<Listed> {
                std::ifstream in(path);
                auto l = std::make_shared<Listed>();
                l->text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                return l;
            },
            nullptr, listed);
        AssetSet set = manager.preloadSet({a, b, 0x1234567812345678ull});
        CHECK(set.size() == 2);  // the unknown id is skipped; Note and Derived name no kind
        manager.waitIdle();
        CHECK(set.ready());
        manager.trim();
        CHECK(manager.typeStats<Listed>().assets == 2);  // the set holds them
        set.clear();
        manager.trim();
        CHECK(manager.typeStats<Listed>().assets == 0);
        manager.unregisterLoader<Derived>();
        manager.unregisterLoader<Listed>();
    }

    manager.unregisterLoader<Note>();
    manager.setHotReload(hotReloadBefore);
    setActiveAssets(previous);
    fs::remove_all(root);
}

// ---------------------------------------------------------------- systems of a world host

// Systems run by phase, then in the order they were added, unless one names a system it runs after.
static void testSystemSchedule() {
    static std::string ran;
    struct Named final : HostSystem {
        Named(char id, SystemPhase phase, std::string_view name = {}, std::vector<std::string_view> after = {})
            : id_(id), phase_(phase), name_(name), after_(std::move(after)) {}
        void update(World&, float) override { ran += id_; }
        SystemPhase phase() const override { return phase_; }
        std::string_view name() const override { return name_; }
        std::vector<std::string_view> after() const override { return after_; }
        char id_;
        SystemPhase phase_;
        std::string_view name_;
        std::vector<std::string_view> after_;
    };
    ComponentRegistry registry;
    World world(registry);
    auto order = [&](SystemSchedule& s) {
        ran.clear();
        s.each([&](HostSystem& system) { system.update(world, 0.0f); });
        return ran;
    };
    {
        SystemSchedule s;
        s.add(std::make_unique<Named>('a', SystemPhase::Audio));
        s.add(std::make_unique<Named>('g', SystemPhase::Gameplay));
        s.add(std::make_unique<Named>('p', SystemPhase::PrePhysics));
        s.add(std::make_unique<Named>('h', SystemPhase::Gameplay));
        s.add(std::make_unique<Named>('i', SystemPhase::Input));
        CHECK(order(s) == "ipgha");  // phases in their order; within Gameplay as added
        CHECK(s.size() == 5 && s.find<Named>() != nullptr);
    }
    {
        SystemSchedule s;
        s.add(std::make_unique<Named>('x', SystemPhase::Gameplay, "x", std::vector<std::string_view>{"z"}));  // after one added later
        s.add(std::make_unique<Named>('y', SystemPhase::Gameplay, "y"));
        s.add(std::make_unique<Named>('z', SystemPhase::Gameplay, "z"));
        s.add(std::make_unique<Named>('w', SystemPhase::Gameplay, "w", std::vector<std::string_view>{"missing"}));  // a name nobody has
        CHECK(order(s) == "yzxw");
    }
    {
        SystemSchedule s;  // two that name each other: the order added, no endless loop
        s.add(std::make_unique<Named>('a', SystemPhase::Gameplay, "a", std::vector<std::string_view>{"b"}));
        s.add(std::make_unique<Named>('b', SystemPhase::Gameplay, "b", std::vector<std::string_view>{"a"}));
        const std::string o = order(s);
        CHECK(o.size() == 2 && o.find('a') != std::string::npos && o.find('b') != std::string::npos);
    }
}

// ---------------------------------------------------------------- bitstream

static void testBitStream() {
    BitWriter w;
    w.writeBool(true);
    w.writeBits(5, 3);
    w.writeVarInt(-123456789);
    w.writeVarUInt(0);
    w.writeVarUInt(~uint64_t{0});
    w.writeFloat(3.25f);
    w.writeQuantized(1.234f, -10.0f, 10.0f, 16);
    w.writeString("zażółć gęślą jaźń");
    std::vector<uint8_t> blob{1, 2, 3, 4, 5};
    w.writeBlob(blob);
    BitWriter tail;
    tail.writeBits(0b101, 3);
    tail.writeU32(0xDEADBEEF);
    w.append(tail);

    // A blob written into a separate writer and appended at an odd bit offset must survive.
    {
        BitWriter head, rpc;
        head.writeBits(0b10110, 5);
        rpc.writeU8(24);
        rpc.writeBlob(std::vector<uint8_t>{10, 20, 30, 40});
        rpc.writeBool(true);
        head.append(rpc);
        BitReader hr(head.bytes());
        CHECK(hr.readBits(5) == 0b10110);
        CHECK(hr.readU8() == 24);
        auto rpcBlob = hr.readBlob();
        CHECK(rpcBlob.size() == 4 && rpcBlob[0] == 10 && rpcBlob[3] == 40);
        CHECK(hr.readBool());
        CHECK(hr.ok());
    }

    BitReader r(w.bytes());
    CHECK(r.readBool() == true);
    CHECK(r.readBits(3) == 5);
    CHECK(r.readVarInt() == -123456789);
    CHECK(r.readVarUInt() == 0);
    CHECK(r.readVarUInt() == ~uint64_t{0});
    CHECK(r.readFloat() == 3.25f);
    CHECK(std::abs(r.readQuantized(-10.0f, 10.0f, 16) - 1.234f) < 0.001f);
    CHECK(r.readString() == "zażółć gęślą jaźń");
    auto b = r.readBlob();
    CHECK(b.size() == 5 && b[4] == 5);
    CHECK(r.readBits(3) == 0b101);
    CHECK(r.readU32() == 0xDEADBEEF);
    CHECK(r.ok());
    r.readU32();  // past the end
    CHECK(!r.ok());

    // Garbage must never crash or read out of bounds.
    std::mt19937 rng(1);
    for (int i = 0; i < 2000; ++i) {
        std::vector<uint8_t> junk(rng() % 16);
        for (auto& x : junk) x = static_cast<uint8_t>(rng());
        BitReader jr(junk);
        jr.readVarUInt();
        jr.readString();
        jr.readBlob();
        jr.readU32();
    }
}

// ---------------------------------------------------------------- loopback

static void testLoopbackOrdering() {
    LoopbackNetwork net(42);
    net.setConditions({.latencyMs = 50, .jitterMs = 40, .lossPercent = 20});
    auto client = net.connect();
    double t = 0;
    auto step = [&] {
        t += 0.005;
        net.setTime(t);
    };

    NetEvent ev;
    bool serverConnected = false;
    for (int i = 0; i < 100 && !serverConnected; ++i) {
        step();
        while (net.server().poll(ev))
            if (ev.type == NetEvent::Type::Connected) serverConnected = true;
    }
    CHECK(serverConnected);

    for (uint32_t i = 0; i < 500; ++i) {
        uint8_t data[4];
        std::memcpy(data, &i, 4);
        client->send(1, Channel::Reliable, data);
        client->send(1, Channel::Unreliable, data);
        step();
    }
    std::vector<uint32_t> reliable, unreliable;
    for (int i = 0; i < 2000; ++i) {
        step();
        while (net.server().poll(ev)) {
            if (ev.type != NetEvent::Type::Message) continue;
            uint32_t v;
            std::memcpy(&v, ev.data.data(), 4);
            (ev.channel == Channel::Reliable ? reliable : unreliable).push_back(v);
        }
    }
    CHECK(reliable.size() == 500);
    bool ordered = true;
    for (size_t i = 0; i < reliable.size(); ++i) ordered &= reliable[i] == i;
    CHECK(ordered);
    CHECK(unreliable.size() > 300 && unreliable.size() < 480);  // ~20% lost
}

// ---------------------------------------------------------------- replication

namespace {
struct Score {
    int32_t value = 0;
    float ratio = 0;
};
struct Secret {
    uint32_t code = 0;
};
struct HealthT {
    int32_t hp = 0;
};
struct Mover {
    Vec3 velocity;
};

struct TestState {
    bool moving = true;
    int npcs = 300;
    float area = 800;
    int rpcsReceived = 0;
    std::vector<std::vector<uint8_t>> pongs;  // payloads clients received
    std::unordered_map<ClientId, EntityId> players;
};

class TestServer : public IServerListener {
public:
    TestServer(MapInstance& h, TestState& s) : h_(h), s_(s) {}
    void onStart() override {
        World& w = h_.world();
        std::uniform_real_distribution<float> d(-s_.area / 2, s_.area / 2), v(-5, 5);
        for (int i = 0; i < s_.npcs; ++i) {
            EntityId e = w.create();
            w.add<Transform>(e)->position = {d(rng_), 0, d(rng_)};
            w.add<HealthT>(e)->hp = 100;
            w.add<Score>(e);
            w.add<Mover>(e)->velocity = {v(rng_), 0, v(rng_)};
        }
        // A "global" entity without Transform: every client must see it.
        global_ = w.create();
        w.add<Score>(global_)->value = 777;
    }
    void onClientConnected(ClientId c) override {
        World& w = h_.world();
        EntityId e = w.create();
        w.add<Transform>(e)->position = {-s_.area / 2 + 10.0f * c, 0, 0};
        w.add<HealthT>(e)->hp = 1000;
        w.add<Secret>(e)->code = c * 1000 + 7;
        w.add<Mover>(e)->velocity = {40, 0, 3};  // walks across the map => AOI enter/leave
        w.setOwner(e, c);
        h_.setViewer(c, e);
        s_.players[c] = e;
    }
    void onClientDisconnected(ClientId c) override {
        h_.world().destroy(s_.players[c]);
        s_.players.erase(c);
    }
    void onRpc(ClientId from, RpcId, std::span<const uint8_t> p) override {
        if (p.size() == 1 && p[0] == 42) {
            ++s_.rpcsReceived;
            // Reply (queued now, sent after this tick's replication records => odd bit offset).
            std::vector<uint8_t> pong{7, 0, 255, 1, 2, 3, 99};
            h_.sendRpc(from, fnv1a32("T.Pong"), pong);
            h_.broadcastRpc(fnv1a32("T.Pong"), pong, /*reliable*/ false);
        }
    }
    void onTick(float dt) override {
        if (!s_.moving) return;
        World& w = h_.world();
        std::uniform_int_distribution<int> roll(0, 99);
        for (EntityId e : w.entitiesWith(w.registry().id<Mover>())) {
            auto* t = w.get<Transform>(e);
            auto* m = w.get<Mover>(e);
            t->position = t->position + m->velocity * dt;
            if (std::abs(t->position.x) > s_.area / 2) m->velocity.x = -m->velocity.x;
            if (std::abs(t->position.z) > s_.area / 2) m->velocity.z = -m->velocity.z;
            t->rotation = quatFromYawPitchRoll(std::atan2(-m->velocity.x, -m->velocity.z));
            if (auto* sc = w.get<Score>(e); sc && roll(rng_) < 10) {
                sc->value += 1;
                sc->ratio = sc->value * 0.5f;
            }
            if (auto* hp = w.get<HealthT>(e); hp && roll(rng_) < 5) hp->hp -= 1;
        }
        // Structural changes while replicating: add/remove a component now and then.
        if (roll(rng_) < 20) {
            auto& list = w.entitiesWith(w.registry().id<Mover>());
            EntityId e = list[rng_() % list.size()];
            if (w.get<Secret>(e) == nullptr && w.owner(e) == kNoClient) {
                if (w.get<Score>(e)) w.remove(w.registry().id<Score>(), e);
                else w.add<Score>(e)->value = 5;
            }
        }
    }

private:
    MapInstance& h_;
    TestState& s_;
    std::mt19937 rng_{3};
    EntityId global_ = 0;
};

class TestModule : public IGameModule {
public:
    explicit TestModule(TestState& s, bool alteredSchema = false) : s_(s), altered_(alteredSchema) {}
    const char* name() const override { return "test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry& r) override {
        c.add<Score>("T.Score", {ME_FIELD(Score, value, Int, Unreliable), ME_FIELD(Score, ratio, Float, Unreliable)});
        c.add<Secret>("T.Secret", {ME_FIELD(Secret, code, UInt, OwnerOnly)});
        FieldDesc hp = ME_FIELD(HealthT, hp, Int, Reliable);
        if (altered_) hp.mode = SyncMode::Unreliable;  // "client built from different code"
        c.add<HealthT>("T.Health", {hp});
        c.add<Mover>("T.Mover", {});
        r.add("T.Ping", RpcDirection::ToServer);
        r.add("T.Pong", RpcDirection::ToClient);
        return true;
    }
    std::unique_ptr<IServerListener> createServerListener(MapInstance& h) override {
        return std::make_unique<TestServer>(h, s_);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override {
        struct Listener : IClientListener {
            TestState& s;
            explicit Listener(TestState& st) : s(st) {}
            void onRpc(RpcId id, std::span<const uint8_t> p) override {
                if (id == fnv1a32("T.Pong")) s.pongs.emplace_back(p.begin(), p.end());
            }
        };
        return std::make_unique<Listener>(s_);
    }

private:
    TestState& s_;
    bool altered_;
};
}  // namespace

// The core guarantee: whatever the network does (loss, jitter, reordering), once the server
// state stops changing every client converges to exactly what it is allowed to see.
static void testReplicationConverges() {
    TestState state;
    TestModule module(state);
    PlaySettings ps;
    ps.clientCount = 3;
    ps.network = {.latencyMs = 80, .jitterMs = 40, .lossPercent = 15};
    ps.server.interestRadius = 150;
    ps.server.snapshotBudgetBytes = 300;  // small budget => exercises prioritization/starvation
    PlaySession session(module, ps);
    CHECK(session.start());

    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 60 * 20; ++i) {
        session.update(dt);
        if (i == 60 * 10) session.client(1).sendRpc(fnv1a32("T.Ping"), std::vector<uint8_t>{42});
        if (i == 60 * 12) session.addClient();  // late join
    }
    state.moving = false;
    for (int i = 0; i < 60 * 4; ++i) session.update(dt);

    MapInstance& server = *session.server().defaultInstance();
    World& sw = server.world();
    CHECK(server.clients().size() == 4);
    CHECK(state.rpcsReceived == 1);
    // 1 reliable reply to the sender + up to 3 unreliable broadcasts (some may be lost).
    CHECK(state.pongs.size() >= 2);
    bool pongsIntact = true;
    for (auto& p : state.pongs) pongsIntact &= p == std::vector<uint8_t>{7, 0, 255, 1, 2, 3, 99};
    CHECK(pongsIntact);
    CHECK(server.stats().snapshotsTruncated > 0);

    for (int ci = 0; ci < session.clientCount(); ++ci) {
        ClientHost& client = session.client(ci);
        World& cw = client.world();
        CHECK(client.connected());
        size_t knownOnServer = 0, mismatches = 0;
        sw.forEachEntity([&](EntityId e) {
            bool known = server.knows(client.id(), e);
            if (!known) {
                if (cw.alive(e)) ++mismatches;  // client must not keep stale entities
                return;
            }
            ++knownOnServer;
            if (!cw.alive(e)) {
                ++mismatches;
                return;
            }
            if (auto* st = sw.get<Transform>(e)) {
                auto* ct = cw.get<Transform>(e);
                if (!ct || std::sqrt(distanceSq(st->position, ct->position)) > 0.01f || angleBetween(st->rotation, ct->rotation) > 0.01f)
                    ++mismatches;
            }
            if (auto* s = sw.get<Score>(e)) {
                auto* c = cw.get<Score>(e);
                if (!c || c->value != s->value || c->ratio != s->ratio) ++mismatches;
            } else if (cw.get<Score>(e)) {
                ++mismatches;  // removed on server => removed on client
            }
            if (auto* s = sw.get<HealthT>(e)) {
                auto* c = cw.get<HealthT>(e);
                if (!c || c->hp != s->hp) ++mismatches;
            }
            if (auto* s = sw.get<Secret>(e)) {
                auto* c = cw.get<Secret>(e);
                bool owner = sw.owner(e) == client.id();
                if (!c || (owner ? c->code != s->code : c->code != 0)) ++mismatches;  // never leaked
            }
        });
        std::printf("  client %d: sees %zu entities, %zu mismatches, %llu snapshots applied, %llu discarded\n", ci,
                    knownOnServer, mismatches, (unsigned long long)client.stats().snapshotsApplied,
                    (unsigned long long)client.stats().snapshotsDiscarded);
        CHECK(knownOnServer > 5);
        CHECK(knownOnServer < sw.entityCount());  // interest management actually filters
        CHECK(mismatches == 0);
        CHECK(cw.entityCount() == knownOnServer);
    }
    session.removeClient(0);
    for (int i = 0; i < 60; ++i) session.update(dt);
    CHECK(server.clients().size() == 3);
}

// An angle the server keeps adding to (angle += x, never wrapped by game code) must reach clients as
// the same angle modulo a full turn, not get stuck at the end of the quantization range. And the
// rotation a client renders (slerp between snapshots) must belong to the same moment as the position.
static constexpr float kPi = 3.14159265358979f;
namespace {
struct Spin {
    float angle = 0.0f;
};
class SpinModule final : public IGameModule {
public:
    const char* name() const override { return "spin-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        c.add<Spin>("T.Spin", {ME_FIELD_ANGLE(Spin, angle, Float, Unreliable, 12)});
        return true;
    }
    class Server final : public IServerListener {
    public:
        explicit Server(MapInstance& s, SpinModule& m) : s_(s), m_(m) {}
        void onStart() override {
            m_.entity = s_.world().create();
            s_.world().add<Transform>(m_.entity);
            s_.world().add<Spin>(m_.entity);
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.entity); }
        void onTick(float dt) override {
            if (!m_.spinning) return;
            m_.time += dt;
            s_.world().get<Spin>(m_.entity)->angle += 7.0f * dt;
            // turns 4 rad/s while it moves 1 m/s: the rendered yaw must stay 4 x the rendered x
            auto* t = s_.world().get<Transform>(m_.entity);
            t->position.x = m_.time;
            t->rotation = quatFromYawPitchRoll(4.0f * m_.time);
        }

    private:
        MapInstance& s_;
        SpinModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    bool spinning = true;
    float time = 0.0f;
    EntityId entity = kInvalidEntity;
};
}  // namespace

static void testAnglesWrap() {
    CHECK(std::abs(BitWriter::wrapToRange(7.0f, -kPi, kPi) - (7.0f - 2 * kPi)) < 1e-5f);
    CHECK(std::abs(BitWriter::wrapToRange(-7.0f, -kPi, kPi) - (-7.0f + 2 * kPi)) < 1e-5f);
    CHECK(BitWriter::wrapToRange(NAN, -kPi, kPi) == -kPi);

    SpinModule module;
    PlaySettings ps;
    ps.clientCount = 1;
    ps.network = {.latencyMs = 40, .jitterMs = 10, .lossPercent = 5};
    PlaySession session(module, ps);
    CHECK(session.start());
    const float dt = 1.0f / 60.0f;
    auto angleDiff = [](float a, float b) {
        float d = std::fmod(std::abs(a - b), 2 * kPi);
        return std::min(d, 2 * kPi - d);
    };
    float worstSkew = 0, lastAngle = 0;
    int angleChanges = 0, samples = 0;
    for (int i = 0; i < 60 * 6; ++i) {
        session.update(dt);
        ClientHost& client = session.client(0);
        const auto* spin = client.world().get<Spin>(module.entity);
        Transform seen;
        if (!spin || !client.sampleTransform(module.entity, seen)) continue;
        if (i > 60 * 3 && angleDiff(spin->angle, lastAngle) > 0.02f) ++angleChanges;
        lastAngle = spin->angle;
        if (i > 60 && seen.position.x > 0.1f) {
            worstSkew = std::max(worstSkew, angleDiff(yawOf(seen.rotation), 4.0f * seen.position.x));
            ++samples;
        }
    }
    std::printf("  rendered rotation vs position: at most %.4f rad apart (%d frames)\n", worstSkew, samples);
    CHECK(angleChanges > 30);  // 3 s after the angle passed pi it still turns on the client (changes once per server tick)
    CHECK(samples > 200);
    CHECK(worstSkew < 0.02f);  // the rotation is not ahead of (or behind) the position
    // after it stops: the same angle and rotation on both sides
    module.spinning = false;
    for (int i = 0; i < 60; ++i) session.update(dt);
    World& sw = session.server().defaultInstance()->world();
    World& cw = session.client(0).world();
    const Spin* ss = sw.get<Spin>(module.entity);
    const Spin* cs = cw.get<Spin>(module.entity);
    CHECK(ss && cs);
    if (!ss || !cs) return;
    CHECK(std::abs(ss->angle) > 20.0f);  // really far outside [-pi, pi]
    CHECK(angleDiff(ss->angle, cs->angle) < 0.01f);
    CHECK(cs->angle >= -kPi && cs->angle <= kPi);
    CHECK(angleBetween(sw.get<Transform>(module.entity)->rotation, cw.get<Transform>(module.entity)->rotation) < 0.005f);
}

// Rotations: Euler conversions, the wire format (smallest three, 32 bits) and old scene files.
// A rotation a game keeps for itself ([Transient] in C#: left out of saved games) registers like any field.
static void testTransientQuat() {
    struct Pose {
        Quat start;
        Vec3 where;
    };
    ComponentRegistry reg;
    FieldDesc start = ME_FIELD(Pose, start, Quat, None);
    start.flags = kFieldTransient;
    CHECK(reg.add<Pose>("T.Pose", {start, ME_FIELD(Pose, where, Vec3, None)}));
    FieldDesc angle = ME_FIELD(Pose, start, Quat, None);
    angle.flags = kFieldAngle;  // an angle is a quantized float, not a rotation
    CHECK(!reg.add<Pose>("T.PoseAngle", {angle}));
}

static void testRotations() {
    // yaw / pitch / roll round trip and the engine's axes (forward -Z, yaw turns it towards -X)
    const Quat q = quatFromYawPitchRoll(0.7f, -0.4f, 0.25f);
    float yaw, pitch, roll;
    toYawPitchRoll(q, yaw, pitch, roll);
    CHECK(std::abs(yaw - 0.7f) < 1e-4f && std::abs(pitch + 0.4f) < 1e-4f && std::abs(roll - 0.25f) < 1e-4f);
    float r1[3][3], r2[3][3];
    rotationMatrix(q, r1);
    rotationMatrix(0.7f, -0.4f, 0.25f, r2);
    float worst = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) worst = std::max(worst, std::abs(r1[i][j] - r2[i][j]));
    CHECK(worst < 1e-5f);
    CHECK(angleBetween(quatFromMatrix(r2), q) < 1e-3f);
    const Vec3 f = forwardOf(quatFromYawPitchRoll(kPi / 2));
    CHECK(f.x < -0.999f && std::abs(f.z) < 1e-4f);
    CHECK(std::abs(yawOf(quatFromYawPitchRoll(2.5f, 0.3f)) - 2.5f) < 1e-4f);

    // 32 bits on the wire, within a small fraction of a degree, for any rotation
    ComponentRegistry reg;
    registerBuiltins(reg);
    reg.finalize();
    const ComponentDesc& desc = reg.get(reg.idOf(kTransformName));
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> angle(-kPi, kPi);
    float worstAngle = 0;
    for (int i = 0; i < 2000; ++i) {
        Transform t;
        t.rotation = quatFromYawPitchRoll(angle(rng), angle(rng) * 0.5f, angle(rng));
        if (i % 2) t.rotation = {-t.rotation.x, -t.rotation.y, -t.rotation.z, -t.rotation.w};  // the same rotation
        BitWriter w;
        const uint64_t rotationOnly = uint64_t{1} << 1;
        proto::writeFields(w, desc, reinterpret_cast<const uint8_t*>(&t), rotationOnly);
        if (i == 0) CHECK(w.bitCount() == 32);
        Transform back;
        BitReader r(w.bytes());
        CHECK(proto::readFields(r, desc, reinterpret_cast<uint8_t*>(&back), rotationOnly));
        worstAngle = std::max(worstAngle, angleBetween(t.rotation, back.rotation));
    }
    std::printf("  rotation on the wire: 32 bits, worst error %.4f degrees\n", worstAngle * 180.0f / kPi);
    CHECK(worstAngle < 0.005f);  // ~0.2 degrees at worst with 10 bits per component

    // a version 2 file (yaw / pitch / roll) is converted when it is read
    nlohmann::json old = {{"version", 2},
                          {"entities", nlohmann::json::array({{{"components", {{kTransformName, {{"position", {1, 2, 3}}, {"yaw", 0.7}, {"pitch", -0.4}, {"roll", 0.25}}}}}}})}};
    scene::upgradeScene(old);
    CHECK(old["version"] == scene::kVersion);
    const nlohmann::json& tj = old["entities"][0]["components"][kTransformName];
    CHECK(!tj.contains("yaw") && tj.contains("rotation"));
    World world(reg);
    std::vector<EntityId> created;
    CHECK(scene::loadWorld(world, old, &created));
    const Transform* lt = created.empty() ? nullptr : world.get<Transform>(created[0]);
    CHECK(lt && lt->position.z == 3.0f && angleBetween(lt->rotation, q) < 1e-4f);
}

// Model / Foliage: a new one is the built-in cube with Default Lit; 0 means "none". Files from before version 4 had 0
// for the cube and for the model's own materials (written, or missing): they load as Cube and Default Lit, so old
// scenes look the same. A cleared field in a new file stays 0.
static void testModelDefaults() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerRenderComponents(reg);
    reg.finalize();
    const uint64_t cube = static_cast<uint64_t>(BuiltinMesh::Cube), lit = static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
    CHECK(Model{}.mesh == cube && Model{}.material == lit);
    const ComponentDesc& desc = reg.get(reg.idOf(kModelName));
    Model fromRegistry;
    std::memcpy(&fromRegistry, desc.defaults.data(), sizeof(Model));
    CHECK(fromRegistry.mesh == cube && fromRegistry.material == lit);  // Add Component, MCP, C# without values
    CHECK(isBuiltinAsset(cube) && isBuiltinAsset(lit) && !isBuiltinAsset(0x1234'5678'9ABC'DEF0ull));
    MeshData data;
    CHECK(builtinMesh(cube, data) && !data.indices.empty() && std::string(builtinMeshName(cube)) == "Cube");
    CHECK(std::string(builtinMaterialName(lit)) == "Default Lit");

    const std::string imported = "1122334455667788";
    nlohmann::json old = {{"version", 3},
                          {"entities",
                           nlohmann::json::array({
                               {{"components", {{kModelName, {{"mesh", "0000000000000000"}, {"material", "0000000000000000"}, {"tint", 4294967295u}}}}}},
                               {{"components", {{kModelName, {{"mesh", imported}}}}}},  // material missing: the importer's materials
                               {{"components", {{kFoliageName, {{"mesh", "0000000000000000"}, {"material", "0000000000000000"}}}}}},
                           })}};
    scene::upgradeScene(old);
    CHECK(old["version"] == scene::kVersion);
    World world(reg);
    std::vector<EntityId> created;
    CHECK(scene::loadWorld(world, old, &created) && created.size() == 3);
    if (created.size() == 3) {
        const Model* a = world.get<Model>(created[0]);
        const Model* b = world.get<Model>(created[1]);
        const Foliage* f = world.get<Foliage>(created[2]);
        CHECK(a && a->mesh == cube && a->material == lit);
        CHECK(b && b->mesh == AssetDatabase::idFromString(imported) && b->material == lit);
        CHECK(f && f->mesh == cube && f->material == lit);
    }
    // a current file: a cleared mesh / material stays cleared (none: nothing drawn / the error material)
    Model cleared;
    cleared.mesh = 0;
    cleared.material = 0;
    World w2(reg);
    const EntityId e = w2.create();
    *w2.add<Model>(e) = cleared;
    nlohmann::json saved = {{"version", scene::kVersion}, {"entities", nlohmann::json::array({scene::saveEntity(w2, e)})}};
    scene::upgradeScene(saved);
    World w3(reg);
    created.clear();
    CHECK(scene::loadWorld(w3, saved, &created) && created.size() == 1);
    if (!created.empty()) {
        const Model* m = w3.get<Model>(created[0]);
        CHECK(m && m->mesh == 0 && m->material == 0);
    }
}

// Attachments: a child follows its parent on the server (after the tick) and on clients (from the
// parent's interpolated transform: never behind it); a prefab with parts creates them all.
namespace {
class AttachModule final : public IGameModule {
public:
    const char* name() const override { return "attach-test"; }
    bool registerTypes(ComponentRegistry&, RpcRegistry&) override { return true; }
    class Server final : public IServerListener {
    public:
        explicit Server(MapInstance& s, AttachModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            m_.parent = w.create();
            w.add<Transform>(m_.parent);
            m_.child = w.create();
            w.add<Transform>(m_.child);
            Attachment* a = w.add<Attachment>(m_.child);
            a->parent = m_.parent;
            a->localPosition = {0, 1, -2};
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.parent); }
        void onTick(float dt) override {
            m_.time += dt;
            auto* t = s_.world().get<Transform>(m_.parent);
            t->position = {std::sin(m_.time) * 5.0f, 0, m_.time * 3.0f};
            t->rotation = quatFromYawPitchRoll(m_.time * 2.0f);
        }

    private:
        MapInstance& s_;
        AttachModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    EntityId parent = kInvalidEntity, child = kInvalidEntity;
    float time = 0.0f;
};
}  // namespace

static void testAttachments() {
    // core: chains are placed parents first, loops are cut
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        reg.finalize();
        World w(reg);
        const EntityId a = w.create(), b = w.create(), c = w.create();
        w.add<Transform>(a)->position = {10, 0, 0};
        w.get<Transform>(a)->rotation = quatFromYawPitchRoll(kPi / 2);  // forward -X
        w.add<Transform>(b);
        w.add<Transform>(c);
        Attachment* bc = w.add<Attachment>(c);  // c hangs on b and comes first in the list
        bc->parent = b;
        bc->localPosition = {0, 2, 0};
        Attachment* ab = w.add<Attachment>(b);  // b hangs on a, one meter in front of it
        ab->parent = a;
        ab->localPosition = {0, 0, -1};
        updateAttachments(w);
        CHECK(distanceSq(w.get<Transform>(b)->position, {9, 0, 0}) < 1e-8f);
        CHECK(distanceSq(w.get<Transform>(c)->position, {9, 2, 0}) < 1e-8f);
        CHECK(attachedTo(w, a) == std::vector<EntityId>{b});
        w.get<Attachment>(b)->parent = c;  // a loop: placed once, nothing hangs
        updateAttachments(w);
        CHECK(std::isfinite(w.get<Transform>(b)->position.x) && std::isfinite(w.get<Transform>(c)->position.y));
    }
    // a prefab with a part: both created, the part's parent is the new root
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        reg.finalize();
        World w(reg);
        w.create();  // the stored ids (1, 2) are taken by other entities here
        w.create();
        nlohmann::json prefab = {{"version", scene::kVersion},
                                 {"entities", nlohmann::json::array({
                                                  {{"id", 1u}, {"components", {{kTransformName, nlohmann::json::object()}}}},
                                                  {{"id", 2u}, {"components", {{kTransformName, nlohmann::json::object()},
                                                                              {kAttachmentName, {{"parent", 1u}, {"localPosition", {0, 0, -3}}}}}}},
                                              })}};
        const std::vector<EntityId> created = scene::loadPrefabEntities(w, prefab);
        CHECK(created.size() == 2 && created[0] != 1 && created[1] != 2);
        if (created.size() == 2) {
            CHECK(w.get<Attachment>(created[1]) && w.get<Attachment>(created[1])->parent == created[0]);
            w.get<Transform>(created[0])->position = {5, 0, 0};
            updateAttachments(w);
            CHECK(distanceSq(w.get<Transform>(created[1])->position, {5, 0, -3}) < 1e-8f);
        }
    }
    // replication: on the client the child is drawn from the parent's interpolated transform
    AttachModule module;
    PlaySettings ps;
    ps.clientCount = 1;
    ps.network = {.latencyMs = 50, .jitterMs = 10, .lossPercent = 5};
    PlaySession session(module, ps);
    CHECK(session.start());
    float worst = 0.0f;
    int samples = 0;
    for (int i = 0; i < 60 * 4; ++i) {
        session.update(1.0f / 60.0f);
        ClientHost& client = session.client(0);
        Transform p, c;
        if (!client.world().get<Attachment>(module.child) || !client.sampleTransform(module.parent, p) || !client.sampleTransform(module.child, c)) continue;
        const Vec3 expected = p.position + rotate(p.rotation, Vec3{0, 1, -2});
        worst = std::max(worst, std::sqrt(distanceSq(c.position, expected)) + (1.0f - std::abs(dot(c.rotation, p.rotation))));
        ++samples;
    }
    CHECK(samples > 100);
    CHECK(worst < 1e-4f);  // exactly where the parent is drawn, every frame
    const World& sw = session.server().defaultInstance()->world();
    const Transform* sp = sw.get<Transform>(module.parent);
    const Transform* sc = sw.get<Transform>(module.child);
    CHECK(sp && sc && std::sqrt(distanceSq(sc->position, sp->position + rotate(sp->rotation, Vec3{0, 1, -2}))) < 1e-4f);  // the server too
}

static void testSchemaMismatchIsRejected() {
    TestState s1, s2;
    TestModule good(s1), bad(s2, /*alteredSchema*/ true);

    ComponentRegistry cGood, cBad;
    RpcRegistry rGood, rBad;
    registerBuiltins(cGood);
    registerBuiltins(cBad);
    good.registerTypes(cGood, rGood);
    bad.registerTypes(cBad, rBad);
    cGood.finalize();
    cBad.finalize();
    CHECK(cGood.schemaHash() != cBad.schemaHash());

    LoopbackNetwork net;
    ServerHost server(net.server(), cGood, rGood);
    server.createInstance("Main");
    ClientHost client(net.connect(), cBad, rBad);
    setLogLevel(LogLevel::Error);
    auto prev = logLevel();
    setLogSink([](LogLevel, std::string_view) {});
    double t = 0;
    for (int i = 0; i < 100; ++i) {
        t += 0.016;
        net.setTime(t);
        server.tick();
        client.update(0.016f);
    }
    setLogSink(nullptr);
    setLogLevel(prev);
    CHECK(!client.connected());
    CHECK(client.closed());
    CHECK(client.rejectCode() == reject::kSchema);
    CHECK(server.clients().empty());
}

// ---------------------------------------------------------------- authentication (me/replication/Auth.h)

namespace authtest {
// Records what the server asks; the test decides (from any thread) through ServerHost::completeAuth.
struct Authenticator final : IServerAuthenticator {
    std::vector<AuthRequest> begun;
    std::vector<ClientId> cancelled, left;
    void begin(const AuthRequest& request) override { begun.push_back(request); }
    void cancel(ClientId client) override { cancelled.push_back(client); }
    void ended(ClientId client) override { left.push_back(client); }
    std::string adminCommand(const std::string& json) override {
        return json.find("\"sessions\"") != std::string::npos ? R"({"ok":true,"handledBy":"test"})" : std::string();
    }
};
struct Credentials final : ICredentialSource {
    State state = State::NeedsUser;
    std::string provider = "test";
    std::vector<uint8_t> credential{1, 2, 3};
    int polls = 0;
    PlayerAccount account;
    std::vector<uint8_t> ticket;
    std::string rejectedCode, rejectedDetails;
    State poll(std::string& p, std::vector<uint8_t>& c) override {
        ++polls;
        if (state == State::Ready) {
            p = provider;
            c = credential;
        }
        return state;
    }
    void welcomed(const PlayerAccount& a, std::span<const uint8_t> t) override {
        account = a;
        ticket.assign(t.begin(), t.end());
    }
    void rejected(std::string_view code, std::string_view, std::string_view details) override {
        rejectedCode = code;
        rejectedDetails = details;
    }
};
struct Listener final : IClientListener {
    int ticks = 0, connects = 0;
    void onTick(float) override { ++ticks; }
    void onConnected(ClientId) override { ++connects; }
};
}  // namespace authtest

static void testAuthenticationHandshake() {
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    components.finalize();
    LoopbackNetwork net;
    ServerSettings settings;
    settings.helloTimeout = 1.0f;  // 20 ticks
    settings.authTimeout = 0.5f;   // 10 ticks
    ServerHost server(net.server(), components, rpcs, settings);
    auto ownedAuth = std::make_unique<authtest::Authenticator>();
    authtest::Authenticator& auth = *ownedAuth;
    server.setAuthenticator(std::move(ownedAuth));
    server.createInstance("Main").start();
    auto prevLevel = logLevel();
    setLogSink([](LogLevel, std::string_view) {});

    double t = 0;
    std::vector<ClientHost*> clients;
    auto run = [&](int frames, bool serverTicks = true) {
        for (int i = 0; i < frames; ++i) {
            t += 0.05;
            net.setTime(t);
            if (serverTicks) server.tick();
            for (ClientHost* c : clients) c->update(0.05f);
        }
    };
    auto makeClient = [&](authtest::Credentials*& creds, authtest::Listener*& listener) {
        auto client = std::make_unique<ClientHost>(ClientHost::TransportFactory([&](std::string*) { return net.connect(); }), components, rpcs);
        auto c = std::make_unique<authtest::Credentials>();
        auto l = std::make_unique<authtest::Listener>();
        creds = c.get();
        listener = l.get();
        client->setCredentialSource(std::move(c));
        client->setListener(std::move(l));
        clients.push_back(client.get());
        return client;
    };

    // 1. Offline until the player signs in: the game's code runs, nothing connects.
    authtest::Credentials* creds1 = nullptr;
    authtest::Listener* game1 = nullptr;
    auto c1 = makeClient(creds1, game1);
    run(10);
    CHECK(c1->phase() == ClientHost::Phase::Offline);
    CHECK(game1->ticks == 10);
    CHECK(creds1->polls == 10);
    CHECK(server.pendingConnections() == 0);
    // Signed in: Hello with the credential; the server waits for the verdict without stopping its ticks.
    creds1->state = ICredentialSource::State::Ready;
    const Tick before = server.currentTick();
    run(5);
    CHECK(server.currentTick() == before + 5);
    CHECK(auth.begun.size() == 1);
    const ClientId id1 = auth.begun.empty() ? kNoClient : auth.begun[0].client;
    CHECK(!auth.begun.empty() && auth.begun[0].provider == "test" && auth.begun[0].credential == std::vector<uint8_t>({1, 2, 3}));
    CHECK(c1->phase() == ClientHost::Phase::Authenticating);
    CHECK(server.clients().empty());
    CHECK(server.pendingConnections() == 1);
    CHECK(server.accountOf(id1) == nullptr);
    // The verdict comes from another thread (an HTTP request finishing, for example).
    std::thread([&] {
        AuthDecision ok;
        ok.accepted = true;
        ok.account = {"test:42", "Ala", "test", R"({"level":"gold"})"};
        ok.sessionTicket = {9, 8, 7};
        server.completeAuth(id1, std::move(ok));
    }).join();
    run(10);
    CHECK(c1->connected());
    CHECK(c1->phase() == ClientHost::Phase::Connected);
    CHECK(game1->connects == 1);
    CHECK(c1->account().accountId == "test:42" && c1->account().displayName == "Ala" && c1->account().provider == "test");
    CHECK(creds1->account.accountId == "test:42" && creds1->ticket == std::vector<uint8_t>({9, 8, 7}));
    CHECK(server.clients() == std::vector<ClientId>{id1});
    const PlayerAccount* account = server.accountOf(id1);
    CHECK(account && account->accountId == "test:42" && account->claimsJson == R"({"level":"gold"})");
    CHECK(server.pendingConnections() == 0);
    // The admin channel: status shows who the players are; account commands go to the authenticator.
    const nlohmann::json status = runAdminCommand(server, {{"command", "status"}});
    CHECK(status["instances"][0]["players"].size() == 1 && status["instances"][0]["players"][0].value("accountId", std::string()) == "test:42");
    CHECK(runAdminCommand(server, {{"command", "sessions"}}).value("handledBy", std::string()) == "test");
    CHECK(!runAdminCommand(server, {{"command", "bans"}}).value("ok", true));  // the test's authenticator does not handle it
    auto ban = parseAdminCommand("ban #3 7d spamming in chat", nullptr);
    CHECK(ban && (*ban)["player"] == "3" && (*ban)["duration"] == "7d" && (*ban)["reason"] == "spamming in chat");
    auto banAccount = parseAdminCommand("ban steam:765 griefing", nullptr);
    CHECK(banAccount && (*banAccount)["account"] == "steam:765" && !banAccount->contains("duration") && (*banAccount)["reason"] == "griefing");
    auto unban = parseAdminCommand("unban steam:765", nullptr);
    CHECK(unban && (*unban)["command"] == "unban" && (*unban)["account"] == "steam:765");

    // 2. Refused: the code and the details reach the client and its credential source.
    authtest::Credentials* creds2 = nullptr;
    authtest::Listener* game2 = nullptr;
    auto c2 = makeClient(creds2, game2);
    creds2->state = ICredentialSource::State::Ready;
    run(5);
    CHECK(auth.begun.size() == 2);
    AuthDecision no;
    no.code = reject::kProviderNotAccepted;
    no.reason = "use Steam";
    no.details = R"({"accepted":["steam"]})";
    if (auth.begun.size() == 2) server.completeAuth(auth.begun[1].client, no);
    // A second verdict for the same client changes nothing.
    if (auth.begun.size() == 2) server.completeAuth(auth.begun[1].client, AuthDecision{.accepted = true});
    run(10);
    CHECK(c2->closed() && !c2->connected());
    CHECK(c2->rejectCode() == reject::kProviderNotAccepted);
    CHECK(c2->closeReason() == "use Steam");
    CHECK(creds2->rejectedCode == reject::kProviderNotAccepted && creds2->rejectedDetails == R"({"accepted":["steam"]})");
    CHECK(game2->connects == 0);
    CHECK(server.clients().size() == 1);

    // 3. Never verified: auth_timeout, and the authenticator hears that it may stop.
    authtest::Credentials* creds3 = nullptr;
    authtest::Listener* game3 = nullptr;
    auto c3 = makeClient(creds3, game3);
    creds3->state = ICredentialSource::State::Ready;
    run(30);
    CHECK(auth.begun.size() == 3);
    CHECK(c3->rejectCode() == reject::kAuthTimeout);
    CHECK(auth.begun.size() == 3 && auth.cancelled == std::vector<ClientId>{auth.begun[2].client});
    // ...and a verdict after the timeout is ignored.
    if (auth.begun.size() == 3) {
        AuthDecision late;
        late.accepted = true;
        server.completeAuth(auth.begun[2].client, late);
    }
    run(3);
    CHECK(server.clients().size() == 1);

    // 4. A connection that never says Hello is dropped after helloTimeout; meanwhile it counts as pending.
    auto silent = net.connect();
    run(3);
    CHECK(server.pendingConnections() == 1);
    run(25);
    CHECK(server.pendingConnections() == 0);

    // 5. A kick after Welcome: code "kicked", and the authenticator hears the player left. Game code
    // hearing that the player left still sees the account (to save the player's data by it).
    struct Leaving final : IProcessListener {
        ServerHost* server = nullptr;
        std::string account;
        void onClientDisconnected(ClientId c) override {
            if (const PlayerAccount* a = server->accountOf(c)) account = a->accountId;
        }
    };
    auto leavingOwned = std::make_unique<Leaving>();
    Leaving& leaving = *leavingOwned;
    leaving.server = &server;
    server.setProcessListener(std::move(leavingOwned));
    server.kick(id1, "bye");
    run(10);
    CHECK(c1->closed() && c1->rejectCode() == reject::kKicked && c1->closeReason() == "bye");
    CHECK(auth.left == std::vector<ClientId>{id1});
    CHECK(leaving.account == "test:42");
    CHECK(server.accountOf(id1) == nullptr);
    CHECK(server.clients().empty());

    // 6. A client whose credential source says "no authentication" connects with an empty provider.
    authtest::Credentials* creds4 = nullptr;
    authtest::Listener* game4 = nullptr;
    auto c4 = makeClient(creds4, game4);
    creds4->state = ICredentialSource::State::None;
    run(5);
    CHECK(auth.begun.size() == 4 && auth.begun.back().provider.empty() && auth.begun.back().credential.empty());

    clients.clear();
    setLogSink(nullptr);
    setLogLevel(prevLevel);
}

// A server without an authenticator takes clients without accounts, as before (projects without me.auth).
static void testHandshakeWithoutAuthentication() {
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    components.finalize();
    LoopbackNetwork net;
    ServerHost server(net.server(), components, rpcs);
    server.createInstance("Main").start();
    // ...with a transport (connects at once) and with a factory without a credential source.
    ClientHost a(net.connect(), components, rpcs);
    ClientHost b(ClientHost::TransportFactory([&](std::string*) { return net.connect(); }), components, rpcs);
    double t = 0;
    for (int i = 0; i < 20; ++i) {
        t += 0.05;
        net.setTime(t);
        server.tick();
        a.update(0.05f);
        b.update(0.05f);
    }
    CHECK(a.connected() && b.connected());
    CHECK(a.account().accountId.empty());
    CHECK(server.clients().size() == 2);
    CHECK(runAdminCommand(server, {{"command", "sessions"}}).value("error", std::string()).find("me.auth") != std::string::npos);
    for (ClientId c : server.clients()) CHECK(server.accountOf(c) == nullptr);
    // A factory that fails closes the client with its error.
    ClientHost failing(ClientHost::TransportFactory([](std::string* error) -> std::unique_ptr<ITransport> {
                           *error = "no route";
                           return nullptr;
                       }),
                       components, rpcs);
    failing.update(0.05f);
    CHECK(failing.closed() && failing.closeReason() == "no route");
}

// ---------------------------------------------------------------- limits against abusive clients (ServerSettings::limits)

namespace limitstest {
struct RpcCounter final : IServerListener {
    int* count;
    explicit RpcCounter(int* c) : count(c) {}
    void onRpc(ClientId, RpcId, std::span<const uint8_t>) override { ++*count; }
};
// Steps the server and the clients until `done` (at most `frames`).
template <typename Done>
void run(LoopbackNetwork& net, double& t, ServerHost& server, std::initializer_list<ClientHost*> clients, int frames, Done done) {
    for (int i = 0; i < frames && !done(); ++i) {
        t += 0.02;
        net.setTime(t);
        server.tick();
        for (ClientHost* c : clients) c->update(0.02f);
    }
}
std::vector<uint8_t> helloBytes(uint64_t schemaHash) {
    BitWriter w;
    proto::writeMsg(w, proto::Msg::Hello);
    w.writeU32(proto::kVersion);
    w.writeBits(schemaHash, 64);
    w.writeString("");
    w.writeBlob({});
    proto::writeMsg(w, proto::Msg::End);
    return {w.bytes().begin(), w.bytes().end()};
}
}  // namespace limitstest

// RPC floods are dropped and end in a kick; malformed messages are strikes; a trusted connection (the player of a
// local game) is never limited; the slot of a removed client is free again at once.
static void testClientLimits() {
    using namespace limitstest;
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    components.finalize();
    CHECK(rpcs.add("Fire", RpcDirection::ToServer));
    const RpcId fire = fnv1a32("Fire");
    const uint8_t payload[4] = {1, 2, 3, 4};
    auto prevLevel = logLevel();
    setLogSink([](LogLevel, std::string_view) {});

    ServerSettings settings;
    settings.limits.rpcsPerSecond = 1.0f;  // a burst of 5, then about one a second
    settings.limits.rpcBurst = 5.0f;
    settings.maxClients = 2;
    {
        LoopbackNetwork net;
        ServerHost server(net.server(), components, rpcs, settings);
        int handled = 0;
        MapInstance& main = server.createInstance("Main");
        main.setListener(std::make_unique<RpcCounter>(&handled));
        main.start();
        double t = 0;
        ClientHost flooder(net.connect(), components, rpcs);
        ClientHost calm(net.connect(), components, rpcs);
        run(net, t, server, {&flooder, &calm}, 50, [&] { return flooder.connected() && calm.connected() && server.clients().size() == 2; });
        CHECK(flooder.connected() && calm.connected());
        // 4 RPCs: within the burst.
        for (int i = 0; i < 4; ++i) calm.sendRpc(fire, payload);
        // 30 at once: 5 are taken, the rest are dropped, 1 strike each: removed at the 20th drop.
        for (int i = 0; i < 30; ++i) flooder.sendRpc(fire, payload);
        ServerHost::AbuseStats before;
        run(net, t, server, {&flooder, &calm}, 50, [&] { return flooder.closed(); });
        CHECK(flooder.closed());
        CHECK(flooder.rejectCode() == reject::kProtocol);
        CHECK(handled == 4 + 5);
        CHECK(server.clients().size() == 1);
        CHECK(server.abuseStats(server.clients()[0], before) && before.rpcsDropped == 0 && before.malformed == 0);
        CHECK(calm.connected());

        // The flooder's place is free again: a new player gets in although maxClients is 2.
        ClientHost next(net.connect(), components, rpcs);
        run(net, t, server, {&calm, &next}, 50, [&] { return next.connected(); });
        CHECK(next.connected());
        CHECK(server.clients().size() == 2);
    }
    {
        // Malformed messages from a raw connection: 5 points each (fading at 1 a second), removed at 20.
        LoopbackNetwork net;
        ServerHost server(net.server(), components, rpcs, settings);
        server.createInstance("Main").start();
        auto raw = net.connect();
        double t = 0;
        auto pump = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                t += 0.02;
                net.setTime(t);
                server.tick();
                raw->update();
            }
        };
        bool welcomed = false, rejected = false, disconnected = false;
        auto readAll = [&] {
            NetEvent ev;
            while (raw->poll(ev)) {
                if (ev.type == NetEvent::Type::Disconnected) disconnected = true;
                if (ev.type != NetEvent::Type::Message || ev.data.empty()) continue;
                if (ev.data[0] == static_cast<uint8_t>(proto::Msg::Welcome)) welcomed = true;
                if (ev.data[0] == static_cast<uint8_t>(proto::Msg::Reject)) {
                    BitReader r(ev.data);
                    r.readU8();
                    rejected = r.readString() == reject::kProtocol;
                }
            }
        };
        pump(2);
        readAll();
        const std::vector<uint8_t> hello = helloBytes(combinedSchemaHash(components, rpcs));
        raw->send(1, Channel::Reliable, hello);
        pump(5);
        readAll();
        CHECK(welcomed && server.clients().size() == 1);
        const ClientId id = server.clients().empty() ? kNoClient : server.clients()[0];
        const uint8_t garbage[3] = {0xEE, 0x01, 0x02};                       // an unknown message type
        const uint8_t truncated[2] = {static_cast<uint8_t>(proto::Msg::RpcToServer), 0x01};  // an RPC cut short
        raw->send(1, Channel::Reliable, garbage);
        raw->send(1, Channel::Reliable, truncated);
        raw->send(1, Channel::Unreliable, garbage);                              // no Epoch record
        pump(3);
        readAll();
        ServerHost::AbuseStats stats;
        CHECK(server.abuseStats(id, stats) && stats.malformed == 3 && stats.strikes > 10.0f);
        CHECK(!rejected && server.clients().size() == 1);
        raw->send(1, Channel::Reliable, garbage);
        raw->send(1, Channel::Reliable, garbage);
        pump(5);
        readAll();
        CHECK(rejected && disconnected);
        CHECK(server.clients().empty());
        CHECK(server.pendingConnections() == 0);

        // Before the handshake nothing bigger than a credential is taken.
        auto big = net.connect();
        pump(2);
        std::vector<uint8_t> huge(proto::kMaxCredentialBytes + 8192, 0);
        huge[0] = static_cast<uint8_t>(proto::Msg::Hello);
        big->send(1, Channel::Reliable, huge);
        pump(5);
        big->update();
        NetEvent ev;
        bool bigRejected = false;
        while (big->poll(ev))
            if (ev.type == NetEvent::Type::Disconnected) bigRejected = true;
        CHECK(bigRejected);
        CHECK(server.pendingConnections() == 0);
    }
    {
        // A trusted connection is not limited (a local game's own player).
        LoopbackNetwork net;
        ServerHost server(net.server(), components, rpcs, settings);
        server.setTrustedConnections([](ConnectionId) { return true; });
        int handled = 0;
        MapInstance& main = server.createInstance("Main");
        main.setListener(std::make_unique<RpcCounter>(&handled));
        main.start();
        double t = 0;
        ClientHost player(net.connect(), components, rpcs);
        run(net, t, server, {&player}, 50, [&] { return player.connected(); });
        for (int i = 0; i < 30; ++i) player.sendRpc(fire, payload);
        run(net, t, server, {&player}, 10, [&] { return handled == 30; });
        CHECK(handled == 30);
        CHECK(player.connected());
    }
    setLogSink(nullptr);
    setLogLevel(prevLevel);
}

#ifndef __EMSCRIPTEN__
// A refused client (here: built from other code) leaves the server at once, over real UDP too: its place in
// maxClients is free for the next player (ENet reported no Disconnected for a connection the server closed).
static void testEnetRefusedClientFreesSlot() {
    TestState s1, s2;
    TestModule good(s1), bad(s2, /*alteredSchema*/ true);
    ComponentRegistry cGood, cBad;
    RpcRegistry rGood, rBad;
    registerBuiltins(cGood);
    registerBuiltins(cBad);
    good.registerTypes(cGood, rGood);
    bad.registerTypes(cBad, rBad);
    cGood.finalize();
    cBad.finalize();

    std::string error;
    EnetServerSettings net{.port = 47393, .maxClients = 8, .bindAddress = "127.0.0.1"};
    auto serverTransport = listenEnet(net, &error);
    CHECK(serverTransport != nullptr);
    if (!serverTransport) return;
    ServerSettings settings;
    settings.maxClients = 1;
    ServerHost server(*serverTransport, cGood, rGood, settings);
    server.createInstance("Main").start();
    auto prevLevel = logLevel();
    setLogSink([](LogLevel, std::string_view) {});
    auto step = [&](std::initializer_list<ClientHost*> clients, int frames, auto done) {
        for (int i = 0; i < frames && !done(); ++i) {
            server.tick();
            for (ClientHost* c : clients) c->update(0.01f);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    };
    ClientHost wrong(connectEnet("127.0.0.1", net.port, &error), cBad, rBad);
    step({&wrong}, 300, [&] { return wrong.closed(); });
    CHECK(wrong.rejectCode() == reject::kSchema);
    step({}, 5, [] { return false; });
    CHECK(server.pendingConnections() == 0);
    ClientHost right(connectEnet("127.0.0.1", net.port, &error), cGood, rGood);
    step({&right}, 300, [&] { return right.connected() || right.closed(); });
    CHECK(right.connected());
    CHECK(right.rejectCode().empty());
    setLogSink(nullptr);
    setLogLevel(prevLevel);
}

#endif  // __EMSCRIPTEN__

// ---------------------------------------------------------------- encrypted connections (me/net/SecureChannel.h)

static void testSecureChannel() {
    IdentityKey identity;
    CHECK(IdentityKey::generate(identity));
    IdentityKey other;
    CHECK(IdentityKey::generate(other));
    CHECK(IdentityKey::fromSeed(identity.seed).publicKey == identity.publicKey);  // the seed is the key

    // A handshake with the right pinned key, then packets both ways.
    SecureChannel client, server;
    const std::vector<uint8_t> hello = client.clientHello();
    CHECK(hello.size() == SecureChannel::kClientHelloSize && hello[0] == SecureChannel::kClientHello);
    const std::vector<uint8_t> answer = server.acceptClientHello(hello, identity);
    CHECK(answer.size() == SecureChannel::kServerHelloSize);
    CHECK(server.ready() && !client.ready());
    CHECK(client.acceptServerHello(answer, &identity.publicKey) == SecureChannel::Verified::Yes);
    CHECK(client.ready() && client.serverIdentity() == identity.publicKey);

    const std::vector<uint8_t> text = {'h', 'e', 'l', 'l', 'o'};
    std::vector<uint8_t> plain;
    std::vector<uint8_t> p1 = client.seal(0, text), p2 = client.seal(0, text);
    CHECK(p1.size() == text.size() + SecureChannel::kOverhead && p1 != p2);  // the same text never looks the same
    CHECK(std::search(p1.begin(), p1.end(), text.begin(), text.end()) == p1.end());
    CHECK(server.open(0, true, p1, plain) && plain == text);
    CHECK(!server.open(0, true, p1, plain));                 // a replay
    CHECK(server.open(0, true, p2, plain) && plain == text);
    client.seal(0, text);  // packet 3: lost
    const std::vector<uint8_t> p4 = client.seal(0, text);
    CHECK(!server.open(0, true, p4, plain));                 // a reliable channel must not skip one
    std::vector<uint8_t> back = server.seal(0, text);
    CHECK(!server.open(0, true, back, plain));               // the server's own packets are not the client's
    CHECK(client.open(0, true, back, plain) && plain == text);
    std::vector<uint8_t> forged = server.seal(0, text);
    forged.back() ^= 1;
    CHECK(!client.open(0, true, forged, plain));             // a changed byte
    std::vector<uint8_t> otherChannel = server.seal(1, text);
    CHECK(!client.open(0, false, otherChannel, plain));      // a packet of channel 1 is no packet of channel 0

    // Unreliable: lost and reordered packets are fine, replays and very old ones are not.
    std::vector<std::vector<uint8_t>> u;
    for (int i = 0; i < 300; ++i) u.push_back(client.seal(1, text));
    CHECK(server.open(1, false, u[10], plain));
    CHECK(server.open(1, false, u[5], plain));               // late but within the window
    CHECK(!server.open(1, false, u[5], plain));              // a replay
    CHECK(server.open(1, false, u[299], plain));
    CHECK(!server.open(1, false, u[20], plain));             // older than 256 packets
    CHECK(server.open(1, false, u[200], plain));

    // Another server's key, a broken signature, another version.
    {
        SecureChannel c, s2;
        const std::vector<uint8_t> h = c.clientHello();
        const std::vector<uint8_t> a = s2.acceptClientHello(h, other);
        std::string error;
        CHECK(c.acceptServerHello(a, &identity.publicKey, &error) == SecureChannel::Verified::Failed && !error.empty());
        CHECK(!c.ready());
    }
    {
        SecureChannel c, s2;
        const std::vector<uint8_t> h = c.clientHello();
        std::vector<uint8_t> a = s2.acceptClientHello(h, identity);
        a[3] ^= 1;  // the server's ephemeral key changed on the way
        CHECK(c.acceptServerHello(a, nullptr) == SecureChannel::Verified::Failed);
    }
    {
        SecureChannel c, s2;
        const std::vector<uint8_t> h = c.clientHello();
        CHECK(c.acceptServerHello(s2.acceptClientHello(h, identity), nullptr) == SecureChannel::Verified::NotChecked && c.ready());
        std::vector<uint8_t> old = h;
        old[1] = 0;
        SecureChannel s3;
        CHECK(s3.acceptClientHello(old, identity).empty());
    }
    std::array<uint8_t, 4> bytes{};
    CHECK(fromHex("00ff7A10", bytes) && bytes[1] == 0xFF && bytes[2] == 0x7A && toHex(bytes) == "00ff7a10");
    CHECK(!fromHex("00ff7", bytes) && !fromHex("zzff7a10", bytes));
}

#ifndef __EMSCRIPTEN__
// Encrypted connections over ENet: a pinned key, a wrong key, and the two sides disagreeing about encryption.
static void testEnetEncryption() {
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    components.finalize();
    IdentityKey identity, other;
    CHECK(IdentityKey::generate(identity) && IdentityKey::generate(other));
    auto prevLevel = logLevel();
    setLogSink([](LogLevel, std::string_view) {});
    auto play = [&](bool serverEncrypts, EnetClientSettings clientSettings, std::string* reason) {
        std::string error;
        EnetServerSettings net{.port = 47395, .maxClients = 4, .bindAddress = "127.0.0.1"};
        net.encrypt = serverEncrypts;
        net.identitySeed = identity.seed;
        PublicKey announced{};
        auto transport = listenEnet(net, &error, &announced);
        if (!transport) return false;
        if (serverEncrypts) CHECK(announced == identity.publicKey);
        ServerHost server(*transport, components, rpcs);
        server.createInstance("Main").start();
        ClientHost client(connectEnet("127.0.0.1", net.port, clientSettings, &error), components, rpcs);
        for (int i = 0; i < 300 && !client.connected() && !client.closed(); ++i) {
            server.tick();
            client.update(0.01f);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (reason) *reason = client.closeReason();
        const bool ok = client.connected() && server.clients().size() == 1;
        return ok;
    };
    std::string reason;
    CHECK(play(true, {.encrypt = true, .serverKey = identity.publicKey}, &reason));  // verified
    CHECK(play(true, {}, &reason));                                                  // encrypted, not verified
    CHECK(!play(true, {.encrypt = true, .serverKey = other.publicKey}, &reason));   // someone else's server
    CHECK(reason.find("key") != std::string::npos);
    CHECK(!play(true, {.encrypt = false}, &reason));                                 // plaintext to an encrypting server
    CHECK(reason.find("encrypted") != std::string::npos);
    CHECK(!play(false, {}, &reason));                                                // wants encryption, the server has none
    CHECK(reason.find("encrypt") != std::string::npos);
    CHECK(play(false, {.encrypt = false}, &reason));                                 // both off
    setLogSink(nullptr);
    setLogLevel(prevLevel);
}

// ---------------------------------------------------------------- port mapping for host co-op (me/net/PortMapping.h)

// Host co-op over the internet (docs/design/network-security.md, section 6): a host registers with a rendezvous service and
// gets a code; one guest joins by the code over a punched direct path, another through the service's relay. On one
// machine every path is direct, so the relay is forced (punch = false); the packets still go through the relay port.
static void testRendezvousMessages() {
    namespace rv = me::rendezvous;
    // The protocol
    rv::Message m;
    m.type = rv::Type::JoinInfo;
    m.code = "K7QM2X";
    m.nonce = 0x0102030405060708ull;
    m.addresses.public4 = rv::Endpoint::v4(0xCB007105, 7777);
    m.addresses.local4 = rv::Endpoint::v4(0xC0A80102, 7777);
    m.addresses.local6.ip = {0x20, 0x01, 0x0D, 0xB8, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 5};
    m.addresses.local6.port = 7777;
    m.addresses.public6 = m.addresses.local6;  // no NAT: the service sees the machine's own address
    m.identity[0] = 9;
    m.relayPort = 40001;
    m.flags = rv::kFlagRelay;
    const std::vector<uint8_t> bytes = rv::encode(m);
    rv::Message back;
    CHECK(bytes.size() == rv::kMessageSize && rv::decode(bytes, back));
    CHECK(back.type == m.type && back.code == m.code && back.nonce == m.nonce && back.addresses == m.addresses && back.identity == m.identity && back.relayPort == 40001 && back.flags == rv::kFlagRelay);
    CHECK(rv::toString(m.addresses.public4) == "203.0.113.5:7777" && rv::toString(m.addresses.local6) == "[2001:db8:1:2::5]:7777");
    CHECK(m.addresses.public4.isV4() && !m.addresses.local6.isV4() && !rv::Endpoint{}.valid() && !rv::Endpoint::v4(0, 7777).valid());
    CHECK(m.addresses.candidates() == (std::vector{m.addresses.public4, m.addresses.public6, m.addresses.local4}));  // each once
    rv::Endpoint neighbour = m.addresses.local6, stranger = m.addresses.local6;
    neighbour.ip[15] = 9;
    stranger.ip[7] = 3;
    CHECK(rv::addressGroup(neighbour) == rv::addressGroup(m.addresses.local6) && rv::addressGroup(stranger) != rv::addressGroup(neighbour));  // a /64
    std::vector<uint8_t> other = bytes;
    other[4] = rv::kVersion + 1;
    CHECK(!rv::decode(other, back));  // another version
    CHECK(!rv::decode(std::span(bytes).first(40), back));
    CHECK(rv::normalizeCode("k7qm-2x") == "K7QM2X" && rv::normalizeCode("K7QM2") == "" && rv::normalizeCode("K7QM2O") == "");

}

// ip: this machine as the service's, the host's and the guests' address.
static void testRendezvousOn(const std::string& ip) {
    namespace rv = me::rendezvous;
    rv::Server service;
    std::string error;
    rv::ServerOptions options;
    options.port = 0;
    options.bindAddress = ip;
    CHECK(service.start(options, &error));
    if (!service.port()) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    const std::string serviceAddress = formatHostPort(ip, service.port());

    EnetServerSettings net{.port = 47396, .maxClients = 8, .bindAddress = ip};
    net.rendezvous = serviceAddress;
    PublicKey hostKey{};
    auto host = listenEnet(net, &error, &hostKey);
    CHECK(host != nullptr);
    if (!host) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    struct Side {
        std::unique_ptr<ITransport> transport;
        bool connected = false, closed = false;
        std::string reason;
        std::vector<std::string> received;
    };
    std::vector<ConnectionId> guests;
    std::vector<std::string> hostReceived;
    auto pump = [&](std::vector<Side*> sides, auto done) {
        for (int i = 0; i < 600 && !done(); ++i) {
            service.update();
            host->update();
            NetEvent ev;
            while (host->poll(ev)) {
                if (ev.type == NetEvent::Type::Connected) guests.push_back(ev.connection);
                if (ev.type == NetEvent::Type::Message) {
                    hostReceived.emplace_back(ev.data.begin(), ev.data.end());
                    host->send(ev.connection, Channel::Reliable, ev.data);  // echo
                }
            }
            host->flush();
            for (Side* side : sides) {
                side->transport->update();
                while (side->transport->poll(ev)) {
                    if (ev.type == NetEvent::Type::Connected) side->connected = true;
                    if (ev.type == NetEvent::Type::Disconnected) {
                        side->closed = true;
                        side->reason.assign(ev.data.begin(), ev.data.end());
                    }
                    if (ev.type == NetEvent::Type::Message) side->received.emplace_back(ev.data.begin(), ev.data.end());
                }
                side->transport->flush();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };

    // The host registers and gets a code. The service is slow at first, so the host asks more than once: still one game.
    for (int i = 0; i < 110; ++i) {
        host->update();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TransportReach reach;
    pump({}, [&] { return host->reach(reach) && !reach.joinCode.empty(); });
    CHECK(reach.joinCode.size() == rv::kCodeLength && reach.publicAddress == formatHostPort(ip, 47396));
    CHECK(service.stats().games == 1);

    // A guest joins by the code over a direct path (the host's key comes from the service and is checked).
    EnetJoinSettings join{.rendezvous = serviceAddress, .code = reach.joinCode};
    Side direct{joinEnet(join, EnetClientSettings{}, &error)};
    CHECK(direct.transport != nullptr);
    if (!direct.transport) return;
    pump({&direct}, [&] { return direct.connected || direct.closed; });
    CHECK(direct.connected);
    const std::string hello = "hello host";
    direct.transport->send(1, Channel::Reliable, std::span(reinterpret_cast<const uint8_t*>(hello.data()), hello.size()));
    pump({&direct}, [&] { return !direct.received.empty(); });
    CHECK(direct.received.size() == 1 && direct.received[0] == hello);
    CHECK(service.stats().relayedPackets == 0);

    // Another one through the relay.
    join.punch = false;
    Side relayed{joinEnet(join, EnetClientSettings{}, &error)};
    CHECK(relayed.transport != nullptr);
    if (!relayed.transport) return;
    pump({&direct, &relayed}, [&] { return relayed.connected || relayed.closed; });
    CHECK(relayed.connected && service.stats().relays == 1);
    const std::string relayedHello = "through the relay";
    relayed.transport->send(1, Channel::Reliable, std::span(reinterpret_cast<const uint8_t*>(relayedHello.data()), relayedHello.size()));
    pump({&direct, &relayed}, [&] { return !relayed.received.empty(); });
    CHECK(relayed.received.size() == 1 && relayed.received[0] == relayedHello);
    CHECK(guests.size() == 2 && service.stats().relayedPackets > 0);
    std::printf("  code %s, relay: %llu packets, %llu bytes\n", reach.joinCode.c_str(), static_cast<unsigned long long>(service.stats().relayedPackets),
                static_cast<unsigned long long>(service.stats().relayedBytes));

    // A wrong code, and a key that is not the host's.
    Side wrong{joinEnet({.rendezvous = serviceAddress, .code = reach.joinCode == "AAAAAA" ? "BBBBBB" : "AAAAAA"}, EnetClientSettings{}, &error)};
    pump({&wrong}, [&] { return wrong.connected || wrong.closed; });
    CHECK(!wrong.connected && wrong.reason.find("no game") != std::string::npos);
    EnetClientSettings pinned;
    pinned.serverKey = PublicKey{};
    pinned.serverKey->fill(7);
    Side impostor{joinEnet({.rendezvous = serviceAddress, .code = reach.joinCode}, pinned, &error)};
    pump({&impostor}, [&] { return impostor.connected || impostor.closed; });
    CHECK(!impostor.connected && impostor.closed);
    CHECK(joinEnet({.rendezvous = serviceAddress, .code = "no!"}, EnetClientSettings{}, &error) == nullptr && error.find("not a game code") != std::string::npos);

    // The host closes the game: the service forgets the code and its relays.
    direct.transport.reset();
    relayed.transport.reset();
    host.reset();
    for (int i = 0; i < 20 && service.stats().games; ++i) {
        service.wait(10);
        service.update();
    }
    CHECK(service.stats().games == 0 && service.stats().relays == 0);
}

// The same over IPv4 and, where the system has it, IPv6.
static bool hasIpv6() {
    std::string error;
    return listenEnet({.port = 47396, .maxClients = 1, .bindAddress = "::1"}, &error) != nullptr;
}

static void testRendezvous() {
    testRendezvousMessages();
    testRendezvousOn("127.0.0.1");
    if (hasIpv6()) testRendezvousOn("::1");
    else std::printf("  no IPv6 on this machine: only IPv4 is tested\n");
}

// A server on every interface takes IPv4 and IPv6 clients on one port; the limit of connections per address.
static void testEnetAddresses() {
    std::string error;
    EnetServerSettings net{.port = 47394, .maxClients = 16, .maxConnectionsPerAddress = 3};
    auto server = listenEnet(net, &error);
    CHECK(server != nullptr);
    if (!server) return;
    std::vector<std::unique_ptr<ITransport>> clients;
    const auto connects = [&](const std::string& host) {
        clients.push_back(connectEnet(host, net.port, &error));
        if (!clients.back()) return false;
        bool connected = false, closed = false;
        for (int i = 0; i < 200 && !connected && !closed; ++i) {
            NetEvent ev;
            server->update();
            while (server->poll(ev)) {}
            server->flush();
            for (auto& client : clients) {
                client->update();
                while (client->poll(ev)) {
                    if (client != clients.back()) continue;
                    connected |= ev.type == NetEvent::Type::Connected;
                    closed |= ev.type == NetEvent::Type::Disconnected;
                }
                client->flush();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return connected;
    };
    const bool v6 = hasIpv6();
    CHECK(connects("127.0.0.1"));
    CHECK(connects("localhost"));  // may be ::1 first, 127.0.0.1 or both
    if (v6) CHECK(connects("::1"));
    clients.clear();
    for (int i = 0; i < 20; ++i) {  // the server sees them leave
        NetEvent ev;
        server->update();
        while (server->poll(ev)) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    for (int i = 0; i < 3; ++i) CHECK(connects("127.0.0.1"));
    CHECK(!connects("127.0.0.1"));    // the fourth from one address (ports do not count)
    if (v6) CHECK(connects("::1"));   // another address
    // A name with several addresses of which only one answers (localhost: ::1 and 127.0.0.1, where the system has both).
    clients.clear();
    net.port = 47392;
    net.bindAddress = "127.0.0.1";
    server = listenEnet(net, &error);
    CHECK(server != nullptr);
    if (server) CHECK(connects("localhost"));
    server.reset();
    CHECK(listenEnet({.port = 47392, .bindAddress = "not an address"}, &error) == nullptr && error.find("bind address") != std::string::npos);
}

// Everything sent on the unreliable channel arrives over a connection that loses nothing, also when the frames of the two
// programs are uneven: ENet by itself drops a part of it when the round trip gets longer.
static void testEnetSendsEverything() {
    std::string error;
    auto server = listenEnet(EnetServerSettings{.port = 47391, .maxClients = 2}, &error);
    auto client = connectEnet("127.0.0.1", 47391, &error);
    CHECK(server && client);
    if (!server || !client) return;
    int sent = 0, there = 0, back = 0;
    bool connected = false;
    for (int i = 0; i < 700; ++i) {
        NetEvent ev;
        server->update();
        while (server->poll(ev)) {
            if (ev.type != NetEvent::Type::Message) continue;
            ++there;
            server->send(ev.connection, Channel::Unreliable, ev.data);
        }
        server->flush();
        client->update();
        while (client->poll(ev)) {
            connected |= ev.type == NetEvent::Type::Connected;
            back += ev.type == NetEvent::Type::Message;
        }
        if (connected && i < 680) {
            const std::vector<uint8_t> message(200, 1);
            client->send(1, Channel::Unreliable, message);
            ++sent;
        }
        client->flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(i % 100 < 70 ? 2 : 14));  // a stretch of slower frames now and then
    }
    CHECK(sent > 500);
    CHECK(there == sent && back == sent);
    if (there != sent || back != sent) std::printf("  sent %d, arrived %d, came back %d\n", sent, there, back);
}

// stop() while clients connect, talk and hang up: a client's own thread closes its socket at the same moment stop() shuts
// it down (ThreadSanitizer checks that, scripts/sanitize.sh; without it: nothing hangs, every answer is whole).
static void testHttpServerStop() {
    std::atomic<int> wrong{0};
    int answers = 0;
    for (int round = 0; round < 10; ++round) {
        HttpServer server;
        std::string error;
        const bool started = server.start(0, [](const HttpRequest& req, HttpConnection& conn) {
            conn.respond({.status = 200, .contentType = "text/plain", .body = req.body});
        }, &error);
        CHECK(started);
        if (!started) return;
        std::atomic<bool> quit{false};
        std::atomic<int> answered{0};
        std::vector<std::thread> clients;
        for (int c = 0; c < 4; ++c)
            clients.emplace_back([&, port = server.port()] {
                while (!quit.load()) {
                    HttpRequest request;
                    request.method = "POST";
                    request.path = "/";
                    request.body = "hello";
                    HttpResponse response;
                    if (!httpRequest("127.0.0.1", port, request, response, 1000, nullptr)) continue;  // stopped meanwhile
                    if (response.status == 200 && response.body == "hello") ++answered;
                    else ++wrong;
                }
            });
        for (int i = 0; i < 2000 && answered.load() < 8; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        server.stop();
        CHECK(!server.running());
        quit = true;
        for (auto& c : clients) c.join();
        answers += answered.load();
    }
    CHECK(answers >= 80 && wrong.load() == 0);
}

#ifndef _WIN32
// A program the editor starts and leaves behind (MSBuild's reused nodes) must not keep the editor's port.
static void testHttpServerChildProcess() {
    const auto handler = [](const HttpRequest&, HttpConnection& conn) { conn.respond({}); };
    std::string error;
    HttpServer first;
    CHECK(first.start(0, handler, &error));
    const uint16_t port = first.port();
    FILE* child = popen("exec sleep 30 & echo $!", "r");
    int pid = 0;
    CHECK(child && std::fscanf(child, "%d", &pid) == 1 && pid > 0);
    first.stop();
    HttpServer second;
    CHECK(second.start(port, handler, &error));
    second.stop();
    if (pid > 0) ::kill(pid, SIGKILL);
    if (child) pclose(child);
}
#endif

static void testPortMapping() {
    // NAT-PMP packets
    const std::vector<uint8_t> request = PortMapping::natPmpMapRequest(7777, 7777, 7200);
    CHECK(request.size() == 12 && request[1] == 1 && request[4] == 0x1E && request[5] == 0x61);
    const uint8_t mapped[16] = {0, 129, 0, 0, 0, 0, 0, 5, 0x1E, 0x61, 0x1E, 0x62, 0, 0, 0x1C, 0x20};
    uint16_t external = 0;
    uint32_t lifetime = 0;
    std::string error;
    CHECK(PortMapping::parseNatPmpMap(mapped, sizeof(mapped), external, lifetime, &error) && external == 7778 && lifetime == 7200);
    uint8_t refused[16];
    std::memcpy(refused, mapped, 16);
    refused[3] = 2;
    CHECK(!PortMapping::parseNatPmpMap(refused, sizeof(refused), external, lifetime, &error) && error.find("not authorized") != std::string::npos);
    const uint8_t address[12] = {0, 128, 0, 0, 0, 0, 0, 5, 203, 0, 113, 7};
    std::string text;
    CHECK(PortMapping::parseNatPmpAddress(address, sizeof(address), text) && text == "203.0.113.7");
    // SSDP and the device description
    CHECK(PortMapping::ssdpLocation("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nLocation: http://192.168.1.1:5000/rootDesc.xml \r\n\r\n") ==
          "http://192.168.1.1:5000/rootDesc.xml");
    CHECK(PortMapping::ssdpLocation("HTTP/1.1 200 OK\r\n\r\n").empty());
    const std::string description = R"(<?xml version="1.0"?><root><device><serviceList>
        <service><serviceType>urn:schemas-upnp-org:service:Layer3Forwarding:1</serviceType><controlURL>/l3f</controlURL></service>
        <service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>
                 <controlURL>ctl/IPConn</controlURL></service></serviceList></device></root>)";
    std::string control, service;
    CHECK(PortMapping::findWanService(description, "http://192.168.1.1:5000/rootDesc.xml", control, service));
    CHECK(control == "http://192.168.1.1:5000/ctl/IPConn" && service == "urn:schemas-upnp-org:service:WANIPConnection:1");
    CHECK(PortMapping::xmlValue("<s:Body><u:R><NewExternalIPAddress> 198.51.100.4 </NewExternalIPAddress></u:R></s:Body>", "NewExternalIPAddress") ==
          "198.51.100.4");

    // The whole UPnP exchange with a pretend router; NAT-PMP first gets no answer (nothing listens there).
    std::mutex m;
    std::vector<std::string> actions;
    std::string addBody;
    HttpServer router;
    const bool started = router.start(0, [&](const HttpRequest& req, HttpConnection& conn) {
        HttpResponse r;
        r.contentType = "text/xml";
        if (req.method == "GET" && req.path == "/desc.xml") {
            r.body = R"(<root><device><serviceList><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>
                       <controlURL>/ctl</controlURL></service></serviceList></device></root>)";
        } else if (req.method == "POST" && req.path == "/ctl") {
            std::string action = req.header("soapaction");
            action = action.substr(action.find('#') + 1);
            action.erase(std::remove(action.begin(), action.end(), '"'), action.end());
            std::lock_guard lock(m);
            actions.push_back(action);
            if (action == "AddPortMapping") addBody = req.body;
            r.body = action == "GetExternalIPAddress"
                         ? "<s:Envelope><s:Body><u:GetExternalIPAddressResponse><NewExternalIPAddress>198.51.100.4</NewExternalIPAddress>"
                           "</u:GetExternalIPAddressResponse></s:Body></s:Envelope>"
                         : "<s:Envelope><s:Body/></s:Envelope>";
        } else {
            r.status = 404;
        }
        conn.respond(r);
    }, &error);
    CHECK(started);
    if (!started) return;
    {
        PortMappingOptions options;
        options.port = 47397;
        options.gateway = "127.0.0.1";
        options.natPmpPort = 47398;  // nobody answers
        options.timeoutMs = 600;
        options.upnpLocation = "http://127.0.0.1:" + std::to_string(router.port()) + "/desc.xml";
        options.description = "Test <game>";
        PortMapping mapping(options);
        for (int i = 0; i < 300 && !mapping.done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(mapping.done());
        const PortMappingResult r = mapping.result();
        CHECK(r.ok && r.method == "UPnP" && r.externalAddress == "198.51.100.4" && r.externalPort == 47397);
        std::lock_guard lock(m);
        CHECK(addBody.find("<NewProtocol>UDP</NewProtocol>") != std::string::npos);
        CHECK(addBody.find("<NewInternalClient>127.0.0.1</NewInternalClient>") != std::string::npos);
        CHECK(addBody.find("Test &lt;game&gt;") != std::string::npos);
    }  // destroyed: the mapping is removed
    {
        std::lock_guard lock(m);
        CHECK(actions.size() == 3 && actions[0] == "AddPortMapping" && actions[1] == "GetExternalIPAddress" && actions[2] == "DeletePortMapping");
    }
    // Nothing answers at all: a reason for the log.
    PortMappingOptions none;
    none.port = 47399;
    none.gateway = "127.0.0.1";
    none.natPmpPort = 47398;
    none.timeoutMs = 300;
    none.upnpLocation = "http://127.0.0.1:" + std::to_string(router.port()) + "/missing.xml";
    PortMapping failing(none);
    for (int i = 0; i < 300 && !failing.done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const PortMappingResult f = failing.result();
    CHECK(failing.done() && !f.ok && f.error.find("NAT-PMP") != std::string::npos && f.error.find("UPnP") != std::string::npos);
    router.stop();
}

#endif  // __EMSCRIPTEN__

// Player > Game type and Start mode, Network > Local: saved, read back, defaults for old projects.
// client.json / server.json next to a built game: hand-edited, so missing, partial and broken files are fine.
static void testConnectionFiles() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "me_test_connection_files";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    ClientConnectionFile c;
    c.port = 7000;
    CHECK(!readClientConnectionFile(dir / kClientConnectionFile, c) && c.host == "127.0.0.1" && c.port == 7000);  // no file
    std::ofstream(dir / kClientConnectionFile) << "// my LAN server\n{\"server\": \"192.168.1.20:7800\"}";
    CHECK(readClientConnectionFile(dir / kClientConnectionFile, c) && c.host == "192.168.1.20" && c.port == 7800);
    std::ofstream(dir / kClientConnectionFile) << "{\"server\": \"game.example.com\"}";  // no port: keeps it
    CHECK(readClientConnectionFile(dir / kClientConnectionFile, c) && c.host == "game.example.com" && c.port == 7800);
    std::string error;
    std::ofstream(dir / kClientConnectionFile) << "{ broken";
    CHECK(!readClientConnectionFile(dir / kClientConnectionFile, c, &error) && !error.empty() && c.host == "game.example.com");
    ServerListenFile s;
    std::ofstream(dir / kServerListenFile) << serverListenJson({7900, ""}).dump();
    CHECK(readServerListenFile(dir / kServerListenFile, s) && s.port == 7900 && s.bind.empty());  // 0.0.0.0: every interface
    std::ofstream(dir / kServerListenFile) << "{\"port\": 99999, \"bind\": \"127.0.0.1\"}";
    CHECK(readServerListenFile(dir / kServerListenFile, s) && s.port == 7900 && s.bind == "127.0.0.1");  // a bad port is ignored
    CHECK(clientConnectionJson({"10.0.0.5", 7777})["server"] == "10.0.0.5:7777");
    // IPv6 addresses
    CHECK(clientConnectionJson({"2001:db8::5", 7777})["server"] == "[2001:db8::5]:7777");
    const auto parsed = [](const char* text) {
        std::string host = "before";
        uint16_t port = 1;
        parseHostPort(text, host, port);
        return host + " " + std::to_string(port);
    };
    CHECK(parsed("[2001:db8::5]:7800") == "2001:db8::5 7800" && parsed("[::1]") == "::1 1" && parsed("2001:db8::5") == "2001:db8::5 1");
    CHECK(parsed("play.example.com:7800") == "play.example.com 7800" && parsed("play.example.com") == "play.example.com 1" && parsed(":7800") == "before 7800");
    fs::remove_all(dir, ec);
}

static void testGameTypeSettings() {
    ProjectSettings old;
    old.fromJson(nlohmann::json{{"Player", {{"productName", "Old"}}}});
    CHECK(old.player.gameType == GameType::Multiplayer && old.player.startMode == StartMode::Auto);
    CHECK(!old.player.hasLocalServer() && old.player.hasDedicatedServer());

    ProjectSettings p;
    p.player.gameType = GameType::Both;
    p.player.startMode = StartMode::Menu;
    NetworkSettings n;
    n.local.tickRate = 50;
    n.local.interpolationTicks = 2.0f;
    n.local.snapshotBudgetBytes = 5000;
    p.set(n);
    const nlohmann::json saved = p.toJson();
    CHECK(saved["Player"]["gameType"] == "both" && saved["Player"]["startMode"] == "menu");
    ProjectSettings q;
    q.fromJson(saved);
    CHECK(q.player.gameType == GameType::Both && q.player.startMode == StartMode::Menu);
    // play mode follows the builds' start mode unless it has its own
    CHECK(!saved["Player"].contains("playStartMode") && q.player.playModeStart() == StartMode::Menu);
    q.player.playStartModeSet = true;
    q.player.playStartMode = StartMode::Auto;
    ProjectSettings r;
    r.fromJson(q.toJson());
    CHECK(r.player.startMode == StartMode::Menu && r.player.playModeStart() == StartMode::Auto);
    CHECK(q.player.hasLocalServer() && q.player.hasDedicatedServer());
    CHECK(q.get<NetworkSettings>().local.tickRate == 50 && q.get<NetworkSettings>().local.snapshotBudgetBytes == 5000);
    // an unknown value keeps the default
    ProjectSettings bad;
    bad.fromJson(nlohmann::json{{"Player", {{"gameType", "mmo"}, {"startMode", 3}}}});
    CHECK(bad.player.gameType == GameType::Multiplayer && bad.player.startMode == StartMode::Auto);

    // a local game: its own tick rate, interpolation in ticks, no snapshot budget; the network's stay as they were
    ProjectSettings d;
    const ServerSettings localServer = serverSettings(d, true);
    const ClientSettings localClient = clientSettings(d, true);
    CHECK(localServer.tickRate == 60 && localServer.snapshotBudgetBytes == 0);
    CHECK(std::abs(localClient.interpolationDelay - 0.025f) < 1e-4f);
    CHECK(localServer.maxClients == 33);  // host co-op: the host and 32 friends
    CHECK(serverSettings(d).tickRate == 20 && serverSettings(d).snapshotBudgetBytes == 1200);
    CHECK(std::abs(clientSettings(d).interpolationDelay - 0.1f) < 1e-4f);

    // host co-op in a singleplayer game (Player > Host co-op), the local server's loop (Network > Local game)
    CHECK(!d.player.hostCoop && !d.player.allowsHostCoop() && d.player.connectsOverNetwork());
    CHECK(d.get<NetworkSettings>().local.serverLoop == LocalServerLoop::Frame);
    ProjectSettings coop;
    coop.player.gameType = GameType::Singleplayer;
    CHECK(!coop.player.allowsHostCoop() && !coop.player.connectsOverNetwork());
    coop.player.hostCoop = true;
    NetworkSettings loop;
    loop.local.serverLoop = LocalServerLoop::AfterCommands;
    coop.set(loop);
    ProjectSettings coopRead;
    coopRead.fromJson(coop.toJson());
    CHECK(coopRead.player.hostCoop && coopRead.player.allowsHostCoop() && coopRead.player.connectsOverNetwork());
    CHECK(coop.toJson()["Network"]["local"]["serverLoop"] == "afterCommands");
    // the client's info line (name, FPS) is off in game builds unless the project turns it on
    CHECK(!coopRead.player.infoLineInBuilds);
    coop.player.infoLineInBuilds = true;
    coopRead.fromJson(coop.toJson());
    CHECK(coopRead.player.infoLineInBuilds);
    CHECK(coopRead.get<NetworkSettings>().local.serverLoop == LocalServerLoop::AfterCommands);
    // right after the commands: the player draws the newest tick (no interpolation); over the network nothing changes
    CHECK(clientSettings(coopRead, true).interpolationDelay == 0.0f && serverSettings(coopRead, true).lagCompensation.interpolationDelay == 0.0f);
    CHECK(std::abs(clientSettings(coopRead).interpolationDelay - 0.1f) < 1e-4f);
    NetworkSettings unknown;
    unknown.read(nlohmann::json{{"local", {{"serverLoop", "fibers"}}}});
    CHECK(unknown.local.serverLoop == LocalServerLoop::Frame);
    unknown.read(nlohmann::json{{"local", {{"serverLoop", "thread"}}}});
    CHECK(unknown.local.serverLoop == LocalServerLoop::Thread);
}

// The engine's limits are defaults: a project sets any number of friends, tick rate, world size, message size...
static void testLimitsAreSettings() {
    NetworkSettings n;
    CHECK(n.local.maxFriends == 32 && n.local.tickRate == 60);
    n.read(nlohmann::json{{"tickRate", 1000},
                          {"maxClients", 5000000},
                          {"interestRadius", 5000000.0},
                          {"snapshotBudgetBytes", 0},
                          {"local", {{"maxFriends", 500}, {"tickRate", 480}}},
                          {"security", {{"maxMessageKilobytes", 65536}, {"maxRewindMs", 5000}}}});
    CHECK(n.tickRate == 1000 && n.maxClients == 5000000 && n.interestRadius == 5000000.0f && n.snapshotBudgetBytes == 0);
    CHECK(n.local.maxFriends == 500 && n.local.tickRate == 480 && n.security.maxMessageKilobytes == 65536 && n.security.maxRewindMs == 5000.0f);
    ProjectSettings s;
    s.set(n);
    ProjectSettings read;
    read.fromJson(s.toJson());
    CHECK(serverSettings(read, true).maxClients == 501 && serverSettings(read, true).tickRate == 480);
    for (const uint32_t friends : {0u, UINT32_MAX}) {
        n.local.maxFriends = friends;
        s.set(n);
        CHECK(serverSettings(s, true).maxClients == UINT32_MAX);
    }

    // positions: ±16 km in 2 mm steps by default, a bigger or finer world when the project asks for one
    CHECK(PositionEncoding{}.bits() == 24);
    NetworkSettings world;
    world.positionRange = 1000000.0f;
    world.positionPrecision = 0.01f;
    s.set(world);
    const PositionEncoding far = positionEncoding(s);
    CHECK(far.range == 1000000.0f && far.bits() == 28);
    ComponentRegistry components;
    registerBuiltins(components, far);
    components.finalize();
    const ComponentDesc& transform = components.get(components.idOf(kTransformName));
    Transform there, back;
    there.position = {750000.0f, -120000.0f, 999999.0f};
    std::vector<uint8_t> bytes;
    {
        BitWriter w;
        proto::writeFields(w, transform, reinterpret_cast<const uint8_t*>(&there), ~0ull);
        bytes.assign(w.bytes().begin(), w.bytes().end());
    }
    BitReader r(bytes);
    CHECK(proto::readFields(r, transform, reinterpret_cast<uint8_t*>(&back), ~0ull));
    CHECK(std::sqrt(distanceSq(there.position, back.position)) < 0.2f);  // (floats have 6 cm steps out there)

    // entities may be sent as rarely as the game likes
    for (const uint32_t interval : {1u, 2u, 7u, 8u, 9u, 600u, 1000000u}) {
        BitWriter w;
        proto::writeSendInterval(w, interval);
        const std::vector<uint8_t> packed(w.bytes().begin(), w.bytes().end());
        BitReader reader(packed);
        CHECK(proto::readSendInterval(reader) == interval);
    }

    // a server at 500 Hz: every tick happens, the client follows
    demo::NativeDemoModule module({.npcCount = 5, .areaSize = 40.0f});
    PlaySettings ps;
    ps.clientCount = 1;
    ps.server.tickRate = 500;
    PlaySession session(module, ps);
    CHECK(session.start());
    for (int i = 0; i < 120; ++i) session.update(1.0f / 60.0f);
    CHECK(session.server().defaultInstance()->currentTick() >= 950 && session.client(0).world().entityCount() > 0);
}

// A game client with a local server (gameType singleplayer): GameSession runs a LocalServer in this
// process and its one client plays through the in-memory network, as the built game does.
static void testLocalServerGame() {
    demo::NativeDemoModule module({.npcCount = 40, .areaSize = 120.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();

    ProjectSettings project;
    project.player.gameType = GameType::Singleplayer;
    GameSession::Setup setup;
    setup.module = &module;
    setup.components = &components;
    setup.rpcs = &rpcs;
    setup.gameType = project.player.gameType;
    setup.localServer = serverSettings(project, true);
    setup.localClient = clientSettings(project, true);
    setup.remoteClient = clientSettings(project);
    setup.connectRemote = [](const std::string&, std::string* error) -> std::unique_ptr<ITransport> {
        if (error) *error = "no network in this test";
        return nullptr;
    };
    GameSession session(std::move(setup));
    CHECK(session.canStartLocal() && !session.canConnect());
    std::string error;
    CHECK(!session.connect("127.0.0.1:7777", &error) && !error.empty());  // singleplayer: nowhere to connect to

    // Start mode Auto: a local game on the default map at once.
    session.begin(StartMode::Auto, "127.0.0.1:7777");
    CHECK(session.mode() == SessionMode::Local);
    CHECK(session.localServer() && session.localServer()->running());
    CHECK(session.localServer()->server().settings().tickRate == 60);
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 60 * 3; ++i) session.update(dt);
    ClientHost* client = session.client();
    CHECK(client && client->connected());
    if (!client || !client->connected()) return;
    CHECK(client->account().accountId == "local");  // no me.auth: the local player
    CHECK(module.clientStats()[0].self != kInvalidEntity);  // the player got their character
    CHECK(client->owns(module.clientStats()[0].self));
    CHECK(client->tickRate() == 60);

    // Replication works as over the network: what the client knows matches the server.
    MapInstance& server = *session.localServer()->server().defaultInstance();
    size_t known = 0, mismatches = 0;
    server.world().forEachEntity([&](EntityId e) {
        if (!server.knows(client->id(), e)) return;
        ++known;
        if (!client->world().alive(e)) {
            ++mismatches;
            return;
        }
        const auto* sh = server.world().get<demo::Health>(e);
        const auto* ch = client->world().get<demo::Health>(e);
        if (sh && (!ch || ch->current != sh->current)) ++mismatches;
        const auto* st = server.world().get<Transform>(e);
        const auto* ct = client->world().get<Transform>(e);
        if (st && (!ct || std::sqrt(distanceSq(st->position, ct->position)) > 0.01f)) ++mismatches;
    });
    std::printf("  local game: client knows %zu entities, %zu mismatches\n", known, mismatches);
    CHECK(known > 5);
    CHECK(mismatches == 0);
    CHECK(server.stats().snapshotsTruncated == 0);  // no budget in a local game

    // Leave: the server stops, the client starts again offline (a menu) and stays there.
    session.leave();
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(session.mode() == SessionMode::None);
    CHECK(session.localServer() == nullptr);
    CHECK(session.client() && session.client()->phase() == ClientHost::Phase::Offline);

    // From the menu: the same client (its game code keeps running) goes into a new local game.
    ClientHost* menu = session.client();
    module.clientStats()[0] = {};
    CHECK(session.startLocal(LocalGame{}, &error));
    CHECK(!session.startLocal(LocalGame{.map = "NoSuchMap"}, &error));
    for (int i = 0; i < 60; ++i) session.update(dt);
    CHECK(session.client() == menu && menu->connected());
    CHECK(module.clientStats()[0].self != kInvalidEntity);

    // Ending (the program quits): the client first, then the server; nothing is left.
    session.end();
    CHECK(session.client() == nullptr && session.localServer() == nullptr && session.mode() == SessionMode::None);

    // Start mode Menu: offline until the game's code asks.
    GameSession::Setup again;
    again.module = &module;
    again.components = &components;
    again.rpcs = &rpcs;
    again.gameType = GameType::Singleplayer;
    again.localServer = serverSettings(project, true);
    again.localClient = clientSettings(project, true);
    GameSession menuSession(std::move(again));
    menuSession.begin(StartMode::Menu, {});
    for (int i = 0; i < 30; ++i) menuSession.update(dt);
    CHECK(menuSession.mode() == SessionMode::None && menuSession.localServer() == nullptr);
    CHECK(menuSession.client() && menuSession.client()->phase() == ClientHost::Phase::Offline);
    // what the game's code asks through ISessionControl (C#: Session.StartLocal) is carried out next frame
    CHECK(menuSession.startLocal(*menuSession.client(), LocalGame{}, &error));
    CHECK(menuSession.mode() == SessionMode::None);  // not yet: between frames
    for (int i = 0; i < 60; ++i) menuSession.update(dt);
    CHECK(menuSession.mode(*menuSession.client()) == SessionMode::Local && menuSession.client()->connected());
    CHECK(menuSession.localServer()->server().isLocal());
}

// Host co-op (Session.OpenToNetwork): the local server of a game client takes a second transport
// while it runs (ENet in the game; here a second in-memory network), a friend joins as a guest, and
// closing the game to the network (or leaving it) drops the friend while the host plays on.
static void testHostCoop() {
    demo::NativeDemoModule module({.npcCount = 40, .areaSize = 120.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();

    // What listenEnet would give: a server transport. It forwards to the friends' in-memory network.
    struct Forward final : ITransport {
        ITransport& to;
        explicit Forward(ITransport& t) : to(t) {}
        void send(ConnectionId c, Channel ch, std::span<const uint8_t> d) override { to.send(c, ch, d); }
        bool poll(NetEvent& out) override { return to.poll(out); }
        void disconnect(ConnectionId c) override { to.disconnect(c); }
        void update() override { to.update(); }
        void flush() override { to.flush(); }
        bool reach(TransportReach& out) const override {  // as if a rendezvous service had answered
            out.publicAddress = "203.0.113.5:7777";
            out.joinCode = "K7QM2X";
            return true;
        }
    };
    auto friends = std::make_unique<LoopbackNetwork>(7);
    int listens = 0;
    uint16_t askedPort = 1;

    ProjectSettings project;
    project.player.gameType = GameType::Both;
    GameSession::Setup setup;
    setup.module = &module;
    setup.components = &components;
    setup.rpcs = &rpcs;
    setup.gameType = GameType::Both;
    setup.localServer = serverSettings(project, true);
    setup.localClient = clientSettings(project, true);
    setup.remoteClient = clientSettings(project);
    setup.remoteSnapshotBudgetBytes = 200;  // small: the friend's snapshots are cut, the host's are not
    setup.listenRemote = [&](uint16_t port, std::string*) -> std::unique_ptr<ITransport> {
        ++listens;
        askedPort = port;
        return std::make_unique<Forward>(friends->server());
    };
    GameSession session(std::move(setup));
    std::string error;
    CHECK(!session.openToNetwork(0, &error) && !error.empty());  // not in a local game yet
    session.begin(StartMode::Menu, {});
    CHECK(session.startLocal(LocalGame{}, &error));
    CHECK(!session.openToNetwork(0, &error));  // requested, not started yet (next frame)
    const float dt = 1.0f / 60.0f;
    double time = 0.0;
    std::unique_ptr<ClientHost> guest;
    auto frame = [&] {
        time += dt;
        friends->setTime(time);
        session.update(dt);
        if (guest) guest->update(dt);
    };
    for (int i = 0; i < 120; ++i) frame();
    ClientHost* host = session.client();
    CHECK(host && host->connected() && host->account().accountId == "local");
    if (!host || !host->connected()) return;
    ServerHost& server = session.localServer()->server();
    MapInstance& instance = *server.defaultInstance();
    CHECK(instance.stats().snapshotsTruncated == 0);

    CHECK(session.openToNetwork(*host, 0, &error));  // C#: Session.OpenToNetwork()
    CHECK(session.openToNetworkActive() && listens == 1 && askedPort == 0);
    CHECK(session.openToNetwork(0, &error) && listens == 1);  // already open: nothing new
    TransportReach reach;
    CHECK(session.networkReach(*host, reach) && reach.joinCode == "K7QM2X" && reach.publicAddress == "203.0.113.5:7777");  // Session.JoinCode

    guest = std::make_unique<ClientHost>(friends->connect(), components, rpcs, clientSettings(project));
    for (int i = 0; i < 180; ++i) frame();
    CHECK(guest->connected());
    if (!guest->connected()) return;
    // a client without a guest id (no guestCredentials): a new account for this connection only
    CHECK(guest->account().accountId == "guest-" + std::to_string(guest->id()) && guest->account().provider == "guest");
    CHECK(host->account().accountId == "local");
    CHECK(server.clients().size() == 2 && session.localServer()->remoteConnections() == 1);
    CHECK(JoinedTransport::isRemote(server.connectionOfClient(guest->id())));
    CHECK(!JoinedTransport::isRemote(server.connectionOfClient(host->id())));
    CHECK(server.snapshotBudget(guest->id(), 0) == 200 && server.snapshotBudget(host->id(), 0) == 0);
    // C#: Net.IsLocal is about the server, Net.IsHost about the player
    CHECK(server.isLocal() && server.isHost(host->id()) && !server.isHost(guest->id()));
    CHECK(!server.isHost(kNoClient) && !server.isHost(999));
    // Session.RequestPause without an answer from the game's code: only the host pauses and resumes
    guest->requestPause(true);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(!server.paused() && !guest->serverPaused());
    host->requestPause(true);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(server.paused() && host->serverPaused() && guest->serverPaused());
    guest->requestPause(false);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(server.paused());
    host->requestPause(false);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(!server.paused() && !guest->serverPaused());
    // GlobalSystem.OnPauseRequested: the game's own rule wins, for friends and against the host
    struct PauseRule final : IProcessListener {
        ServerHost& server;
        int verdict = 1;
        std::vector<std::pair<ClientId, bool>> left;  // who left, and whether they were still known as the host
        explicit PauseRule(ServerHost& s) : server(s) {}
        int onPauseRequest(ClientId, bool) override { return verdict; }
        void onClientDisconnected(ClientId c) override { left.emplace_back(c, server.isHost(c)); }
    };
    auto rule = std::make_unique<PauseRule>(server);
    PauseRule& game = *rule;
    server.setProcessListener(std::move(rule));
    guest->requestPause(true);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(server.paused());
    game.verdict = 0;
    host->requestPause(false);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(server.paused());
    game.verdict = -1;
    host->requestPause(false);
    for (int i = 0; i < 30; ++i) frame();
    CHECK(!server.paused());
    size_t known = 0;
    instance.world().forEachEntity([&](EntityId e) { known += instance.knows(guest->id(), e) && guest->world().alive(e) ? 1 : 0; });
    std::printf("  host co-op: the guest knows %zu entities\n", known);
    CHECK(known > 5);
    CHECK(instance.stats().snapshotsTruncated > 0);  // only the guest has a budget
    CHECK(session.status().find("open to the network") != std::string::npos);

    // Closed to the network: the guest is dropped, the host plays on.
    session.closeToNetwork(*host);
    CHECK(!session.openToNetworkActive() && !session.networkReach(*host, reach));
    for (int i = 0; i < 30; ++i) frame();
    CHECK(server.clients().size() == 1 && host->connected());
    CHECK(guest->closed() || !guest->connected());
    CHECK(game.left.size() == 1 && !game.left[0].second);

    // Open again. A friend whose client keeps a guest id (the game client: guest-id.txt next to the prefs) gets
    // the same account every time they join, so a saved game or a rejoin finds their character again.
    CHECK(session.openToNetwork(0, &error) && listens == 2);
    const std::string friendId = "0123456789abcdef0123456789abcdef";
    auto guestWithId = [&](const std::string& id) {
        auto client = std::make_unique<ClientHost>(friends->connect(), components, rpcs, clientSettings(project));
        client->setCredentialSource(guestCredentials(id));
        return client;
    };
    CHECK(guestCredentials("short") == nullptr && !validGuestId("0123456789abcdef!") && validGuestId(friendId));
    const PlayerAccount friendAccount = guestPlayerAccount(0, friendId);  // a hash of the id, never the id itself
    CHECK(friendAccount.accountId.starts_with("guest:") && friendAccount.accountId.size() == 26);
    CHECK(friendAccount.accountId.find(friendId.substr(0, 8)) == std::string::npos);
    CHECK(guestPlayerAccount(5, friendId).accountId == friendAccount.accountId && guestPlayerAccount(5).accountId == "guest-5");
    guest = guestWithId(friendId);
    for (int i = 0; i < 180; ++i) frame();
    CHECK(guest->connected() && guest->account().accountId == guestPlayerAccount(0, friendId).accountId);
    const ClientId firstId = guest->id();
    // the same id from a second window at once: refused as a second login
    std::unique_ptr<ClientHost> twin = guestWithId(friendId);
    for (int i = 0; i < 120; ++i) {
        frame();
        twin->update(dt);
    }
    CHECK(!twin->connected() && twin->closed() && guest->connected());
    twin.reset();
    // leaves and comes back: a new connection, the same account
    guest.reset();
    for (int i = 0; i < 30; ++i) frame();
    guest = guestWithId(friendId);
    for (int i = 0; i < 180; ++i) frame();
    CHECK(guest->connected() && guest->id() != firstId && guest->account().accountId == guestPlayerAccount(0, friendId).accountId);
    CHECK(server.clients().size() == 2);

    // The host leaves the game: the server goes, the guest with it.
    session.leave();
    for (int i = 0; i < 30; ++i) frame();
    CHECK(session.localServer() == nullptr && session.mode() == SessionMode::None);
    CHECK(guest->closed() || !guest->connected());
    guest.reset();

    // A singleplayer game has no Session.Connect for friends: no host co-op either (first version).
    GameSession::Setup solo;
    solo.module = &module;
    solo.components = &components;
    solo.rpcs = &rpcs;
    solo.gameType = GameType::Singleplayer;
    solo.localServer = serverSettings(project, true);
    solo.localClient = clientSettings(project, true);
    solo.listenRemote = [&](uint16_t, std::string*) -> std::unique_ptr<ITransport> { return std::make_unique<Forward>(friends->server()); };
    solo.connectRemote = [](const std::string&, std::string*) -> std::unique_ptr<ITransport> { return nullptr; };
    GameSession::Setup soloCoop = solo;
    GameSession single(std::move(solo));
    CHECK(!single.canConnect() && !single.canOpenToNetwork());
    single.begin(StartMode::Auto, {});
    for (int i = 0; i < 30; ++i) single.update(dt);
    CHECK(single.mode() == SessionMode::Local);
    CHECK(!single.openToNetwork(0, &error) && error.find("Host co-op") != std::string::npos);
    single.end();

    // ...unless Player > Host co-op is on: friends may join it, and its players may join friends (Session.Connect).
    soloCoop.hostCoop = true;
    soloCoop.guestId = friendId;
    GameSession singleCoop(std::move(soloCoop));
    CHECK(singleCoop.canConnect() && singleCoop.canOpenToNetwork() && singleCoop.canStartLocal());
    singleCoop.begin(StartMode::Auto, {});
    for (int i = 0; i < 30; ++i) singleCoop.update(dt);
    CHECK(singleCoop.mode() == SessionMode::Local && singleCoop.client()->connected());
    CHECK(singleCoop.client()->account().accountId == "local");  // the host in memory: its guest id is not used there
    CHECK(singleCoop.openToNetwork(0, &error) && singleCoop.openToNetworkActive());
    CHECK(singleCoop.connect("friend.example:7777", &error));
    singleCoop.end();
    session.end();

    // The guest id a game client keeps: created once, then read back.
    const std::filesystem::path idFile = std::filesystem::temp_directory_path() / "me_engine_tests" / "guest-id.txt";
    std::filesystem::remove(idFile);
    const std::string created = loadOrCreateGuestId(idFile);
    CHECK(validGuestId(created) && std::filesystem::exists(idFile));
    CHECK(loadOrCreateGuestId(idFile) == created);
    CHECK(loadOrCreateGuestId({}) != created);  // no folder: a new one for this run
    std::filesystem::remove(idFile);
}

// The local server's loop (Network > Local game > Server loop). AfterCommands: in one frame the client sends its
// commands, the server ticks them and the client draws the result; Frame: the answer comes a frame later.
// Thread: the server ticks on a thread of its own while the client (and a friend over the network) play.
static void testLocalServerLoops() {
    const float dt = 1.0f / 60.0f;
    auto makeSetup = [](demo::NativeDemoModule& module, ComponentRegistry& components, RpcRegistry& rpcs, LocalServerLoop loop) {
        ProjectSettings project;
        project.player.gameType = GameType::Singleplayer;
        NetworkSettings network;
        network.local.serverLoop = loop;
        project.set(network);
        GameSession::Setup setup;
        setup.module = &module;
        setup.components = &components;
        setup.rpcs = &rpcs;
        setup.gameType = GameType::Singleplayer;
        setup.hostCoop = true;
        setup.serverLoop = loop;
        setup.localServer = serverSettings(project, true);
        setup.localClient = clientSettings(project, true);
        setup.remoteClient = clientSettings(project);
        return setup;
    };
    // The demo's bot sends an ability (an RPC) every second; the server answers with the damage dealt. Frames in
    // which an ability went out and its damage came back in the same frame, and the abilities sent.
    auto sameFrameAnswers = [&](LocalServerLoop loop, double& renderLag) {
        demo::NativeDemoModule module({.npcCount = 200, .areaSize = 60.0f});
        ComponentRegistry components;
        RpcRegistry rpcs;
        registerBuiltins(components);
        CHECK(module.registerTypes(components, rpcs));
        components.finalize();
        GameSession session(makeSetup(module, components, rpcs, loop));
        session.begin(StartMode::Auto, {});
        int same = 0, answered = 0;
        renderLag = 0.0;
        for (int i = 0; i < 60 * 6; ++i) {
            const demo::ClientStats before = module.clientStats().empty() ? demo::ClientStats{} : module.clientStats()[0];
            session.update(dt);
            if (module.clientStats().empty()) continue;
            const demo::ClientStats& after = module.clientStats()[0];
            if (after.abilitiesSent > before.abilitiesSent && after.damageEvents > before.damageEvents) ++same;
            answered += after.damageEvents > before.damageEvents ? 1 : 0;
            if (ClientHost* client = session.client(); client && client->connected())
                renderLag = std::max(renderLag, static_cast<double>(client->latestServerTick()) - client->renderTick());
        }
        CHECK(session.client() && session.client()->connected());
        std::printf("  server loop %s: %d answers, %d in the frame of the request, render lag up to %.2f ticks\n", localServerLoopName(loop),
                    answered, same, renderLag);
        CHECK(answered > 0);
        session.end();
        return same;
    };
    double frameLag = 0.0, afterLag = 0.0;
    CHECK(sameFrameAnswers(LocalServerLoop::Frame, frameLag) == 0);  // the server ticks before the client: a frame later
    CHECK(sameFrameAnswers(LocalServerLoop::AfterCommands, afterLag) > 0);
    CHECK(frameLag > 0.25 && afterLag == 0.0);  // AfterCommands draws the newest tick, Frame interpolates behind it

    {  // play mode of such a game ticks after the commands too
        demo::NativeDemoModule module({.npcCount = 200, .areaSize = 60.0f});
        ProjectSettings project;
        project.player.gameType = GameType::Singleplayer;
        NetworkSettings network;
        network.local.serverLoop = LocalServerLoop::AfterCommands;
        project.set(network);
        PlaySettings ps;
        ps.clientCount = 1;
        ps.gameType = GameType::Singleplayer;
        ps.localAccount = true;
        ps.server = serverSettings(project, true);
        ps.client = clientSettings(project, true);
        ps.ticksAfterCommands = true;
        PlaySession play(module, ps);
        CHECK(play.start());
        int same = 0;
        for (int i = 0; i < 60 * 4; ++i) {
            const demo::ClientStats before = module.clientStats().empty() ? demo::ClientStats{} : module.clientStats()[0];
            play.update(dt);
            if (module.clientStats().empty()) continue;
            const demo::ClientStats& after = module.clientStats()[0];
            if (after.abilitiesSent > before.abilitiesSent && after.damageEvents > before.damageEvents) ++same;
        }
        CHECK(play.client(0).connected() && same > 0);
    }

    if (!kThreads) return;  // the web build ticks in the frame instead
    // Thread: the server ticks by the clock, not by update(); the session's calls take its lock.
    demo::NativeDemoModule module({.npcCount = 40, .areaSize = 120.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();
    struct Forward final : ITransport {
        ITransport& to;
        explicit Forward(ITransport& t) : to(t) {}
        void send(ConnectionId c, Channel ch, std::span<const uint8_t> d) override { to.send(c, ch, d); }
        bool poll(NetEvent& out) override { return to.poll(out); }
        void disconnect(ConnectionId c) override { to.disconnect(c); }
    };
    LoopbackNetwork friends(3);  // used by this thread (the friend) and the server's thread (its transport)
    GameSession::Setup setup = makeSetup(module, components, rpcs, LocalServerLoop::Thread);
    setup.listenRemote = [&](uint16_t, std::string*) -> std::unique_ptr<ITransport> { return std::make_unique<Forward>(friends.server()); };
    GameSession session(std::move(setup));
    session.begin(StartMode::Auto, {});
    CHECK(session.localServer() && session.localServer()->threaded());
    std::unique_ptr<ClientHost> guest;
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    auto last = start;
    double friendTime = 0.0;
    uint64_t ticksBeforeOpen = 0;
    while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(2500)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        const auto now = std::chrono::steady_clock::now();
        const float frameDt = std::chrono::duration<float>(now - last).count();
        last = now;
        friendTime += frameDt;
        friends.setTime(friendTime);
        session.update(frameDt);
        if (guest) guest->update(frameDt);
        if (!guest && session.client() && session.client()->connected() && now - start > std::chrono::milliseconds(500)) {
            ticksBeforeOpen = session.localServer()->ticks();
            CHECK(session.openToNetwork(0, &error));
            guest = std::make_unique<ClientHost>(friends.connect(), components, rpcs, clientSettings(ProjectSettings{}));
            guest->setCredentialSource(guestCredentials("thread-test-guest-0001"));
        }
    }
    LocalServer* local = session.localServer();
    CHECK(local && local->threaded() && session.client()->connected());
    CHECK(local->update(dt) == 0);  // its own thread ticks it
    const uint64_t ticks = local->ticks();
    std::printf("  server loop thread: %llu ticks in 2.5 s (60 Hz)\n", static_cast<unsigned long long>(ticks));
    CHECK(ticks > 100 && ticks < 200 && ticksBeforeOpen > 0);
    CHECK(guest && guest->connected() && guest->account().accountId == guestPlayerAccount(0, "thread-test-guest-0001").accountId);
    CHECK(local->remoteConnections() == 1);
    {
        auto guard = local->lock();
        CHECK(local->server().clients().size() == 2);
    }
    session.closeToNetwork();
    session.leave();
    session.update(dt);
    CHECK(session.localServer() == nullptr && session.mode() == SessionMode::None);
    guest.reset();
    session.end();
}

// Session (C#) in play mode: test clients start as the built game would (Player > Start mode), the
// game's code takes them into the play server (StartLocal / Connect) and back offline (Leave).
static void testPlayModeSession() {
    demo::NativeDemoModule module({.npcCount = 10, .areaSize = 80.0f});
    const float dt = 1.0f / 60.0f;
    {
        PlaySettings ps;  // a multiplayer game, Start mode Auto: as before, everyone connects
        ps.clientCount = 1;
        PlaySession session(module, ps);
        CHECK(session.start());
        for (int i = 0; i < 30; ++i) session.update(dt);
        CHECK(session.client(0).connected());
        CHECK(session.mode(session.client(0)) == SessionMode::Remote);  // play mode stands in for the dedicated server
        CHECK(!session.server().isLocal());
        CHECK(!session.canStartLocal() && session.canConnect());
    }
    PlaySettings ps;
    ps.clientCount = 2;
    ps.gameType = GameType::Both;
    ps.startMode = StartMode::Menu;
    ps.localAccount = true;
    PlaySession session(module, ps);
    CHECK(session.start());
    setSessionControl(&session);
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(session.client(0).phase() == ClientHost::Phase::Offline && session.client(1).phase() == ClientHost::Phase::Offline);
    CHECK(sessionControl()->mode(session.client(0)) == SessionMode::None);

    std::string error;
    CHECK(sessionControl()->startLocal(session.client(0), LocalGame{}, &error));
    CHECK(!sessionControl()->startLocal(session.client(0), LocalGame{}, &error) && !error.empty());  // already in a game
    CHECK(!sessionControl()->startLocal(session.client(1), LocalGame{.map = "NoSuchMap"}, &error));
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(session.client(0).connected() && session.client(0).account().accountId == "local");
    CHECK(session.client(1).phase() == ClientHost::Phase::Offline);  // only the one that asked
    CHECK(session.server().isLocal());

    CHECK(sessionControl()->connect(session.client(1), "203.0.113.5:7777", &error));
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(session.client(1).connected() && session.clientMode(1) == SessionMode::Remote);
    CHECK(session.server().isLocal());  // it joined the local game of client 0, as a friend does (host co-op)
    CHECK(session.server().clients().size() == 2);
    CHECK(session.server().isHost(session.client(0).id()) && !session.server().isHost(session.client(1).id()));
    struct Leaving final : IProcessListener {
        ServerHost& server;
        int hostsLeft = 0;
        explicit Leaving(ServerHost& s) : server(s) {}
        void onClientDisconnected(ClientId c) override { hostsLeft += server.isHost(c) ? 1 : 0; }
    };
    auto listener = std::make_unique<Leaving>(session.server());
    Leaving& leaving = *listener;
    session.server().setProcessListener(std::move(listener));

    // Leave: that test client starts again offline, the play server keeps running
    sessionControl()->leave(session.client(0));
    CHECK(session.client(0).connected());  // not yet: between frames
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(session.clientCount() == 2);
    CHECK(session.client(0).phase() == ClientHost::Phase::Offline && session.clientMode(0) == SessionMode::None);
    CHECK(session.server().clients().size() == 1);
    CHECK(leaving.hostsLeft == 1);  // still the host while game code heard it left (Net.IsHost in OnPlayerDisconnected)
    CHECK(!session.server().isHost(session.client(1).id()));  // the friend does not inherit the game
    CHECK(session.client(1).connected());
    setSessionControl(nullptr);
}

// Who plays on one screen (me/runtime/LocalPlayers.h): parts of the screen, numbers, devices.
static void testLocalPlayers() {
    // the parts of any number of players cover the screen without overlap
    for (const SplitScreenLayout layout : {SplitScreenLayout::SideBySide, SplitScreenLayout::Stacked})
        for (size_t count = 1; count <= 23; ++count) {
            float area = 0.0f;
            bool inside = true, apart = true;
            std::vector<ScreenPart> parts;
            for (size_t i = 0; i < count; ++i) {
                const ScreenPart p = splitScreenPart(layout, i, count);
                area += p.width * p.height;
                inside = inside && !p.empty() && p.x >= 0 && p.y >= 0 && p.x + p.width < 1.0001f && p.y + p.height < 1.0001f;
                for (const ScreenPart& q : parts)
                    apart = apart && (p.x + 1e-4f > q.x + q.width || q.x + 1e-4f > p.x + p.width || p.y + 1e-4f > q.y + q.height || q.y + 1e-4f > p.y + p.height);
                parts.push_back(p);
            }
            CHECK(inside && apart && std::fabs(area - 1.0f) < 1e-3f);
        }
    CHECK(splitScreenPart(SplitScreenLayout::SideBySide, 0, 1).full());
    CHECK((splitScreenPart(SplitScreenLayout::SideBySide, 1, 2) == ScreenPart{0.5f, 0.0f, 0.5f, 1.0f}));
    CHECK((splitScreenPart(SplitScreenLayout::Stacked, 1, 2) == ScreenPart{0.0f, 0.5f, 1.0f, 0.5f}));
    CHECK((splitScreenPart(SplitScreenLayout::SideBySide, 2, 3) == ScreenPart{0.0f, 0.5f, 1.0f, 0.5f}));  // the third: a row of its own

    InputState devices;
    devices.clear();
    devices.viewWidth = 1000.0f;
    devices.viewHeight = 500.0f;
    devices.gamepads[0].connected = 1;
    devices.gamepads[1].connected = 1;
    devices.gamepads[1].axes[0] = 0.75f;
    LocalPlayers players;
    players.setDevices(&devices);
    players.beginFrame();
    CHECK(players.count() == 1 && players.inputOf(*players.find(0)) == &devices);  // alone: the devices themselves
    CHECK(players.view(0).full());

    // the second player gets the second gamepad; the first keeps the rest, with the keyboard and mouse
    LocalPlayer& second = players.add(LocalPlayer::kEveryGamepad, false);
    CHECK(second.number == 1 && second.gamepad == 1);
    devices.mouseX = 600.0f;
    devices.mouseY = 100.0f;
    devices.keys[10] = devices.pressed[10] = 1;
    devices.mouseButtons = devices.mousePressed = 1;
    players.beginFrame();
    InputState& a = *players.inputOf(*players.find(0));
    InputState& b = *players.inputOf(second);
    CHECK(&a != &devices && a.viewWidth == 500.0f && b.viewWidth == 500.0f && a.viewHeight == 500.0f);
    CHECK(a.gamepads[0].connected && !a.gamepads[1].connected && b.gamepads[0].connected && b.gamepads[0].axes[0] == 0.75f);
    CHECK(a.keys[10] && a.mouseButtons == 1 && a.mouseX == 600.0f);
    CHECK(!b.keys[10] && !b.pressed[10] && b.mouseButtons == 0 && b.mouseX < 0.0f);
    CHECK(a.lastDevice == kDeviceKeyboardMouse && b.lastDevice == kDeviceGamepad);

    // each player's code rumbles their own gamepad: the second one's is slot 0 for them, slot 1 of the window
    a.gamepads[0].rumble[kRumbleLow] = 0.5f;
    a.gamepads[1].rumble[kRumbleLow] = 0.9f;  // not theirs
    b.gamepads[0].rumble[kRumbleHigh] = 0.25f;
    players.endFrame();
    CHECK(devices.gamepads[0].rumble[kRumbleLow] == 0.5f && devices.gamepads[1].rumble[kRumbleLow] == 0.0f);
    CHECK(devices.gamepads[1].rumble[kRumbleHigh] == 0.25f);
    devices.endFrame();  // nobody asks again: they stop
    CHECK(devices.gamepads[0].rumble[kRumbleLow] == 0.0f && devices.gamepads[1].rumble[kRumbleHigh] == 0.0f);
    // the second player's gamepad is not what the first one plays with
    devices.usedDevice(kDeviceGamepad, 1);
    devices.keys[10] = devices.pressed[10] = 1;
    devices.mouseButtons = devices.mousePressed = 1;
    players.beginFrame();
    CHECK(a.lastDevice == kDeviceKeyboardMouse && b.lastDevice == kDeviceGamepad && b.lastGamepad == 0);
    devices.usedDevice(kDeviceGamepad, 0);
    players.beginFrame();
    CHECK(a.lastDevice == kDeviceGamepad && a.lastGamepad == 0);

    // the game's UI takes the held key and button: they stay gone until they go up, as with one player
    a.keys[10] = 0;
    a.mouseButtons = 0;
    a.cursorMode = kCursorLocked;
    b.cursorMode = kCursorConfined;  // no mouse of theirs: not their choice
    players.endFrame();
    CHECK(devices.cursorMode == kCursorLocked);
    devices.endFrame();
    players.beginFrame();
    CHECK(!a.keys[10] && a.mouseButtons == 0);
    players.endFrame();
    devices.keys[10] = 0;
    devices.mouseButtons = 0;
    players.beginFrame();
    players.endFrame();
    devices.keys[10] = devices.pressed[10] = 1;
    devices.mouseButtons = devices.mousePressed = 1;
    players.beginFrame();
    CHECK(a.keys[10] && a.mouseButtons == 1);
    players.endFrame();

    // a second person at the keyboard and mouse: the pointer is in their part
    second.keyboardAndMouse = true;
    players.beginFrame();
    CHECK(b.keys[10] && b.mouseX == 100.0f && b.mouseY == 100.0f);
    players.endFrame();

    // more players than gamepads, numbers that stay, a view of one's own, one who is not drawn
    LocalPlayer& third = players.add(LocalPlayer::kEveryGamepad, false);
    CHECK(third.number == 2 && third.gamepad == 0);  // the only free one
    CHECK(players.add(LocalPlayer::kEveryGamepad, false).gamepad == LocalPlayer::kNoGamepad);
    CHECK(players.count() == 4 && (players.view(3) == ScreenPart{0.5f, 0.5f, 0.5f, 0.5f}));
    CHECK(!players.remove(0) && players.remove(1) && !players.remove(1) && players.find(1) == nullptr && players.count() == 3);
    CHECK(players.view(1).empty());
    CHECK(players.add(LocalPlayer::kNoGamepad, false).number == 4);  // 1 is still leaving
    players.erase(1);
    CHECK(players.add(LocalPlayer::kNoGamepad, false).number == 1);
    for (int32_t n : {1, 3, 4}) {
        players.remove(n);
        players.erase(n);
    }
    players.find(2)->customView = true;
    players.find(2)->view = {0.75f, 0.75f, 0.25f, 0.25f};
    CHECK(players.view(0).full() && players.view(2).x == 0.75f);  // picture in picture
    players.find(2)->view = {};
    players.find(2)->view.width = 0.0f;
    CHECK(players.view(2).empty());

    // alone again: the devices directly, with what the first player's code asked for
    players.remove(2);
    players.erase(2);
    a.cursorMode = kCursorConfined;
    players.beginFrame();
    CHECK(players.inputOf(*players.find(0)) == &devices && devices.cursorMode == kCursorConfined);
}

// Several people on one screen (C#: LocalPlayers): each has a connection, an account and a world, in a local game and online.
static void testSplitScreenSession() {
    demo::NativeDemoModule module({.npcCount = 20, .areaSize = 80.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();
    ProjectSettings project;
    project.player.gameType = GameType::Both;
    project.player.hostCoop = true;

    // the friend's game this session joins later: a server of its own, whose guests are known by their id
    auto online = std::make_unique<LoopbackNetwork>(11);
    std::unique_ptr<GameSession> friendGame;
    struct Forward final : ITransport {
        ITransport& to;
        explicit Forward(ITransport& t) : to(t) {}
        void send(ConnectionId c, Channel ch, std::span<const uint8_t> d) override { to.send(c, ch, d); }
        bool poll(NetEvent& out) override { return to.poll(out); }
        void disconnect(ConnectionId c) override { to.disconnect(c); }
        void update() override { to.update(); }
        void flush() override { to.flush(); }
    };
    demo::NativeDemoModule friendModule({.npcCount = 20, .areaSize = 80.0f});
    ComponentRegistry friendComponents;
    RpcRegistry friendRpcs;
    registerBuiltins(friendComponents);
    CHECK(friendModule.registerTypes(friendComponents, friendRpcs));
    friendComponents.finalize();
    auto setupOf = [&](IGameModule& m, ComponentRegistry& c, RpcRegistry& r) {
        GameSession::Setup setup;
        setup.module = &m;
        setup.components = &c;
        setup.rpcs = &r;
        setup.gameType = GameType::Both;
        setup.localServer = serverSettings(project, true);
        setup.localClient = clientSettings(project, true);
        setup.remoteClient = clientSettings(project);
        setup.listenRemote = [&](uint16_t, std::string*) -> std::unique_ptr<ITransport> { return std::make_unique<Forward>(online->server()); };
        return setup;
    };
    friendGame = std::make_unique<GameSession>(setupOf(friendModule, friendComponents, friendRpcs));

    InputState devices;
    devices.clear();
    devices.viewWidth = 800.0f;
    devices.viewHeight = 600.0f;
    GameSession::Setup setup = setupOf(module, components, rpcs);
    setup.input = &devices;
    setup.reconnectDelay = 0.5f;
    setup.guestId = "0123456789abcdef0123456789abcdef";
    setup.guestIdOf = [](int32_t number) { return "fedcba9876543210fedcba987654321" + std::to_string(number); };
    int connections = 0;
    setup.connectRemote = [&](const std::string&, std::string*) {
        ++connections;
        return online->connect();
    };
    GameSession session(std::move(setup));
    const float dt = 1.0f / 60.0f;
    double time = 0.0;
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            time += dt;
            online->setTime(time);
            if (friendGame) friendGame->update(dt);
            session.update(dt);
        }
    };

    // in the menu only the first player has a client; the others wait for a game
    session.begin(StartMode::Menu, {});
    run(5);
    CHECK(session.addLocalPlayer() == 1);
    run(5);
    CHECK(session.localPlayers().count() == 2 && session.client(0) && !session.client(1));
    std::string error;
    CHECK(session.startLocal(LocalGame{}, &error));
    run(120);
    ClientHost* first = session.client(0);
    ClientHost* second = session.client(1);
    CHECK(first && second && first->connected() && second->connected());
    if (!first || !second || !second->connected()) return;
    CHECK(first->account().accountId == "local" && second->account().accountId == "local:2");
    CHECK(second->account().displayName == "Player 2" && first->id() != second->id());
    CHECK(&first->world() != &second->world() && second->world().entityCount() > 5);
    ServerHost& server = session.localServer()->server();
    CHECK(server.clients().size() == 2 && server.isHost(first->id()) && server.isHost(second->id()));  // both sit at the host
    CHECK(module.clientStats().size() >= 2 && module.clientStats()[1].self != kInvalidEntity && second->owns(module.clientStats()[1].self));
    CHECK(module.clientStats()[0].self != module.clientStats()[1].self);
    CHECK(session.localPlayerNumber(*second) == 1 && session.localPlayers(*second) == &session.localPlayers());
    CHECK(session.mode(*second) == SessionMode::Local);

    // a third joins during the game, the second leaves: the others play on, and the number is free for the next one
    CHECK(session.addLocalPlayer(*second, LocalPlayer::kNoGamepad, true, &error) == 2);
    run(60);
    CHECK(server.clients().size() == 3 && session.client(2) && session.client(2)->account().accountId == "local:3");
    session.leave(*second);  // C#: Session.Leave by a player other than the first
    CHECK(session.client(1) == second);  // between frames: their code is running now
    run(30);
    CHECK(session.mode() == SessionMode::Local && !session.client(1) && session.localPlayers().count() == 2 && server.clients().size() == 2);
    CHECK(first == session.client(0) && first->connected() && session.client(2)->connected());
    CHECK(!session.removeLocalPlayer(0));
    CHECK(session.addLocalPlayer() == 1);
    run(60);
    CHECK(session.client(1) && session.client(1)->account().accountId == "local:2");  // the same account again

    // Leave by the first: the game ends for all, who stay on the screen for the next game
    session.leave(*session.client(0));
    run(30);
    CHECK(session.mode() == SessionMode::None && session.client(0) && !session.client(1) && !session.client(2) && session.localPlayers().count() == 3);
    session.removeLocalPlayer(2);
    run(2);

    // online: a connection each, a guest account each, the same ones as last time
    friendGame->begin(StartMode::Menu, {});
    CHECK(friendGame->startLocal(LocalGame{}, &error));
    run(30);
    CHECK(friendGame->openToNetwork(0, &error));
    CHECK(session.connect("friend.example:7777", &error));
    run(180);
    CHECK(connections == 2);
    first = session.client(0);
    second = session.client(1);
    CHECK(first && second && first->connected() && second->connected());
    if (!first || !second || !second->connected()) return;
    CHECK(session.mode() == SessionMode::Remote && !session.localServer());
    ServerHost& host = friendGame->localServer()->server();
    CHECK(host.clients().size() == 3 && !host.isHost(first->id()) && !host.isHost(second->id()));
    CHECK(first->account().accountId == guestPlayerAccount(0, "0123456789abcdef0123456789abcdef").accountId);
    CHECK(second->account().accountId == guestPlayerAccount(0, "fedcba9876543210fedcba9876543211").accountId);

    // the server drops one of them: that one comes back without the other
    host.kick(second->id(), "test");
    run(10);
    CHECK(session.client(0) == first && first->connected() && !session.client(1));
    run(120);
    CHECK(session.client(0) == first && session.client(1) && session.client(1)->connected() && connections == 3 && host.clients().size() == 3);

    session.end();
    CHECK(!session.client(0) && !session.client(1));
    friendGame->end();
}

// The same in the editor's play mode: the people on a test client's screen are clients of the session next to it.
static void testSplitScreenPlayMode() {
    demo::NativeDemoModule module({.npcCount = 10, .areaSize = 80.0f});
    const float dt = 1.0f / 60.0f;
    PlaySettings ps;
    ps.clientCount = 2;
    ps.gameType = GameType::Both;
    ps.startMode = StartMode::Menu;
    ps.localAccount = true;
    PlaySession session(module, ps);
    CHECK(session.start());
    InputState devices;
    devices.clear();
    devices.viewWidth = 800.0f;
    devices.viewHeight = 600.0f;
    session.setScreenInput(0, &devices);
    std::string error;
    CHECK(session.addLocalPlayer(session.client(0), LocalPlayer::kNoGamepad, false, &error) == 1);
    for (int i = 0; i < 10; ++i) session.update(dt);
    CHECK(session.clientCount() == 2);  // in the menu: not yet
    CHECK(session.startLocal(session.client(0), LocalGame{}, &error));
    for (int i = 0; i < 60; ++i) session.update(dt);
    CHECK(session.clientCount() == 3 && session.screenOf(2) == 0 && session.screenOf(1) == 1);
    if (session.clientCount() != 3) return;
    CHECK((session.screenClients(2) == std::vector<int>{0, 2}) && (session.screenClients(1) == std::vector<int>{1}));
    ClientHost& second = session.client(2);
    CHECK(second.connected() && second.account().accountId == "local:2" && session.localPlayerNumber(second) == 1);
    CHECK(session.firstPlayerIndex(second) == 0 && session.localPlayerClient(session.client(0), 1) == &second);
    CHECK(session.server().isHost(second.id()) && session.clientMode(2) == SessionMode::Local);
    CHECK(session.screenPlayers(0).view(1).x == 0.5f && session.screenPlayers(1).count() == 1);

    // the other test client joins as a friend with someone on its screen
    CHECK(session.connect(session.client(1), "203.0.113.5:7777", &error));
    CHECK(session.addLocalPlayer(session.client(1), LocalPlayer::kNoGamepad, false, &error) == 1);
    for (int i = 0; i < 60; ++i) session.update(dt);
    CHECK(session.clientCount() == 4 && session.screenOf(3) == 1 && session.client(3).connected() && !session.server().isHost(session.client(3).id()));

    // one player leaves, then the first takes everyone on that screen back to the menu
    session.leave(session.client(3));
    for (int i = 0; i < 10; ++i) session.update(dt);
    CHECK(session.clientCount() == 3 && session.client(1).connected());
    session.leave(session.client(0));
    for (int i = 0; i < 10; ++i) session.update(dt);
    CHECK(session.clientCount() == 2 && session.clientMode(0) == SessionMode::None && session.client(1).connected());
    CHECK(session.screenPlayers(0).count() == 2);  // still there for the next game

    // "remove client": its screen goes with it
    CHECK(session.startLocal(session.client(0), LocalGame{}, &error));
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(session.clientCount() == 3);
    session.removeClient(0);
    CHECK(session.clientCount() == 1 && session.client(0).connected());
    for (int i = 0; i < 10; ++i) session.update(dt);
    CHECK(session.clientCount() == 1);
}

// Pause and time scale (Simulation.Paused / TimeScale, Session.RequestPause): a paused server does not
// tick, its clients' interpolation stops with it; a local game pauses when its player asks, a dedicated
// server refuses unless the game's code says yes.
static void testPauseAndTimeScale() {
    demo::NativeDemoModule module({.npcCount = 30, .areaSize = 100.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();
    ProjectSettings project;
    GameSession::Setup setup;
    setup.module = &module;
    setup.components = &components;
    setup.rpcs = &rpcs;
    setup.gameType = GameType::Singleplayer;
    setup.localServer = serverSettings(project, true);
    setup.localClient = clientSettings(project, true);
    GameSession session(std::move(setup));
    session.begin(StartMode::Auto, {});
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 120; ++i) session.update(dt);
    ClientHost* client = session.client();
    CHECK(client && client->connected());
    if (!client || !client->connected()) return;
    ServerHost& server = session.localServer()->server();
    MapInstance& instance = *server.defaultInstance();

    // An NPC that moves (the demo's NPCs wander): where it is on the server and what the client shows.
    EntityId npc = kInvalidEntity;
    instance.world().forEachEntity([&](EntityId e) {
        if (npc == kInvalidEntity && instance.world().get<demo::NpcBrain>(e) && client->world().alive(e)) npc = e;
    });
    CHECK(npc != kInvalidEntity);
    if (npc == kInvalidEntity) return;

    client->requestPause(true);
    for (int i = 0; i < 10; ++i) session.update(dt);
    CHECK(server.paused() && client->serverPaused());
    const Tick pausedAt = server.currentTick();
    const Vec3 serverPos = instance.world().get<Transform>(npc)->position;
    const double renderTick = client->renderTick();
    Transform shownBefore, shownAfter;
    CHECK(client->sampleTransform(npc, shownBefore));
    const double simulated = instance.simulationTime();
    for (int i = 0; i < 120; ++i) session.update(dt);  // two seconds of a paused game
    CHECK(server.currentTick() == pausedAt);
    CHECK(instance.simulationTime() == simulated);
    CHECK(distanceSq(instance.world().get<Transform>(npc)->position, serverPos) == 0.0f);
    CHECK(client->renderTick() == renderTick);  // the interpolation stands still with the server
    CHECK(client->sampleTransform(npc, shownAfter) && distanceSq(shownBefore.position, shownAfter.position) < 1e-8f);
    CHECK(client->connected());  // the connection lives on

    client->requestPause(false);
    for (int i = 0; i < 30; ++i) session.update(dt);
    CHECK(!server.paused() && !client->serverPaused());
    CHECK(server.currentTick() > pausedAt);
    CHECK(client->renderTick() > renderTick);

    // Time scale: the same ticks, half the simulated time.
    server.setTimeScale(0.5f);
    const double before = instance.simulationTime();
    const Tick ticksBefore = server.currentTick();
    for (int i = 0; i < 60; ++i) session.update(dt);
    const double expected = 0.5 * (server.currentTick() - ticksBefore) * server.tickInterval();
    CHECK(std::abs((instance.simulationTime() - before) - expected) < 1e-4);
    CHECK(client->serverTimeScale() == 0.5f);
    server.setTimeScale(1.0f);
    session.end();

    // A dedicated server (play mode of a multiplayer game): the player's request is refused...
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession play(module, ps);
    CHECK(play.start());
    for (int i = 0; i < 30; ++i) play.update(dt);
    play.client(0).requestPause(true);
    for (int i = 0; i < 10; ++i) play.update(dt);
    CHECK(!play.server().paused() && !play.client(0).serverPaused());
    // ...but the server's own code may pause it, and the client hears it
    play.server().setPaused(true);
    for (int i = 0; i < 10; ++i) play.update(dt);
    CHECK(play.client(0).serverPaused());
}

// ---------------------------------------------------------------- saved games

namespace {
struct Counter {
    int32_t value = 0;
    int32_t cache = 0;  // [Transient]: not in saved games
};
struct Scratch {  // [Transient] component: not in saved games at all
    int32_t x = 0;
};
// A tiny game: every player gets a character with a Counter, a new map gets five NPCs (not a loaded one:
// they are in the save), every tick counts up.
class SaveModule final : public IGameModule {
public:
    const char* name() const override { return "save-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        FieldDesc cache = ME_FIELD(Counter, cache, Int, None);
        cache.flags = kFieldTransient;
        c.add<Counter>("T.Counter", {ME_FIELD(Counter, value, Int, Reliable), cache});
        c.add<Scratch>("T.Scratch", {ME_FIELD(Scratch, x, Int, None)});
        c.setTransient("T.Scratch");
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, SaveModule& m) : s_(s), m_(m) {}
        void onStart() override {
            if (s_.restored()) return;  // SaveGames.Loaded: the NPCs are in the save
            for (int i = 0; i < 5; ++i) {
                const EntityId e = s_.world().create();
                s_.world().add<Transform>(e)->position = Vec3{static_cast<float>(i), 0, 0};
                s_.world().add<Counter>(e)->value = 100 * i;
            }
        }
        void onClientConnected(ClientId c) override {
            ++m_.connected;
            const EntityId e = s_.world().create();
            s_.world().add<Transform>(e);
            s_.world().add<Counter>(e);
            s_.world().add<Scratch>(e)->x = 7;
            s_.world().setOwner(e, c);
            s_.setViewer(c, e);
        }
        void onPlayerEntered(ClientId, EntityId e) override {
            ++m_.arrived;
            m_.arrivedWith = e;
        }
        void onTick(float) override {
            s_.world().forEachEntity([&](EntityId e) {
                if (auto* counter = s_.world().get<Counter>(e)) {
                    ++counter->value;
                    counter->cache = 42;
                }
            });
        }

    private:
        MapInstance& s_;
        SaveModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    int connected = 0, arrived = 0;
    EntityId arrivedWith = kInvalidEntity;
};

// entity -> Counter.value of a world
std::map<EntityId, int32_t> counters(World& w) {
    std::map<EntityId, int32_t> out;
    w.forEachEntity([&](EntityId e) {
        if (auto* c = w.get<Counter>(e)) out[e] = c->value;
    });
    return out;
}
}  // namespace

// Saved games: a local game in a slot is saved when the player leaves and continued from it (ids, owners,
// fields, the player's character back), [Transient] is left out, requests of game code (SaveAsync /
// LoadAsync) work while the game runs, a damaged file loads its .bak, another version loads by field names.
static void testSaveGames() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "me_engine_tests_saves";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    setSaveGameFolder(folder);
    CHECK(isValidSlotName("slot 1") && isValidSlotName("auto-save_2") && !isValidSlotName("../x") && !isValidSlotName("") &&
          !isValidSlotName(" a"));

    SaveModule module;
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();
    ProjectSettings project;
    auto makeSession = [&] {
        GameSession::Setup setup;
        setup.module = &module;
        setup.components = &components;
        setup.rpcs = &rpcs;
        setup.gameType = GameType::Singleplayer;
        setup.localServer = serverSettings(project, true);
        setup.localClient = clientSettings(project, true);
        return std::make_unique<GameSession>(std::move(setup));
    };
    const float dt = 1.0f / 60.0f;

    // a new game in slot1 (nothing saved there yet)
    auto session = makeSession();
    session->begin(StartMode::Menu, {});
    CHECK(session->startLocal(LocalGame{.save = "slot1"}));
    for (int i = 0; i < 90; ++i) session->update(dt);
    CHECK(session->client() && session->client()->connected());
    CHECK(module.connected == 1 && module.arrived == 0);
    MapInstance* instance = session->localServer()->server().defaultInstance();
    CHECK(instance && !instance->restored());
    if (!instance || !session->client()->connected()) return;
    const ClientId firstId = session->client()->id();
    const EntityId hero = instance->viewerOf(firstId);
    CHECK(hero != kInvalidEntity && instance->world().owner(hero) == firstId);

    // Leave: saved into slot1 first (the player is still there), then the server stops
    session->leave();
    session->update(dt);  // (applied at the start of the frame: nothing ticked after the save)
    CHECK(saveGameExists("slot1"));
    nlohmann::json header, state;
    CHECK(readSaveGame("slot1", &header, &state, nullptr));
    CHECK(header.value("format", std::string()) == "mesave" && header.value("slot", std::string()) == "slot1");
    CHECK(header.value("map", std::string()) == "Main" && header.value("date", std::string()).size() == 20);
    std::map<EntityId, int32_t> saved;
    for (const auto& e : state["instances"][0]["world"]["entities"]) {
        const auto& comps = e["components"];
        CHECK(!comps.contains("T.Scratch"));  // [Transient] component: not saved
        if (comps.contains("T.Counter")) {
            CHECK(!comps["T.Counter"].contains("cache"));  // [Transient] field: not saved
            saved[e["id"].get<EntityId>()] = comps["T.Counter"]["value"].get<int32_t>();
        }
    }
    CHECK(saved.size() == 6);  // five NPCs and the player's character
    CHECK(saved.count(hero) == 1);

    // Continue: the same slot is loaded (NPCs not spawned again, ids and values as saved)
    CHECK(session->startLocal(LocalGame{.save = "slot1"}));
    session->update(0.0f);  // applied, no tick yet
    instance = session->localServer() ? session->localServer()->server().defaultInstance() : nullptr;
    CHECK(instance && instance->restored());
    if (!instance) return;
    CHECK(counters(instance->world()) == saved);
    bool cacheReset = true, scratchGone = true;
    instance->world().forEachEntity([&](EntityId e) {
        if (auto* c = instance->world().get<Counter>(e)) cacheReset &= c->cache == 0;
        scratchGone &= instance->world().get<Scratch>(e) == nullptr;
    });
    CHECK(cacheReset && scratchGone);
    for (int i = 0; i < 60; ++i) session->update(dt);
    ClientHost* client = session->client();
    CHECK(client && client->connected());
    if (!client || !client->connected()) return;
    // the player got their character back (OnPlayerArrived, not OnPlayerConnected), owned by the new id
    CHECK(module.connected == 1 && module.arrived == 1 && module.arrivedWith == hero);
    CHECK(instance->viewerOf(client->id()) == hero && instance->world().owner(hero) == client->id());
    CHECK(client->world().alive(hero) && client->owns(hero));

    // Requests of game code while the game runs: save into slot2, change the world, load slot2 back.
    ServerHost& server = session->localServer()->server();
    const uint64_t saving = server.requestSave("slot2", nlohmann::json{{"title", "Chapter 2"}});
    CHECK(saving != 0 && server.requestSave("../bad", {}) == 0);
    std::string error;
    int status = 0;
    for (int i = 0; i < 600 && status == 0; ++i) {
        session->update(dt);
        status = server.requestStatus(saving, &error);
        if (status == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(status == 1);
    const std::map<EntityId, int32_t> atSave = [&] {
        nlohmann::json h, s;
        readSaveGame("slot2", &h, &s, nullptr);
        std::map<EntityId, int32_t> out;
        for (const auto& e : s["instances"][0]["world"]["entities"])
            if (e["components"].contains("T.Counter")) out[e["id"].get<EntityId>()] = e["components"]["T.Counter"]["value"].get<int32_t>();
        return out;
    }();
    const EntityId extra = instance->world().create();  // something the save does not have
    instance->world().add<Counter>(extra)->value = -1;
    const uint64_t loading = server.requestLoad("slot2");
    status = 0;
    for (int i = 0; i < 600 && status == 0; ++i) {
        // (no ticks: the comparison below is with the saved values)
        server.tick();  // between ticks the read file is applied
        status = server.requestStatus(loading, &error);
        if (status == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(status == 1);
    instance = server.defaultInstance();
    CHECK(instance && instance->restored());
    if (!instance) return;
    // the load replaced the instance; the ticks above (before it was applied) do not count: compare what was loaded
    std::map<EntityId, int32_t> loaded = counters(instance->world());
    CHECK(loaded.count(extra) == 0 || extra == hero);
    CHECK(loaded.size() == atSave.size());
    for (int i = 0; i < 60; ++i) session->update(dt);
    CHECK(session->client() && session->client()->connected());
    CHECK(instance->viewerOf(session->client()->id()) == hero);  // moved back to their saved place

    // the list: newest first, with titles; both of this version
    const auto list = listSaveGames();
    CHECK(list.size() == 2);
    bool titled = false;
    for (const auto& info : list) {
        CHECK(info.sameVersion);
        titled |= info.slot == "slot2" && info.title == "Chapter 2";
    }
    CHECK(titled);
    session->end();  // saves slot1 again (the session's slot)

    // a damaged file: its previous version (.bak) is loaded
    {
        std::ofstream broken(saveGamePath("slot1"), std::ios::binary | std::ios::trunc);
        broken << "{\"format\":\"mesave\"}\nnot json";
    }
    CHECK(readSaveGame("slot1", &header, &state, &error));

    // another version of the game: unknown components and fields are skipped with warnings
    nlohmann::json other = state;
    other["instances"][0]["world"]["entities"][0]["components"]["T.Gone"] = nlohmann::json{{"a", 1}};
    other["instances"][0]["world"]["entities"][0]["components"]["T.Counter"]["renamed"] = 5;
    auto session2 = makeSession();
    session2->begin(StartMode::Menu, {});
    CHECK(session2->startLocal(LocalGame{}));
    session2->update(0.0f);
    std::vector<std::string> warnings;
    CHECK(session2->localServer()->server().restoreState(other, &warnings));
    CHECK(!warnings.empty());
    CHECK(session2->localServer()->server().defaultInstance() && session2->localServer()->server().defaultInstance()->restored());
    session2->end();

    CHECK(deleteSaveGame("slot1") && !saveGameExists("slot1"));
    std::filesystem::remove_all(folder, ec);
    setSaveGameFolder({});
}

static void testNativeDemoGameplay() {
    demo::NativeDemoModule module({.npcCount = 400, .areaSize = 400.0f});
    PlaySettings ps;
    ps.clientCount = 2;
    ps.network = {.latencyMs = 60, .jitterMs = 10, .lossPercent = 5};
    PlaySession session(module, ps);
    CHECK(session.start());
    for (int i = 0; i < 60 * 30; ++i) session.update(1.0f / 60.0f);
    for (int i = 0; i < 2; ++i) {
        auto& st = module.clientStats()[i];
        std::printf("  demo client %d: %zu entities, %u attacks, %u damage events, %u health updates, %u gold\n", i,
                    st.knownEntities, st.abilitiesSent, st.damageEvents, st.healthUpdates, st.gold);
        CHECK(st.self != kInvalidEntity);
        CHECK(st.abilitiesSent > 5);
        CHECK(st.damageEvents > 0);
        CHECK(st.healthUpdates > 0);
    }
    Transform t;
    CHECK(session.client(0).sampleTransform(module.clientStats()[0].self, t));
}

#ifndef __EMSCRIPTEN__
// The same game over real UDP sockets (ENet on localhost): what the game server and client use.
static void testEnetGameplay() {
    demo::NativeDemoModule module({.npcCount = 60, .areaSize = 100.0f});
    ComponentRegistry components;
    RpcRegistry rpcs;
    registerBuiltins(components);
    CHECK(module.registerTypes(components, rpcs));
    components.finalize();

    std::string error;
    EnetServerSettings net{.port = 47391, .maxClients = 8, .bindAddress = "127.0.0.1"};
    auto serverTransport = listenEnet(net, &error);
    CHECK(serverTransport != nullptr);
    if (!serverTransport) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    ServerHost server(*serverTransport, components, rpcs);
    MapInstance& main = server.createInstance("Main");
    main.setListener(module.createServerListener(main));
    main.start();

    std::vector<std::unique_ptr<ClientHost>> clients;
    for (int i = 0; i < 2; ++i) {
        auto t = connectEnet("127.0.0.1", net.port, &error);
        CHECK(t != nullptr);
        if (!t) return;
        clients.push_back(std::make_unique<ClientHost>(std::move(t), components, rpcs));
        clients.back()->setListener(module.createClientListener(*clients.back(), i));
    }
    // ~4 seconds of real time: 20 Hz server, 60 Hz clients.
    const float dt = 1.0f / 60.0f;
    for (int frame = 0; frame < 240; ++frame) {
        if (frame % 3 == 0) server.tick();
        for (auto& c : clients) c->update(dt);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    CHECK(server.clients().size() == 2);
    for (int i = 0; i < 2; ++i) {
        CHECK(clients[i]->connected());
        auto& st = module.clientStats()[i];
        std::printf("  udp client %d: player %u, sees %zu entities, %u attacks\n", i, clients[i]->id(), clients[i]->world().entityCount(),
                    st.abilitiesSent);
        CHECK(clients[i]->world().entityCount() > 5);
        CHECK(st.self != kInvalidEntity);
    }
    // A second server cannot take the same port.
    CHECK(listenEnet(net, &error) == nullptr);
    clients.clear();  // disconnect: the server notices
    for (int i = 0; i < 30; ++i) {
        server.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(server.clients().empty());
}


// ---------------------------------------------------------------- assets & scenes

#endif  // __EMSCRIPTEN__

static void testScenesAndAssets() {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "me_test_project";
    fs::remove_all(root);
    fs::create_directories(root / "Assets" / "Models");
    {
        std::ofstream(root / "Assets" / "Models" / "rock.obj") << "v 0 0 0\n";
        std::ofstream(root / "Assets" / "notes.txt") << "hi";
    }

    // Asset ids are created once and survive a rescan and a rename.
    AssetDatabase db;
    CHECK(db.open(root));
    const AssetInfo* rock = db.findByPath(root / "Assets" / "Models" / "rock.obj");
    CHECK(rock && rock->type == AssetType::Model);
    AssetId rockId = rock ? rock->id : 0;
    CHECK(fs::exists(root / "Assets" / "Models" / "rock.obj.meta"));
    db.refresh();
    CHECK(db.findByPath(root / "Assets" / "Models" / "rock.obj")->id == rockId);
    CHECK(db.move(root / "Assets" / "Models" / "rock.obj", root / "Assets" / "Models" / "boulder.obj"));
    CHECK(db.find(rockId) && db.find(rockId)->path.filename() == "boulder.obj");

    // Defaults: a freshly added Transform has scale 1, not 0.
    ComponentRegistry reg;
    registerBuiltins(reg);
    struct Stats {
        int32_t hp = 50;
        float speed = 2.5f;
        uint64_t loot = 0;
        char title[16] = {};
    };
    reg.add<Stats>("T.Stats", {ME_FIELD(Stats, hp, Int, Reliable), ME_FIELD(Stats, speed, Float, Unreliable),
                               ME_FIELD(Stats, loot, Asset, Reliable), ME_FIELD(Stats, title, String, Reliable)});
    reg.finalize();
    World world(reg);
    EntityId e = world.create();
    auto* t = world.add<Transform>(e);
    CHECK(t->scale.x == 1.0f && t->scale.y == 1.0f);
    t->position = {1, 2, 3};
    t->rotation = quatFromYawPitchRoll(0.0f, 0.5f);
    auto* st = world.add<Stats>(e);
    CHECK(st->hp == 50 && st->speed == 2.5f);
    st->hp = 7;
    st->loot = rockId;
    std::strcpy(st->title, "zażółć");
    std::strcpy(world.add<Name>(e)->text, "Goblin");

    // Round trip through JSON (by names), including a field that no longer exists.
    nlohmann::json saved = scene::saveWorld(world);
    saved["entities"][0]["components"]["T.Stats"]["removedField"] = 1;
    saved["entities"][0]["components"]["T.Gone"] = nlohmann::json::object();
    World loaded(reg);
    std::vector<EntityId> created;
    std::vector<std::string> warnings;
    CHECK(scene::loadWorld(loaded, saved, &created, &warnings));
    CHECK(created.size() == 1);
    CHECK(warnings.size() == 2);
    if (!created.empty()) {
        auto* lt = loaded.get<Transform>(created[0]);
        auto* ls = loaded.get<Stats>(created[0]);
        CHECK(lt && lt->position.y == 2.0f && angleBetween(lt->rotation, quatFromYawPitchRoll(0.0f, 0.5f)) < 1e-5f && lt->scale.z == 1.0f);
        CHECK(ls && ls->hp == 7 && ls->loot == rockId && std::string(ls->title) == "zażółć");
        CHECK(loaded.get<Name>(created[0]) && std::string(loaded.get<Name>(created[0])->text) == "Goblin");
    }

    // Stable ids (editor undo / scene files): stored ids are kept, entities without one get free ids.
    {
        World a(reg);
        EntityId e7 = 7, e3 = 3;
        a.createWithId(e7);
        a.createWithId(e3);
        std::strcpy(a.add<Name>(e7)->text, "seven");
        nlohmann::json withIds = scene::saveWorld(a, true);
        withIds["entities"].push_back(nlohmann::json{{"components", {{"MultiEngine.Name", {{"text", "new"}}}}}});
        World b(reg);
        std::vector<EntityId> made;
        CHECK(scene::loadWorld(b, withIds, &made, nullptr, true));
        CHECK(made.size() == 3 && b.alive(3) && b.alive(7) && std::string(b.get<Name>(7)->text) == "seven");
        CHECK(made.size() == 3 && made[2] != 3 && made[2] != 7);
        World c(reg);
        made.clear();
        CHECK(scene::loadWorld(c, withIds, &made));  // ids ignored
        CHECK(made.size() == 3 && made[0] == 1 && made[1] == 2);
    }

    // Prefabs: instantiate at a position.
    nlohmann::json prefab = {{"version", 1}, {"entities", nlohmann::json::array({scene::saveEntity(world, e)})}};
    CHECK(scene::writeJson(root / "Assets" / "Goblin.prefab", prefab));
    db.refresh();
    const AssetInfo* goblin = db.findByPath(root / "Assets" / "Goblin.prefab");
    CHECK(goblin && goblin->type == AssetType::Prefab);
    if (goblin) {
        EntityId g = scene::instantiatePrefab(loaded, db, goblin->id, {10, 0, -4}, quatFromYawPitchRoll(1.0f));
        CHECK(g != kInvalidEntity && loaded.get<Transform>(g)->position.x == 10.0f && loaded.get<Stats>(g)->hp == 7);
        // spawns are told to the observer (the editor's Play mode records them for the shader warm-up of their map)
        static std::vector<std::pair<const World*, AssetId>> spawns;
        spawns.clear();
        scene::setPrefabSpawnObserver([](const World& w, AssetId p) { spawns.emplace_back(&w, p); });
        scene::instantiatePrefab(loaded, db, goblin->id, {0, 0, 0}, Quat{});
        scene::setPrefabSpawnObserver(nullptr);
        scene::instantiatePrefab(loaded, db, goblin->id, {0, 0, 0}, Quat{});  // nobody told
        CHECK(spawns.size() == 1 && spawns[0].first == &loaded && spawns[0].second == goblin->id);
        // what a spawned prefab needs: the assets it refers to (the warm-up asks for materials and effects)
        const std::vector<AssetId> refs = prefabAssetReferences({goblin->id, rockId}, db, {AssetType::Model, AssetType::Prefab});
        CHECK(refs.size() == 2 && std::count(refs.begin(), refs.end(), rockId) == 1 && std::count(refs.begin(), refs.end(), goblin->id) == 1);
        CHECK(prefabAssetReferences({rockId}, db, {AssetType::Model}).empty());  // not a prefab: nothing followed
    }

    // Mesh files.
    MeshData cube = makeCubeMesh(), back;
    CHECK(writeMesh(db.importedPath(rockId, ".mesh"), cube));
    CHECK(readMesh(db.importedPath(rockId, ".mesh"), back));
    CHECK(back.vertices.size() == 24 && back.indices.size() == 36 && back.boundsMax.y == 1.0f);

    // Asset ids and strings replicate like any other field.
    {
        LoopbackNetwork net;
        RpcRegistry rpcs;
        ServerHost server(net.server(), reg, rpcs);
        MapInstance& main = server.createInstance("Main");
        CHECK(mapOfWorld(main.world()) == "Main" && mapOfWorld(loaded).empty());  // which map a spawn went to
        ClientHost client(net.connect(), reg, rpcs);
        EntityId se = main.world().create();
        auto* s = main.world().add<Stats>(se);
        s->loot = 0x1234567890abcdefull;
        std::strcpy(s->title, "Łucznik");
        double time = 0;
        for (int i = 0; i < 30; ++i) {
            time += 0.05;
            net.setTime(time);
            server.tick();
            client.update(0.05f);
        }
        auto* cs = client.world().get<Stats>(se);
        CHECK(cs && cs->loot == 0x1234567890abcdefull && std::string(cs->title) == "Łucznik");
    }
    fs::remove_all(root);
}


// ---------------------------------------------------------------- physics (Jolt)

static EntityId addBox(World& w, Vec3 position, Vec3 size, BodyMotion motion, bool body) {
    EntityId e = w.create();
    w.add<Transform>(e)->position = position;
    auto* c = w.add<Collider>(e);
    *c = Collider{};
    c->size = size;
    c->center = {0, size.y * 0.5f, 0};
    if (body) {
        auto* rb = w.add<RigidBody>(e);
        *rb = RigidBody{};
        rb->motion = static_cast<uint32_t>(motion);
    }
    return e;
}

void testColliderShapes();  // collider_tests.cpp
void testColliderParts();
void testColliderPartsOnClients();

static void testPhysicsWorld() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server);

    EntityId ground = addBox(world, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);  // top at y = 0
    EntityId crate = addBox(world, {0, 5, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    EntityId wall = addBox(world, {0, 0, 5}, {10, 3, 1}, BodyMotion::Static, false);  // z = 4.5 .. 5.5
    physics.sync(world, 1.0f / 20);
    CHECK(physics.bodyCount() == 3);

    // a dynamic box falls and comes to rest on the ground
    for (int i = 0; i < 60; ++i) {
        physics.sync(world, 1.0f / 20);
        physics.step(world, 1.0f / 20);
    }
    const Transform* ct = world.get<Transform>(crate);
    CHECK(std::abs(ct->position.y) < 0.05f);
    CHECK(std::abs(ct->position.x) < 0.05f && std::abs(ct->position.z) < 0.05f);

    // game code throws it: velocity written into the component is picked up
    world.get<RigidBody>(crate)->velocity = {0, 8, 0};
    physics.sync(world, 1.0f / 20);
    physics.step(world, 1.0f / 20);
    CHECK(world.get<Transform>(crate)->position.y > 0.2f);

    // raycast down hits the ground (or the crate when aimed at it)
    RaycastHit hit;
    CHECK(physics.raycast({-10, 10, -10}, {0, -1, 0}, 50, hit) && hit.entity == ground && std::abs(hit.point.y) < 0.01f &&
          hit.normal.y > 0.99f);
    CHECK(!physics.raycast({-10, 10, -10}, {0, 1, 0}, 50, hit));
    CHECK(physics.raycast({-3, 0.5f, 0}, {0, 0, 1}, 50, hit) && hit.entity == wall && std::abs(hit.point.z - 4.5f) < 0.01f);

    // a character: falls onto the ground, walks into the wall and stops there, jumps
    EntityId hero = world.create();
    world.add<Transform>(hero)->position = {-3, 2, 0};  // next to the crate
    auto* cc = world.add<CharacterController>(hero);
    *cc = CharacterController{};
    physics.sync(world, 1.0f / 20);
    CHECK(physics.hasCharacter(hero));
    CharacterState s;
    for (int i = 0; i < 90; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
    CHECK(s.grounded && std::abs(s.position.y) < 0.05f);
    for (int i = 0; i < 180; ++i) s = physics.moveCharacter(hero, *cc, {0, 1, false}, kCommandDt);  // 3 s towards +Z
    CHECK(s.position.z > 3.5f && s.position.z < 4.5f - cc->radius + 0.05f);  // blocked by the wall
    // faces where it walks: the engine's forward (-sin yaw, 0, -cos yaw) points to +Z
    CHECK(std::abs(-std::sin(s.yaw)) < 0.01f && -std::cos(s.yaw) > 0.99f);
    s = physics.moveCharacter(hero, *cc, {1, 0, false}, kCommandDt);  // a step towards +X
    CHECK(-std::sin(s.yaw) > 0.99f && std::abs(-std::cos(s.yaw)) < 0.01f);
    // a facing given with the intent wins over the walking direction (strafing): walks to -X, faces -Z (yaw 0)
    {
        MoveIntent strafe{-1, 0, false};
        strafe.hasFacing = true;
        strafe.facing = 0.0f;
        s = physics.moveCharacter(hero, *cc, strafe, kCommandDt);
        CHECK(std::abs(s.yaw) < 1e-4f);
        // the facing survives the network: quantized to 16 bits, back within 0.01 rad, -pi and pi the same
        for (float yaw : {0.0f, 1.0f, -2.5f, 3.1f, -3.14159f})
            CHECK(std::abs(std::remainder(proto::yawValue(proto::quantizeYaw(yaw)) - yaw, 6.2831853f)) < 0.01f);
    }
    s = physics.moveCharacter(hero, *cc, {0, 0, true}, kCommandDt);
    float peak = s.position.y;
    for (int i = 0; i < 30; ++i) peak = std::max(peak, physics.moveCharacter(hero, *cc, {}, kCommandDt).position.y);
    CHECK(peak > 1.0f);  // v^2 / 2g = 36 / 19.6 ~ 1.8 m
    for (int i = 0; i < 120; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
    CHECK(s.grounded && std::abs(s.position.y) < 0.05f);

    // removing the component removes the body
    world.remove(reg.idOf(kColliderName), wall);
    physics.sync(world, 1.0f / 20);
    CHECK(physics.bodyCount() == 2);
}

// Joints (Joint: Jolt constraints): a hinged door with limits and a motor, a slider, a pendulum on a distance
// joint, welds that break (JointBroken), joined bodies that do not collide, a body made again keeps its joint,
// clients simulate none, and prefabs point Joint.connected to the entities they create.
static void testPhysicsJoints() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    const float dt = 1.0f / 30;
    const float pi = 3.14159265f;
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server);
    std::vector<JointBroken> broken;
    auto tick = [&] {
        physics.sync(world, dt);
        physics.step(world, dt);
        world.events().endFrame();
    };
    auto joined = [&](EntityId e, Joint joint) {
        *world.add<Joint>(e) = joint;
        return world.get<Joint>(e);
    };
    // where a point given in an entity's space (scaled) is now
    auto worldPoint = [&](EntityId e, Vec3 local) {
        const Transform* t = world.get<Transform>(e);
        return t->position + rotate(normalize(t->rotation), local);
    };
    auto near = [](Vec3 a, Vec3 b, float eps) { return std::sqrt(distanceSq(a, b)) < eps; };

    addBox(world, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);

    // ---- a door (1 m wide, 2 m tall) hinged to the world at its left edge, opening up to 90 degrees one way
    const EntityId door = addBox(world, {0, 0.5f, 0}, {1, 2, 0.1f}, BodyMotion::Dynamic, true);
    Joint hinge;
    hinge.type = static_cast<uint32_t>(JointKind::Hinge);
    hinge.anchor = {-0.5f, 1, 0};
    hinge.axis = {0, 1, 0};
    hinge.limits = 1;
    hinge.limitMin = -pi / 2;
    hinge.limitMax = 0;
    hinge.motor = static_cast<uint32_t>(JointMotor::Velocity);
    hinge.motorTarget = -2.0f;  // rad/s: opens
    joined(door, hinge);
    tick();
    CHECK(physics.jointCount() == 1);
    const Vec3 pivot = worldPoint(door, {-0.5f, 1, 0});
    for (int i = 0; i < 60; ++i) tick();
    {
        const Joint* j = world.get<Joint>(door);
        CHECK(j->position < -1.4f && j->position > -pi / 2 - 0.05f);  // stopped by the limit
        CHECK(near(worldPoint(door, {-0.5f, 1, 0}), pivot, 0.02f));     // turned around the hinge, did not fall
    }
    // a position motor takes it to an angle; changing the target in the component is enough
    world.get<Joint>(door)->motor = static_cast<uint32_t>(JointMotor::Position);
    world.get<Joint>(door)->motorTarget = -0.5f;
    for (int i = 0; i < 90; ++i) tick();
    CHECK(std::abs(world.get<Joint>(door)->position + 0.5f) < 0.05f);

    // the door's collider is edited: the body is made again and joined where it first was, same zero angle
    world.get<Collider>(door)->size = {1, 2, 0.12f};
    for (int i = 0; i < 30; ++i) tick();
    CHECK(physics.jointCount() == 1);
    CHECK(std::abs(world.get<Joint>(door)->position + 0.5f) < 0.05f);
    CHECK(near(worldPoint(door, {-0.5f, 1, 0}), pivot, 0.02f));

    // ---- a drawer on a slider along +X, 0..2 m, driven at 1 m/s: it does not fall and stops at the limit
    const EntityId drawer = addBox(world, {10, 1, 0}, {0.5f, 0.3f, 0.5f}, BodyMotion::Dynamic, true);
    Joint slide;
    slide.type = static_cast<uint32_t>(JointKind::Slider);
    slide.axis = {1, 0, 0};
    slide.limits = 1;
    slide.limitMin = 0;
    slide.limitMax = 2;
    slide.motor = static_cast<uint32_t>(JointMotor::Velocity);
    slide.motorTarget = 1.0f;
    joined(drawer, slide);
    for (int i = 0; i < 120; ++i) tick();
    {
        const Transform* t = world.get<Transform>(drawer);
        CHECK(std::abs(t->position.x - 12) < 0.05f && std::abs(t->position.y - 1) < 0.02f && std::abs(t->position.z) < 0.02f);
        CHECK(std::abs(world.get<Joint>(drawer)->position - 2) < 0.05f);
    }

    // ---- a pendulum: a ball on a 3 m rope from a point in the world swings down and keeps its length
    const EntityId ball = world.create();
    world.add<Transform>(ball)->position = {23, 10, 0};
    *world.add<Collider>(ball) = Collider{};
    world.get<Collider>(ball)->shape = static_cast<uint32_t>(ColliderShape::Sphere);
    world.get<Collider>(ball)->radius = 0.25f;
    world.get<Collider>(ball)->center = {};
    *world.add<RigidBody>(ball) = RigidBody{};
    Joint rope;
    rope.type = static_cast<uint32_t>(JointKind::Distance);
    rope.connectedAnchor = {20, 10, 0};  // world space: no connected body
    joined(ball, rope);
    float lowest = 10.0f;
    for (int i = 0; i < 40; ++i) {
        tick();
        const Vec3 p = world.get<Transform>(ball)->position;
        lowest = std::min(lowest, p.y);
        CHECK(std::abs(std::sqrt(distanceSq(p, {20, 10, 0})) - 3.0f) < 0.05f);
    }
    CHECK(lowest < 7.5f);  // it swung down (the bottom is at y = 7)
    CHECK(std::abs(world.get<Joint>(ball)->position - 3.0f) < 0.05f);

    // ---- welds: a 10 kg crate (98 N of weight) welded to the world holds with 500 N, breaks with 50 N
    world.events().subscribe<JointBroken>([&broken](const JointBroken& e) { broken.push_back(e); }, "test");
    auto weldedCrate = [&](Vec3 at, float breakForce) {
        const EntityId e = addBox(world, at, {1, 1, 1}, BodyMotion::Dynamic, true);
        world.get<RigidBody>(e)->mass = 10;
        Joint weld;
        weld.type = static_cast<uint32_t>(JointKind::Fixed);
        weld.breakForce = breakForce;
        joined(e, weld);
        return e;
    };
    const EntityId strong = weldedCrate({30, 3, 0}, 500);
    const EntityId weak = weldedCrate({33, 3, 0}, 50);
    for (int i = 0; i < 30; ++i) tick();
    CHECK(std::abs(world.get<Transform>(strong)->position.y - 3) < 0.02f && !world.get<Joint>(strong)->broken);
    CHECK(world.get<Joint>(weak)->broken == 1 && world.get<Transform>(weak)->position.y < 2.5f);  // fell once it broke
    CHECK(broken.size() == 1 && broken[0].entity == weak && broken[0].connected == kInvalidEntity);
    // joined again by game code: from where it lies now
    world.get<Joint>(weak)->broken = 0;
    world.get<Joint>(weak)->breakForce = 0;
    const float restY = world.get<Transform>(weak)->position.y;
    for (int i = 0; i < 10; ++i) tick();
    CHECK(!world.get<Joint>(weak)->broken && std::abs(world.get<Transform>(weak)->position.y - restY) < 0.02f);

    // ---- two weightless boxes in the same place, joined at a point: they do not push each other apart...
    auto overlapping = [&](float x, bool collide) {
        const EntityId a = addBox(world, {x, 5, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
        const EntityId b = addBox(world, {x + 0.2f, 5, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
        world.get<RigidBody>(a)->gravityScale = world.get<RigidBody>(b)->gravityScale = 0;
        Joint ball;
        ball.type = static_cast<uint32_t>(JointKind::Point);
        ball.connected = b;
        ball.anchor = {0.1f, 0.5f, 0};
        ball.collideConnected = collide ? 1u : 0u;
        joined(a, ball);
        return std::pair{a, b};
    };
    const auto [calmA, calmB] = overlapping(40, false);
    const auto [pushA, pushB] = overlapping(45, true);  // ...unless told to collide
    for (int i = 0; i < 20; ++i) tick();
    CHECK(near(world.get<Transform>(calmA)->position, {40, 5, 0}, 0.01f) && near(world.get<Transform>(calmB)->position, {40.2f, 5, 0}, 0.01f));
    CHECK(!near(world.get<Transform>(pushA)->position, {45, 5, 0}, 0.05f));
    const size_t joints = physics.jointCount();
    CHECK(joints == 7);  // door, drawer, rope, both welds, both point joints

    // the connected body goes away: the joint waits, nothing crashes; removing the component removes it
    world.destroy(calmB);
    tick();
    CHECK(physics.jointCount() == joints - 1);
    world.remove(reg.idOf(kJointName), door);
    tick();
    CHECK(physics.jointCount() == joints - 2);

    // ---- clients simulate no joints
    World clientWorld(reg);
    JoltPhysicsWorld client(PhysicsWorld::Role::Client);
    const EntityId proxy = addBox(clientWorld, {0, 0.5f, 0}, {1, 2, 0.1f}, BodyMotion::Dynamic, true);
    *clientWorld.add<Joint>(proxy) = hinge;
    client.sync(clientWorld, dt);
    CHECK(client.jointCount() == 0);

    // ---- a prefab of two parts: Joint.connected points to the part created with it
    World source(reg);
    const EntityId frame = addBox(source, {0, 0, 0}, {1, 1, 1}, BodyMotion::Static, false);
    const EntityId leaf = addBox(source, {1, 0, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    *source.add<Joint>(leaf) = Joint{};
    source.get<Joint>(leaf)->connected = frame;
    const nlohmann::json prefab{{"entities", nlohmann::json::array({scene::saveEntity(source, leaf, true), scene::saveEntity(source, frame, true)})}};
    World target(reg);
    for (int i = 0; i < 5; ++i) target.create();  // other ids than in the source
    const std::vector<EntityId> created = scene::loadPrefabEntities(target, prefab);
    CHECK(created.size() == 2 && created[0] != leaf && target.get<Joint>(created[0]) && target.get<Joint>(created[0])->connected == created[1]);
}

// More joints: cone limits of a ragdoll limb (swing towards `normal` and across it), a six-degrees-of-freedom
// joint with locked, limited and free axes, gears turning with their hinges (and going with them), a pulley,
// and several joints on one body (Joint.body), also through a prefab.
static void testPhysicsJointsMore() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    const float dt = 1.0f / 30;
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server);
    auto tick = [&] {
        physics.sync(world, dt);
        physics.step(world, dt);
        world.events().endFrame();
    };
    auto joined = [&](EntityId e, Joint joint) {
        *world.add<Joint>(e) = joint;
        return world.get<Joint>(e);
    };
    auto near = [](Vec3 a, Vec3 b, float eps) { return std::sqrt(distanceSq(a, b)) < eps; };
    addBox(world, {0, -1, 0}, {200, 1, 200}, BodyMotion::Static, false);

    // ---- a ragdoll limb (1 m bone) hanging from a shoulder in the world on a cone joint: the bone may swing
    // 0.3 rad towards X (`normal`) and 1.0 rad towards Z; pushed hard each way, it stops at its limit
    auto limb = [&](float x) {
        const EntityId e = addBox(world, {x, 4, 0}, {0.2f, 1, 0.2f}, BodyMotion::Dynamic, true);
        world.get<RigidBody>(e)->gravityScale = 0;
        Joint cone;
        cone.type = static_cast<uint32_t>(JointKind::Cone);
        cone.anchor = {0, 1, 0};  // the top of the bone
        cone.axis = {0, -1, 0};   // along the bone
        cone.normal = {1, 0, 0};
        cone.coneAngle = 0.3f;
        cone.coneAngle2 = 1.0f;
        joined(e, cone);
        return e;
    };
    const EntityId towardsX = limb(0), towardsZ = limb(3);
    tick();
    physics.addImpulse(towardsX, {20, 0, 0});
    physics.addImpulse(towardsZ, {0, 0, 20});
    float swingX = 0, swingZ = 0;
    auto swing = [&](EntityId e) {
        const Vec3 bone = rotate(normalize(world.get<Transform>(e)->rotation), Vec3{0, -1, 0});
        return std::acos(std::clamp(-bone.y, -1.0f, 1.0f));
    };
    for (int i = 0; i < 40; ++i) {
        tick();
        swingX = std::max(swingX, swing(towardsX));
        swingZ = std::max(swingZ, swing(towardsZ));
    }
    CHECK(swingX > 0.25f && swingX < 0.36f);
    CHECK(swingZ > 0.9f && swingZ < 1.07f);
    CHECK(near(world.get<Transform>(towardsX)->position + rotate(normalize(world.get<Transform>(towardsX)->rotation), Vec3{0, 1, 0}), {0, 5, 0}, 0.03f));

    // ---- six degrees of freedom: a crate may only drop 2 m along its Y axis (`normal`), nothing else
    const EntityId crate = addBox(world, {10, 5, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    Joint six;
    six.type = static_cast<uint32_t>(JointKind::SixDof);
    six.axis = {1, 0, 0};
    six.normal = {0, 1, 0};
    six.linearMin = {0, -2, 0};
    joined(crate, six);
    physics.addImpulse(crate, {5, 0, 5});
    for (int i = 0; i < 60; ++i) tick();
    {
        const Transform* t = world.get<Transform>(crate);
        CHECK(near(t->position, {10, 3, 0}, 0.03f));
        CHECK(std::abs(normalize(t->rotation).w) > 0.999f);
    }
    // freeing that axis lets it fall to the ground (the limits change in place)
    world.get<Joint>(crate)->freeAxes = 1u << 1;
    for (int i = 0; i < 60; ++i) tick();
    CHECK(std::abs(world.get<Transform>(crate)->position.y) < 0.05f && std::abs(world.get<Transform>(crate)->position.x - 10) < 0.03f);

    // ---- gears: two wheels on hinges (axles along Z), A driven at 1 rad/s; a gear on an entity of its own
    // (body = A, a second joint on A) makes B turn twice as far the other way
    auto wheel = [&](float x) {
        const EntityId e = addBox(world, {x, 5, 0}, {1, 1, 0.2f}, BodyMotion::Dynamic, true);
        Joint axle;
        axle.type = static_cast<uint32_t>(JointKind::Hinge);
        axle.anchor = {0, 0.5f, 0};
        axle.axis = {0, 0, 1};
        joined(e, axle);
        return e;
    };
    const EntityId wheelA = wheel(20), wheelB = wheel(23);
    world.get<Joint>(wheelA)->motor = static_cast<uint32_t>(JointMotor::Velocity);
    world.get<Joint>(wheelA)->motorTarget = 1.0f;
    const EntityId gearLink = world.create();
    Joint gear;
    gear.type = static_cast<uint32_t>(JointKind::Gear);
    gear.body = wheelA;
    gear.connected = wheelB;
    gear.ratio = 2.0f;
    joined(gearLink, gear);
    const size_t before = physics.jointCount();
    for (int i = 0; i < 15; ++i) tick();
    CHECK(physics.jointCount() == before + 3);  // two axles and the gear
    {
        const float a = world.get<Joint>(wheelA)->position, b = world.get<Joint>(wheelB)->position;
        CHECK(a > 0.3f && std::abs(b + 2.0f * a) < 0.05f);
    }
    // the gear needs both hinges: taking A's axle away takes the gear with it (and nothing crashes)
    world.remove(reg.idOf(kJointName), wheelA);
    tick();
    CHECK(physics.jointCount() == before + 1);
    *world.add<Joint>(wheelA) = world.get<Joint>(wheelB) ? *world.get<Joint>(wheelB) : Joint{};
    for (int i = 0; i < 3; ++i) tick();
    CHECK(physics.jointCount() == before + 3);  // the gear came back with the axle
    // a belt (a negative ratio): the same way, and steady
    {
        const EntityId a = addBox(world, {20, 5, -5}, {1, 1, 0.2f}, BodyMotion::Dynamic, true), b = addBox(world, {23, 5, -5}, {1, 1, 0.2f}, BodyMotion::Dynamic, true);
        Joint axle = *world.get<Joint>(wheelB);
        joined(b, axle);
        axle.motor = static_cast<uint32_t>(JointMotor::Velocity);
        axle.motorTarget = 1.0f;
        joined(a, axle);
        Joint belt = gear;
        belt.body = a;
        belt.connected = b;
        belt.ratio = -1.5f;
        joined(world.create(), belt);
        for (int i = 0; i < 30; ++i) tick();
        const float turned = world.get<Joint>(a)->position;
        CHECK(turned > 0.85f && turned < 1.05f && std::abs(world.get<Joint>(b)->position - 1.5f * turned) < 0.05f);
    }
    {
        // a frame that has the axle of one wheel (its hinge measures the frame): the wheels still turn opposite ways
        const EntityId frame = addBox(world, {20, 8, 5}, {0.2f, 0.2f, 0.2f}, BodyMotion::Kinematic, true);
        const EntityId driven = addBox(world, {20, 5, 5}, {1, 1, 0.2f}, BodyMotion::Dynamic, true), other = addBox(world, {23, 5, 5}, {1, 1, 0.2f}, BodyMotion::Dynamic, true);
        Joint axle;
        axle.type = static_cast<uint32_t>(JointKind::Hinge);
        axle.anchor = {0, 0.5f, 0};
        axle.axis = {0, 0, 1};
        axle.motor = static_cast<uint32_t>(JointMotor::Velocity);
        axle.motorTarget = 1.0f;
        joined(driven, axle);
        axle.motor = 0;
        axle.anchor = {3, -2.5f, 0};
        axle.connected = other;
        joined(frame, axle);
        Joint mesh = gear;
        mesh.body = driven;
        mesh.connected = other;
        joined(world.create(), mesh);
        for (int i = 0; i < 30; ++i) tick();
        const float turned = world.get<Joint>(driven)->position;
        CHECK(turned > 0.85f && turned < 1.05f && std::abs(world.get<Joint>(frame)->position - 2.0f * turned) < 0.05f);  // (the frame's view: reversed)
    }

    // ---- a rack and pinion: the slider's position is `ratio` times the hinge's angle, over several turns, whichever body the
    // joint is on, and also when the frame has the joints (they then measure the frame, the other way round)
    for (const int variant : {0, 1, 2}) {
        const float z = 10.0f + 5.0f * static_cast<float>(variant);
        const EntityId pinion = addBox(world, {20, 5, z}, {0.4f, 0.4f, 0.2f}, BodyMotion::Dynamic, true);
        const EntityId rack = addBox(world, {20, 4.5f, z}, {3, 0.1f, 0.2f}, BodyMotion::Dynamic, true);
        const EntityId frame = addBox(world, {20, 8, z}, {0.2f, 0.2f, 0.2f}, BodyMotion::Kinematic, true);
        Joint axle, rail;
        axle.type = static_cast<uint32_t>(JointKind::Hinge);
        axle.axis = {0, 0, 1};
        axle.motor = static_cast<uint32_t>(JointMotor::Velocity);
        axle.motorTarget = 4.0f;
        rail.type = static_cast<uint32_t>(JointKind::Slider);
        rail.axis = {1, 0, 0};
        const bool byFrame = variant == 2;
        const EntityId turns = byFrame ? world.create() : pinion, slides = byFrame ? world.create() : rack;
        if (byFrame) {
            axle.body = rail.body = frame;
            axle.connected = pinion;
            axle.anchor = {0, -2.8f, 0};
            rail.connected = rack;
        } else {
            axle.anchor = {0, 0.2f, 0};
        }
        joined(turns, axle);
        joined(slides, rail);
        Joint teeth;
        teeth.type = static_cast<uint32_t>(JointKind::RackAndPinion);
        teeth.body = variant == 1 ? rack : pinion;
        teeth.connected = variant == 1 ? pinion : rack;
        teeth.ratio = 0.2f;
        const EntityId link = world.create();
        const size_t count = physics.jointCount();
        joined(link, teeth);
        for (int i = 0; i < 90; ++i) tick();
        CHECK(physics.jointCount() == count + 3);
        const float moved = world.get<Transform>(rack)->position.x - 20.0f;
        std::printf("  rack and pinion %d: %.3f m after 3 s at 4 rad/s * 0.2 m, slider at %.3f\n", variant, moved, world.get<Joint>(slides)->position);
        CHECK(std::abs(std::abs(moved) - 2.4f) < 0.1f);  // almost two turns
        CHECK(std::abs(world.get<Joint>(slides)->position - 2.4f) < 0.1f);
        CHECK(std::abs(std::remainder(world.get<Joint>(slides)->position / 0.2f - world.get<Joint>(turns)->position, 6.2831853f)) < 0.05f);
        if (variant == 0) {
            // the rack drives the pinion too; the slider's limit stops both; a push that strips the teeth breaks the joint
            world.get<Joint>(turns)->motor = 0;
            const float angle = world.get<Joint>(turns)->position;
            world.get<Joint>(slides)->limits = 1;
            world.get<Joint>(slides)->limitMax = 2.6f;
            for (int i = 0; i < 20; ++i) {
                physics.addImpulse(rack, {5, 0, 0});
                tick();
            }
            CHECK(std::abs(world.get<Joint>(slides)->position - 2.6f) < 0.05f);
            CHECK(std::abs(std::remainder(world.get<Joint>(turns)->position - angle, 6.2831853f)) > 0.3f);
            world.get<Joint>(link)->breakForce = 50.0f;
            world.get<Joint>(turns)->motor = static_cast<uint32_t>(JointMotor::Velocity);
            for (int i = 0; i < 10; ++i) tick();
            CHECK(world.get<Joint>(link)->broken == 1);
            world.get<Joint>(link)->broken = 0;
            world.get<Joint>(link)->breakForce = 0;
            tick();
            CHECK(physics.jointCount() == count + 3);
            world.remove(reg.idOf(kJointName), slides);  // no rail: no rack
            tick();
            CHECK(physics.jointCount() == count + 1);
        }
    }

    // ---- a pulley: 10 kg and 20 kg on one rope over two fixed points; the heavier one goes down, the rope
    // keeps its length (2.5 m + 2.5 m)
    const EntityId light = addBox(world, {30, 5, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, true);
    const EntityId heavy = addBox(world, {34, 5, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, true);
    world.get<RigidBody>(light)->mass = 10;
    world.get<RigidBody>(heavy)->mass = 20;
    Joint rope;
    rope.type = static_cast<uint32_t>(JointKind::Pulley);
    rope.connected = heavy;
    rope.anchor = {0, 0.5f, 0};
    rope.connectedAnchor = {0, 0.5f, 0};
    rope.pulleyPoint = {30, 8, 0};
    rope.connectedPulleyPoint = {34, 8, 0};
    joined(light, rope);
    for (int i = 0; i < 20; ++i) tick();
    {
        const float up = world.get<Transform>(light)->position.y, down = world.get<Transform>(heavy)->position.y;
        CHECK(up > 5.2f && down < 4.8f);
        CHECK(std::abs((8 - (up + 0.5f)) + (8 - (down + 0.5f)) - 5.0f) < 0.05f);
        CHECK(std::abs(world.get<Joint>(light)->position - 5.0f) < 0.05f);
    }

    // ---- several joints on one body: a plank hung from two ropes, one at each end, stays level
    const EntityId plank = addBox(world, {40, 5, 0}, {2, 0.1f, 0.5f}, BodyMotion::Dynamic, true);
    for (float side : {-1.0f, 1.0f}) {
        Joint hang;
        hang.type = static_cast<uint32_t>(JointKind::Distance);
        hang.body = plank;
        hang.anchor = {side, 0.1f, 0};
        hang.connectedAnchor = {40 + side, 7, 0};
        joined(world.create(), hang);
    }
    for (int i = 0; i < 30; ++i) tick();
    CHECK(near(world.get<Transform>(plank)->position, {40, 5, 0}, 0.03f) && std::abs(normalize(world.get<Transform>(plank)->rotation).w) > 0.999f);

    // ---- a prefab: Joint.body points to the part created with it
    World source(reg);
    const EntityId part = addBox(source, {0, 0, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    const EntityId holder = source.create();
    *source.add<Joint>(holder) = Joint{};
    source.get<Joint>(holder)->body = part;
    const nlohmann::json prefab{{"entities", nlohmann::json::array({scene::saveEntity(source, holder, true), scene::saveEntity(source, part, true)})}};
    World target(reg);
    for (int i = 0; i < 5; ++i) target.create();
    const std::vector<EntityId> created = scene::loadPrefabEntities(target, prefab);
    CHECK(created.size() == 2 && target.get<Joint>(created[0]) && target.get<Joint>(created[0])->body == created[1]);
}

// Motors of cones and six degrees of freedom: a limb raised against gravity and back after a push, a weak motor that
// gives way, turning at a velocity, a body held in the air by a six-degrees-of-freedom motor, the start pose given by a
// reference, and Collider.ignore (bodies, a character and queries).
static void testPhysicsJointMotors() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    const float dt = 1.0f / 30;
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server);
    auto run = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) {
            physics.sync(world, dt);
            physics.step(world, dt);
            world.events().endFrame();
        }
    };
    auto angle = [](Quat a, Quat b) { return 2.0f * std::acos(std::min(1.0f, std::fabs(dot(normalize(a), normalize(b))))); };
    auto rotationOf = [&](EntityId e) { return world.get<Transform>(e)->rotation; };
    addBox(world, {0, -1, 0}, {200, 1, 200}, BodyMotion::Static, false);

    // a 1 m, 2 kg bone hanging from the world; its motor holds it 1 rad to the side about its own Z and 0.4 rad of twist
    auto limb = [&](float x, float strength) {
        const EntityId e = addBox(world, {x, 4, 0}, {0.2f, 1, 0.2f}, BodyMotion::Dynamic, true);
        world.get<RigidBody>(e)->mass = 2;
        Joint cone;
        cone.type = static_cast<uint32_t>(JointKind::Cone);
        cone.anchor = {0, 1, 0};
        cone.axis = {0, -1, 0};
        cone.normal = {1, 0, 0};
        cone.coneAngle = cone.coneAngle2 = 1.5f;
        cone.motor = static_cast<uint32_t>(JointMotor::Position);
        cone.motorRotation = axisAngle({0, 0, 1}, 1.0f) * axisAngle({0, 1, 0}, 0.4f);
        cone.motorStrength = strength;
        cone.motorFrequency = 10;  // stiff enough that its weight bends it by a degree at most
        *world.add<Joint>(e) = cone;
        return e;
    };
    const EntityId strong = limb(0, 200), weak = limb(4, 1);
    const Quat target = world.get<Joint>(strong)->motorRotation;
    run(60);
    CHECK(angle(rotationOf(strong), target) < 0.03f);
    CHECK(angle(rotationOf(weak), target) > 0.6f);  // 1 N·m does not lift 2 kg half a meter out
    physics.addImpulse(strong, {0, -16, 12});
    run(1);
    CHECK(angle(rotationOf(strong), target) > 0.05f);  // staggers...
    run(60);
    CHECK(angle(rotationOf(strong), target) < 0.03f);  // ...and holds the pose again
    // the target changes in place; beyond the limits it is brought to them; the motor off: it falls
    world.get<Joint>(strong)->motorRotation = axisAngle({0, 0, 1}, -0.5f);
    run(60);
    CHECK(angle(rotationOf(strong), axisAngle({0, 0, 1}, -0.5f)) < 0.03f);
    world.get<Joint>(strong)->motorRotation = axisAngle({0, 0, 1}, 2.5f);
    run(60);
    CHECK(std::fabs(angle(rotationOf(strong), Quat{}) - 1.5f) < 0.06f);
    world.get<Joint>(strong)->motor = 0;
    world.get<RigidBody>(strong)->angularDamping = 0;
    run(10);
    CHECK(angle(rotationOf(strong), Quat{}) < 1.4f);
    // Velocity: 2 rad/s of twist about the bone (the axis points down: against its own +Y)
    Joint* spin = world.get<Joint>(weak);
    spin->motor = static_cast<uint32_t>(JointMotor::Velocity);
    spin->motorAngularVelocity = {2, 0, 0};
    spin->motorStrength = 500;
    run(30);
    const Quat before = rotationOf(weak);
    run(15);
    CHECK(std::fabs(angle(before, rotationOf(weak)) - 1.0f) < 0.1f);

    // a crate free in all six axes, carried by a motor to 2 m up and 1 m along X, turned 90 degrees about Y
    const EntityId crate = addBox(world, {10, 3, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    world.get<RigidBody>(crate)->mass = 10;
    Joint hold;
    hold.type = static_cast<uint32_t>(JointKind::SixDof);
    hold.axis = {1, 0, 0};
    hold.normal = {0, 1, 0};
    hold.freeAxes = 0x3F;
    hold.motor = static_cast<uint32_t>(JointMotor::Position);
    hold.motorPosition = {1, 2, 0};
    hold.motorRotation = axisAngle({0, 1, 0}, 1.5707963f);
    hold.motorFrequency = 5;
    *world.add<Joint>(crate) = hold;
    run(60);
    CHECK(std::sqrt(distanceSq(world.get<Transform>(crate)->position, {11, 5, 0})) < 0.03f && angle(rotationOf(crate), hold.motorRotation) < 0.03f);
    world.get<Joint>(crate)->motorStrength = 50;  // half its weight: it sinks, still turned
    run(60);
    CHECK(world.get<Transform>(crate)->position.y < 1.0f);
    world.get<Joint>(crate)->motorStrength = 1000;
    world.get<Joint>(crate)->motorAxes = 0x38;  // turns only: lies on the ground
    run(60);
    CHECK(world.get<Transform>(crate)->position.y < 0.1f && angle(rotationOf(crate), hold.motorRotation) < 0.05f);

    // a reference: the body starts turned 0.8 rad away from the joint's zero; limits of +-0.3 around that zero pull it in,
    // and the motor's target is measured from it too
    const EntityId turned = addBox(world, {20, 4, 0}, {0.2f, 1, 0.2f}, BodyMotion::Dynamic, true);
    world.get<Transform>(turned)->rotation = axisAngle({0, 0, 1}, 0.8f);
    Joint hinge;
    hinge.type = static_cast<uint32_t>(JointKind::Hinge);
    hinge.axis = {0, 0, 1};
    hinge.hasReference = 1;
    hinge.limits = 1;
    hinge.limitMin = -0.3f;
    hinge.limitMax = 0.3f;
    hinge.motor = static_cast<uint32_t>(JointMotor::Position);
    hinge.motorTarget = -0.2f;
    hinge.motorFrequency = 10;  // it stands on its end: a softer motor lets it tip over
    *world.add<Joint>(turned) = hinge;
    run(60);
    CHECK(std::fabs(world.get<Joint>(turned)->position + 0.2f) < 0.03f && angle(rotationOf(turned), axisAngle({0, 0, 1}, -0.2f)) < 0.03f);

    // ignore: of two crates over a third, the one that ignores it falls through; a query ignoring the third skips both
    const EntityId base = addBox(world, {30, 0, 0}, {1, 1, 1}, BodyMotion::Static, false);
    const EntityId through = addBox(world, {30, 3, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, true);
    world.get<Collider>(through)->ignore = base;
    const EntityId other = addBox(world, {34, 0, 0}, {1, 1, 1}, BodyMotion::Static, false);
    const EntityId lands = addBox(world, {34, 3, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, true);
    run(60);
    CHECK(std::fabs(world.get<Transform>(through)->position.y) < 0.05f && std::fabs(world.get<Transform>(lands)->position.y - 1) < 0.05f);
    RaycastHit hit;
    CHECK(physics.raycast({30, 5, 0}, {0, -1, 0}, 20, hit, base) && hit.entity != through && hit.entity != base);
    CHECK(physics.raycast({34, 5, 0}, {0, -1, 0}, 20, hit, other) && hit.entity == lands);
    // a kinematic platform that game code moves for a while and then leaves alone stops where its Transform is
    const EntityId platform = addBox(world, {60, 2, 0}, {2, 0.5f, 2}, BodyMotion::Kinematic, true);
    run(2);
    for (int i = 0; i < 10; ++i) {
        world.get<Transform>(platform)->position.x += 0.1f;
        run(1);
    }
    run(60);
    CHECK(physics.raycast({61, 5, 0}, {0, -1, 0}, 20, hit) && hit.entity == platform && std::fabs(hit.point.y - 2.5f) < 0.01f);
    CHECK(physics.raycast({62.1f, 5, 0}, {0, -1, 0}, 20, hit) && hit.entity != platform);

    // internal: a floor that is there only for what ignores the same entity; the other crate, rays and overlaps miss it
    const EntityId someone = world.create();
    const EntityId floor = addBox(world, {40, 2, 0}, {4, 0.5f, 4}, BodyMotion::Kinematic, true);
    world.get<Collider>(floor)->ignore = someone;
    world.get<Collider>(floor)->internal = 1;
    const EntityId stays = addBox(world, {39, 4, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, true), falls = addBox(world, {41, 4, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, true);
    world.get<Collider>(stays)->ignore = someone;
    run(60);
    CHECK(std::fabs(world.get<Transform>(stays)->position.y - 2.5f) < 0.05f && world.get<Transform>(falls)->position.y < 0.1f);
    CHECK(physics.raycast({40, 5, 0}, {0, -1, 0}, 20, hit) && hit.entity != floor);
    EntityId found[8];
    const size_t overlaps = physics.overlapSphere({40, 2.2f, 0}, 0.2f, found, 8);
    CHECK(overlaps == 0);
    // a character walks through a wall that ignores it, and not through another
    for (const bool ignores : {true, false}) {
        const float z = ignores ? 40.0f : 50.0f;
        const EntityId walker = world.create();
        world.add<Transform>(walker)->position = {0, 0, z};
        *world.add<CharacterController>(walker) = CharacterController{};
        const EntityId wall = addBox(world, {2, 0, z}, {0.5f, 3, 3}, BodyMotion::Static, false);
        if (ignores) world.get<Collider>(wall)->ignore = walker;
        for (int i = 0; i < 30; ++i) {
            physics.sync(world, dt);
            MoveIntent intent;
            intent.x = 1;
            physics.writeCharacter(world, walker, physics.moveCharacter(walker, *world.get<CharacterController>(walker), intent, dt), {});
            physics.step(world, dt);
        }
        CHECK((world.get<Transform>(walker)->position.x > 3.0f) == ignores);
    }
}

// Root motion of an action moving a character (MoveDrive): a dash faster than MoveSpeed covers exactly its curve,
// an impulse rises v^2 / 2g (also with another gravity scale), a wall stops a dash, NoJump keeps it on the ground.
static void testCharacterDrive() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server);
    addBox(world, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);  // top at y = 0
    addBox(world, {20, 0, 0}, {1, 3, 10}, BodyMotion::Static, false);     // a wall: x = 19.5 .. 20.5
    EntityId hero = world.create();
    world.add<Transform>(hero)->position = {0, 0.5f, 0};
    auto* cc = world.add<CharacterController>(hero);
    *cc = CharacterController{};
    physics.sync(world, 1.0f / 20);
    CharacterState s;
    for (int i = 0; i < 60; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
    CHECK(s.grounded);

    // a dash of 11 m/s for 0.28 s towards +Z: every step gets its part of the curve (the last one a partial step)
    auto dash = [&](Vec3 direction, float speed, float seconds, float control, MoveIntent walk) {
        const int steps = static_cast<int>(std::ceil(seconds / kCommandDt)) + 1;
        for (int k = 0; k < steps; ++k) {
            const float t0 = k * kCommandDt, t1 = std::min(seconds, (k + 1) * kCommandDt);
            MoveIntent intent = walk;
            if (t1 > t0) {
                const float v = speed * (t1 - t0) / kCommandDt;
                intent.drive.flags = MoveDrive::Horizontal | MoveDrive::NoJump;
                intent.drive.velocity = direction * v;
                intent.drive.control = control;
            }
            s = physics.moveCharacter(hero, *cc, intent, kCommandDt);
        }
    };
    const Vec3 before = s.position;
    dash({0, 0, 1}, 11.0f, 0.28f, 0.0f, {});
    CHECK(std::abs((s.position.z - before.z) - 3.08f) < 0.01f);  // 11 * 0.28, not limited by MoveSpeed
    CHECK(std::abs(s.position.x - before.x) < 1e-3f && s.grounded);
    // the stick does nothing with control 0, half of walking with 0.5
    const Vec3 before2 = s.position;
    dash({0, 0, 1}, 11.0f, 0.28f, 0.0f, MoveIntent{1, 0, false});
    const float sideways0 = s.position.x - before2.x;
    const Vec3 before3 = s.position;
    dash({0, 0, -1}, 11.0f, 0.28f, 0.5f, MoveIntent{1, 0, false});
    const float sideways5 = s.position.x - before3.x;
    CHECK(std::abs(sideways0 - cc->moveSpeed * kCommandDt) < 0.02f);  // only the step after the dash walked
    CHECK(sideways5 > cc->moveSpeed * 0.5f * 0.28f - 0.03f);

    // an impulse up: rises v^2 / 2g (gravity scale 1, then 2)
    for (float scale : {1.0f, 2.0f}) {
        for (int i = 0; i < 60; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
        const float ground = s.position.y;
        MoveIntent launch;
        launch.drive.flags = MoveDrive::Impulse;
        launch.drive.impulseSet = true;
        launch.drive.impulse = {0, 7, 0};
        launch.drive.gravityScale = scale;
        s = physics.moveCharacter(hero, *cc, launch, kCommandDt);
        float peak = s.position.y;
        MoveIntent air;
        air.drive.gravityScale = scale;
        for (int i = 0; i < 120; ++i) peak = std::max(peak, physics.moveCharacter(hero, *cc, air, kCommandDt).position.y);
        const float expected = 49.0f / (2.0f * 9.81f * scale);
        std::printf("  impulse 7 m/s, gravity x%.0f: peak %.3f m (v^2/2g %.3f m)\n", scale, peak - ground, expected);
        CHECK(std::abs((peak - ground) - expected) < 0.02f);
        for (int i = 0; i < 120; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
        CHECK(s.grounded);
    }
    // a vertical curve: no gravity while it lasts (holds the height)
    {
        MoveIntent hold;
        hold.drive.flags = MoveDrive::Vertical;
        hold.drive.velocity = {0, 3, 0};
        for (int i = 0; i < 20; ++i) s = physics.moveCharacter(hero, *cc, hold, kCommandDt);
        const float top = s.position.y;
        CHECK(std::abs(top - 3.0f * 20 * kCommandDt) < 0.05f);
        hold.drive.velocity = {};
        for (int i = 0; i < 20; ++i) s = physics.moveCharacter(hero, *cc, hold, kCommandDt);
        CHECK(std::abs(s.position.y - top) < 1e-3f);
        for (int i = 0; i < 120; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
        CHECK(s.grounded);
    }
    // a wall stops a dash: towards +X from x = 17 (3.08 m would go through x = 19.5)
    {
        CharacterState at = physics.characterState(hero);
        at.position = {17.0f, at.position.y, 0.0f};
        at.velocity = {};
        physics.setCharacterState(hero, at);
        dash({1, 0, 0}, 11.0f, 0.28f, 0.0f, {});
        CHECK(s.position.x < 19.5f - cc->radius + 0.05f && s.position.x > 19.0f - cc->radius);
    }
    // NoJump: the jump button does nothing while a drive says so
    {
        for (int i = 0; i < 30; ++i) s = physics.moveCharacter(hero, *cc, {}, kCommandDt);
        const float ground = s.position.y;
        MoveIntent jump{0, 0, true};
        jump.drive.flags = MoveDrive::NoJump;
        float top = ground;
        for (int i = 0; i < 10; ++i) top = std::max(top, physics.moveCharacter(hero, *cc, jump, kCommandDt).position.y);
        CHECK(top - ground < 0.01f);
        s = physics.moveCharacter(hero, *cc, MoveIntent{0, 0, true}, kCommandDt);  // without it: jumps
        for (int i = 0; i < 10; ++i) top = std::max(top, physics.moveCharacter(hero, *cc, {}, kCommandDt).position.y);
        CHECK(top - ground > 0.5f);
    }
}

// Zones (Collider.trigger): entries and exits of bodies and characters, in a deterministic order,
// when something inside is destroyed, when the zone goes away; on a client for its own character.
static void testPhysicsTriggers() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    const float dt = 1.0f / 20;

    struct Seen {
        bool entered;
        EntityId trigger, entity;
        bool gone;
        bool operator==(const Seen&) const = default;
    };
    auto listen = [](World& w, std::vector<Seen>& log) {
        w.events().subscribe<TriggerEntered>([&log](const TriggerEntered& e) { log.push_back({true, e.trigger, e.entity, false}); }, "test");
        w.events().subscribe<TriggerExited>([&log](const TriggerExited& e) { log.push_back({false, e.trigger, e.entity, e.gone}); }, "test");
    };

    // ---- server
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server);
    addBox(world, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);
    const EntityId zone = addBox(world, {10, 0, 0}, {6, 3, 6}, BodyMotion::Static, false);  // x 7..13, y 0..3
    world.get<Collider>(zone)->trigger = 1;
    addBox(world, {10, 0, 0}, {1, 1, 1}, BodyMotion::Static, false);  // static geometry in the zone: never "in" it
    const EntityId a = addBox(world, {9, 6, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    const EntityId b = addBox(world, {11, 6, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    physics.sync(world, dt);  // registers the event types
    CHECK(physics.bodyCount() == 4);  // the zone is no body
    std::vector<Seen> log;
    listen(world, log);
    auto tick = [&] {
        physics.sync(world, dt);
        physics.step(world, dt);
        world.events().endFrame();
    };
    for (int i = 0; i < 40; ++i) tick();
    // both crates fell in during the same step: entity order
    CHECK((log == std::vector<Seen>{{true, zone, a, false}, {true, zone, b, false}}));
    // a zone is not solid: the crates rest on the ground inside it
    CHECK(std::abs(world.get<Transform>(a)->position.y) < 0.05f);
    RaycastHit hit;
    CHECK(physics.raycast({8.5f, 10, 2}, {0, -1, 0}, 20, hit) && hit.point.y < 0.01f);  // rays pass through zones

    // destroyed inside: it leaves, "gone"
    log.clear();
    world.destroy(a);
    tick();
    CHECK((log == std::vector<Seen>{{false, zone, a, true}}));

    // a character walks in and out again
    log.clear();
    const EntityId hero = world.create();
    world.add<Transform>(hero)->position = {0, 0, 0};
    auto* cc = world.add<CharacterController>(hero);
    *cc = CharacterController{};
    tick();
    for (int i = 0; i < 120 && log.empty(); ++i) {
        physics.moveCharacter(hero, *cc, {1, 0, false}, kCommandDt);
        if (i % 3 == 2) tick();
    }
    CHECK((log == std::vector<Seen>{{true, zone, hero, false}}));
    log.clear();
    for (int i = 0; i < 180 && log.empty(); ++i) {
        physics.moveCharacter(hero, *cc, {-1, 0, false}, kCommandDt);
        if (i % 3 == 2) tick();
    }
    CHECK((log == std::vector<Seen>{{false, zone, hero, false}}));

    // the zone goes away: what was in it leaves
    log.clear();
    world.remove(reg.idOf(kColliderName), zone);
    tick();
    CHECK((log == std::vector<Seen>{{false, zone, b, false}}));

    // ---- client: its own (predicted) character is no body there, but zones see it
    World clientWorld(reg);
    JoltPhysicsWorld client(PhysicsWorld::Role::Client);
    addBox(clientWorld, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);
    const EntityId clientZone = addBox(clientWorld, {10, 0, 0}, {6, 3, 6}, BodyMotion::Static, false);
    clientWorld.get<Collider>(clientZone)->trigger = 1;
    const EntityId own = clientWorld.create();
    clientWorld.add<Transform>(own)->position = {0, 0, 0};
    *clientWorld.add<CharacterController>(own) = CharacterController{};
    client.sync(clientWorld, dt, nullptr, own);
    std::vector<Seen> clientLog;
    listen(clientWorld, clientLog);
    CharacterState inside;
    inside.position = {10, 0, 0};
    client.setCharacterState(own, inside);
    client.sync(clientWorld, dt, nullptr, own);
    clientWorld.events().endFrame();
    CHECK((clientLog == std::vector<Seen>{{true, clientZone, own, false}}));
    clientLog.clear();
    clientWorld.destroy(own);
    client.sync(clientWorld, dt, nullptr, kInvalidEntity);
    clientWorld.events().endFrame();
    CHECK((clientLog == std::vector<Seen>{{false, clientZone, own, true}}));
}

// Collision layers: the settings (names, the matrix saved as pairs that do not collide), bodies
// and characters that pass through each other, raycast masks, zones that see only some layers.
static void testPhysicsLayers() {
    PhysicsSettings settings;
    settings.layers = {"Default", "Player", "Enemy", "Ghost"};
    settings.setCollides(3, 1, false);  // Ghost passes through players...
    settings.setCollides(3, 3, false);  // ...and other ghosts
    CHECK(!settings.collides(1, 3) && settings.collides(1, 2) && settings.collides(0, 3));
    PhysicsSettings read;
    read.read(settings.write());
    CHECK(read.layers == settings.layers && read.collisionMasks == settings.collisionMasks);
    CHECK(read.write()["ignoredLayerPairs"].size() == 2);
    CHECK(PhysicsSettings{}.write()["ignoredLayerPairs"].empty());  // everything collides by default

    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server, settings);
    const float dt = 1.0f / 20;
    addBox(world, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);
    const EntityId ghostWall = addBox(world, {0, 0, 5}, {10, 3, 1}, BodyMotion::Static, false);  // z = 4.5 .. 5.5
    world.get<Collider>(ghostWall)->layer = 3;
    const EntityId wall = addBox(world, {0, 0, -5}, {10, 3, 1}, BodyMotion::Static, false);
    const EntityId crate = addBox(world, {20, 4, 0}, {1, 1, 1}, BodyMotion::Dynamic, true);
    world.get<Collider>(crate)->layer = 3;  // a ghost crate still lands on the (Default) ground
    const EntityId hero = world.create();
    world.add<Transform>(hero)->position = {0, 0, 0};
    auto* cc = world.add<CharacterController>(hero);
    *cc = CharacterController{};
    cc->layer = 1;  // a player
    for (int i = 0; i < 40; ++i) {
        physics.sync(world, dt);
        physics.step(world, dt);
    }
    CHECK(std::abs(world.get<Transform>(crate)->position.y) < 0.05f);

    // the player walks through the ghost wall (+Z) but not through the normal one (-Z)
    CharacterState s;
    for (int i = 0; i < 180; ++i) s = physics.moveCharacter(hero, *cc, {0, 1, false}, kCommandDt);
    CHECK(s.position.z > 6.0f);
    for (int i = 0; i < 360; ++i) s = physics.moveCharacter(hero, *cc, {0, -1, false}, kCommandDt);
    CHECK(s.position.z > -4.5f + cc->radius - 0.05f && s.position.z < -3.5f);

    // raycast masks: bit n = layer n
    RaycastHit hit;
    CHECK(physics.raycast({0, 1, 0}, {0, 0, 1}, 20, hit, hero) && hit.entity == ghostWall);
    CHECK(!physics.raycast({0, 1, 0}, {0, 0, 1}, 20, hit, hero, ~(1u << 3)));        // everything but ghosts
    CHECK(physics.raycast({20, 10, 0}, {0, -1, 0}, 20, hit, kInvalidEntity, 1u << 3) && hit.entity == crate);
    CHECK(physics.raycast({20, 10, 0}, {0, -1, 0}, 20, hit, kInvalidEntity, 1u << 0) && hit.entity != crate);  // the ground
    CHECK(physics.raycast({0, 1, 0}, {0, 0, -1}, 20, hit, kInvalidEntity, 1u << 0) && hit.entity == wall);

    // zones see only the layers that collide with theirs: Ghost vs Ghost is off, so a Ghost zone does not
    // see the ghost crate, a Default zone does
    const EntityId ghostZone = addBox(world, {20, 0, 0}, {4, 2, 4}, BodyMotion::Static, false);
    world.get<Collider>(ghostZone)->trigger = 1;
    world.get<Collider>(ghostZone)->layer = 3;
    const EntityId zone = addBox(world, {20, 0, 0}, {4, 2, 4}, BodyMotion::Static, false);
    world.get<Collider>(zone)->trigger = 1;
    std::vector<std::pair<EntityId, EntityId>> entered;
    physics.sync(world, dt);
    world.events().subscribe<TriggerEntered>([&](const TriggerEntered& e) { entered.push_back({e.trigger, e.entity}); }, "test");
    physics.sync(world, dt);
    physics.step(world, dt);
    world.events().endFrame();
    CHECK((entered == std::vector<std::pair<EntityId, EntityId>>{{zone, crate}}));
}

// Overlap and sphere-cast queries: sorted results, ignore, layer masks, zones never found, a
// small buffer, a rotated box, a cast that stops at a wall (camera collision).
static void testPhysicsQueries() {
    PhysicsSettings settings;
    settings.layers = {"Default", "Player", "Enemy"};
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    World world(reg);
    JoltPhysicsWorld physics(PhysicsWorld::Role::Server, settings);
    const EntityId ground = addBox(world, {0, -1, 0}, {100, 1, 100}, BodyMotion::Static, false);
    const EntityId wall = addBox(world, {0, 0, 5}, {10, 3, 1}, BodyMotion::Static, false);  // z = 4.5 .. 5.5
    EntityId enemies[3];
    for (int i = 0; i < 3; ++i) {
        enemies[i] = addBox(world, {-20.0f + 2.0f * static_cast<float>(i), 0, 0}, {1, 1, 1}, BodyMotion::Kinematic, true);
        world.get<Collider>(enemies[i])->layer = 2;
    }
    const EntityId zone = addBox(world, {-18, 0, 0}, {10, 3, 10}, BodyMotion::Static, false);
    world.get<Collider>(zone)->trigger = 1;
    const EntityId hero = world.create();
    world.add<Transform>(hero)->position = {-18, 0, 1.5f};
    *world.add<CharacterController>(hero) = CharacterController{};
    world.get<CharacterController>(hero)->layer = 1;
    physics.sync(world, 1.0f / 20);

    EntityId out[16];
    size_t n = physics.overlapSphere({-18, 0.5f, 0}, 3.0f, out, 16);
    CHECK(n == 5);  // the ground, 3 enemies, the hero; never the zone
    CHECK(std::is_sorted(out, out + n) && std::find(out, out + n, zone) == out + n && std::find(out, out + n, ground) != out + n);
    CHECK(physics.overlapSphere({-18, 0.5f, 0}, 3.0f, out, 16, kInvalidEntity, 1u << 2) == 3 && out[0] == enemies[0] && out[2] == enemies[2]);
    CHECK(physics.overlapSphere({-18, 0.5f, 0}, 3.0f, out, 16, enemies[1], 1u << 2) == 2 && out[0] == enemies[0] && out[1] == enemies[2]);
    CHECK(physics.overlapSphere({-18, 0.5f, 0}, 3.0f, out, 16, kInvalidEntity, 1u << 1) == 1 && out[0] == hero);  // characters too
    CHECK(physics.overlapSphere({-18, 0.5f, 0}, 3.0f, out, 2, kInvalidEntity, 1u << 2) == 2 && out[0] == enemies[0]);  // buffer full
    CHECK(physics.overlapSphere({-18, 30, 0}, 1.0f, out, 16) == 0);
    // a thin box along X catches the row of enemies; turned 90 degrees around Y it only catches the middle one
    CHECK(physics.overlapBox({-18, 0.5f, 0}, {3.0f, 0.2f, 0.2f}, Quat{}, out, 16, kInvalidEntity, 1u << 2) == 3);
    CHECK(physics.overlapBox({-18, 0.5f, 0}, {3.0f, 0.2f, 0.2f}, quatFromYawPitchRoll(1.5707963f), out, 16, kInvalidEntity, 1u << 2) == 1 &&
          out[0] == enemies[1]);

    // a sphere moving towards the wall stops when it touches it: center at z = 4.5 - radius
    RaycastHit hit;
    CHECK(physics.sphereCast({0, 1.5f, 0}, 0.5f, {0, 0, 1}, 20, hit) && hit.entity == wall);
    CHECK(std::abs(hit.distance - 4.0f) < 0.05f && std::abs(hit.point.z - 4.5f) < 0.05f && hit.normal.z < -0.9f);
    CHECK(!physics.sphereCast({0, 1.5f, 0}, 0.5f, {0, 0, 1}, 3.0f, hit));                      // too short
    CHECK(!physics.sphereCast({0, 1.5f, 0}, 0.5f, {0, 0, 1}, 20, hit, wall, 1u << 0) || hit.entity != wall);  // ignored
    CHECK(!physics.sphereCast({0, 1.5f, 0}, 0.5f, {0, 0, 1}, 20, hit, kInvalidEntity, 1u << 2));  // only enemies: nothing that way
    // through the zone, into the row of enemies
    CHECK(physics.sphereCast({-30, 0.5f, 0}, 0.25f, {1, 0, 0}, 30, hit, kInvalidEntity, 1u << 2) && hit.entity == enemies[0]);
}

// The server spawns a character for every player (owned by that player) on a ground with a
// wall; the test drives client 0 like a player would.
class PredictionTestModule final : public IGameModule {
public:
    const char* name() const override { return "prediction-test"; }
    bool registerTypes(ComponentRegistry&, RpcRegistry&) override { return true; }

    class Server final : public IServerListener {
    public:
        explicit Server(MapInstance& s) : s_(s) {}
        void onStart() override {
            World& w = s_.world();
            EntityId ground = addBox(w, {0, -1, 0}, {200, 1, 200}, BodyMotion::Static, false);
            w.add<AlwaysRelevant>(ground);
            addBox(w, {0, 0, 12}, {20, 3, 1}, BodyMotion::Static, false);  // wall at z = 11.5
        }
        void onClientConnected(ClientId c) override {
            World& w = s_.world();
            EntityId e = w.create();
            w.add<Transform>(e)->position = {0, 0, -3.0f * static_cast<float>(c)};  // in a row, out of each other's way
            *w.add<CharacterController>(e) = CharacterController{};
            w.setOwner(e, c);
            s_.setViewer(c, e);
            players[c] = e;
        }
        std::unordered_map<ClientId, EntityId> players;

    private:
        MapInstance& s_;
    };

    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        auto l = std::make_unique<Server>(s);
        server = l.get();
        return l;
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    Server* server = nullptr;
};

static void testCharacterPrediction() {
    PredictionTestModule module;
    PlaySettings ps;
    ps.clientCount = 2;
    ps.network = {.latencyMs = 80, .jitterMs = 15, .lossPercent = 5};
    ps.seed = 7;
    PackageSet modules;  // default project: physics on
    modules.load(ProjectSettings{}, kContextServer | kContextClient);
    PlaySession session(module, ps, &modules);
    CHECK(session.start());
    const float frame = 1.0f / 60;
    auto run = [&](float seconds) {
        for (int i = 0; i < static_cast<int>(seconds / frame + 0.5f); ++i) session.update(frame);
    };
    run(1.0f);  // connect, spawn, land

    ClientHost& client = session.client(0);
    EntityId own = client.predictedEntity();
    CHECK(own != kInvalidEntity);
    if (own == kInvalidEntity) return;
    EntityId serverEntity = module.server->players[client.id()];
    CHECK(serverEntity == own);
    World& sw = session.server().defaultInstance()->world();
    auto clientPos = [&] { return client.world().get<Transform>(own)->position; };
    auto serverPos = [&] { return sw.get<Transform>(own)->position; };

    // Responsiveness: the character moves on the client in the first frames of input, long
    // before the server (80 ms away) could have heard about it.
    Vec3 start = clientPos();
    client.setMoveIntent(1, 0, false);  // +X
    run(0.05f);
    CHECK(clientPos().x - start.x > 0.15f);
    CHECK(std::abs(serverPos().x - start.x) < 0.01f);

    run(1.0f);
    client.setMoveIntent(0, 0, false);
    run(1.0f);  // stop and let everything arrive
    CHECK(clientPos().x - start.x > 5.0f);
    float diff = std::sqrt(distanceSq(clientPos(), serverPos()));
    CHECK(diff < 0.05f);
    std::printf("  walked %.2f m, client/server difference %.4f m, corrections %llu, commands %llu\n", clientPos().x - start.x, diff,
                static_cast<unsigned long long>(client.predictionStats().corrections),
                static_cast<unsigned long long>(client.predictionStats().commandsSent));
    CHECK(client.predictionStats().corrections <= 2);  // nothing disagreed (same physics on both sides)
    // the round trip (Net.RoundTripMs): 80 ms each way, plus a tick or two until the confirmation goes out
    const float rtt = client.predictionStats().roundTripMs;
    std::printf("  round trip %.0f ms\n", rtt);
    CHECK(rtt > 150.0f && rtt < 320.0f);

    // Walking into a wall: blocked the same way on both sides, never through it.
    client.setMoveIntent(0, 1, false);
    run(3.0f);
    client.setMoveIntent(0, 0, false);
    run(0.5f);
    CHECK(clientPos().z < 11.5f && serverPos().z < 11.5f && clientPos().z > 10.5f);
    CHECK(std::abs(clientPos().z - serverPos().z) < 0.05f);

    // Jump: the client sees it immediately.
    float ground = clientPos().y;
    client.setMoveIntent(0, 0, true);
    run(0.15f);
    CHECK(clientPos().y > ground + 0.3f);
    run(1.5f);
    CHECK(std::abs(clientPos().y - ground) < 0.05f);

    // The server disagrees (teleport by game code): the client is corrected.
    uint64_t corrections = client.predictionStats().corrections;
    sw.get<Transform>(own)->position.x += 10.0f;
    run(1.0f);
    CHECK(client.predictionStats().corrections > corrections);
    CHECK(distanceSq(clientPos(), serverPos()) < 0.05f * 0.05f);

    // The other client sees this player (interpolated), not predicted.
    ClientHost& other = session.client(1);
    Transform seen;
    CHECK(other.predictedEntity() != own && other.sampleTransform(own, seen));
    CHECK(std::sqrt(distanceSq(seen.position, serverPos())) < 0.2f);
}

// Modules: what a project enables, dependency resolution, and that a disabled module really is
// gone (no physics components, no PhysicsWorld, no prediction). Project settings round trip.
static void testModulesAndSettings() {
    namespace fs = std::filesystem;
    const PackageCatalog& catalog = PackageCatalog::instance();
    CHECK(catalog.find("me.physics") != nullptr);
    CHECK(catalog.find("me.net.enet") != nullptr && catalog.find("me.net.enet")->required);

    ProjectSettings settings;
    std::vector<std::string> warnings;
    auto enabled = resolveEnabledPackages(catalog, settings, &warnings);
    auto has = [](const std::vector<std::string>& v, const char* id) { return std::find(v.begin(), v.end(), id) != v.end(); };
    CHECK(has(enabled, "me.physics") && has(enabled, "me.net.enet"));
    CHECK(warnings.empty());

    settings.packages.enabled["me.physics"] = false;
    settings.packages.enabled["me.net.enet"] = false;   // required: stays on
    settings.packages.enabled["com.example.missing"] = true;
    warnings.clear();
    enabled = resolveEnabledPackages(catalog, settings, &warnings);
    CHECK(!has(enabled, "me.physics"));
    CHECK(!has(enabled, "me.softbody"));  // needs it, and is only on by default
    CHECK(has(enabled, "me.net.enet"));
    CHECK(warnings.size() == 1);  // the missing module
    {
        ProjectSettings both = settings;  // the project wants it: what it needs stays
        both.packages.enabled["me.softbody"] = true;
        warnings.clear();
        const auto kept = resolveEnabledPackages(catalog, both, &warnings);
        CHECK(has(kept, "me.softbody") && has(kept, "me.physics") && warnings.size() == 2);
    }
    {
        // terrains, what grows on them, water and visual effects are extensions of the renderer, not part
        // of it: a project can turn them off (the required renderer stays)
        ProjectSettings off;
        for (const char* id : {"me.terrain", "me.terrain.graph", "me.vegetation", "me.water", "me.vfx"}) off.packages.enabled[id] = false;
        std::vector<std::string> offWarnings;
        auto without = resolveEnabledPackages(catalog, off, &offWarnings);
        CHECK(!has(without, "me.terrain") && !has(without, "me.water") && !has(without, "me.vfx"));
        CHECK(has(without, "me.render.universal") && offWarnings.empty());
    }

    // Physics off: the components are not registered and nothing is predicted.
    PackageSet modules;
    modules.load(settings, kContextServer | kContextClient);
    CHECK(!modules.enabled("me.physics") && modules.find("me.physics") == nullptr);
    ComponentRegistry reg;
    registerBuiltins(reg);
    modules.registerComponents(reg);
    reg.finalize();
    CHECK(reg.find(kColliderName) == nullptr && reg.find(kTransformName) != nullptr);
    LoopbackNetwork net(3);
    RpcRegistry rpcs;
    ServerHost server(net.server(), reg, rpcs);
    server.setInstanceCallbacks([&](MapInstance& i) { notifyInstanceCreated(&modules, i); }, nullptr);
    CHECK(server.createInstance("Main").physics() == nullptr);
    for (int i = 0; i < 3; ++i) server.tick();  // runs fine without physics

    // Physics on (the default): every world gets one.
    PackageSet withPhysics;
    withPhysics.load(ProjectSettings{}, kContextServer | kContextClient);
    ComponentRegistry reg2;
    registerBuiltins(reg2);
    withPhysics.registerComponents(reg2);
    reg2.finalize();
    CHECK(reg2.find(kCharacterControllerName) != nullptr);
    LoopbackNetwork net2(4);
    ServerHost server2(net2.server(), reg2, rpcs);
    server2.setInstanceCallbacks([&](MapInstance& i) { notifyInstanceCreated(&withPhysics, i); }, nullptr);
    MapInstance& main2 = server2.createInstance("Main");
    CHECK(main2.physics() != nullptr && main2.physics()->role() == PhysicsWorld::Role::Server);

    // Settings: one file per section, unknown (module) sections kept, values clamped.
    fs::path dir = fs::temp_directory_path() / "me_test_settings";
    fs::remove_all(dir);
    ProjectSettings a;
    NetworkSettings an;
    an.port = 7800;
    an.tickRate = 30;
    a.set(an);
    PhysicsSettings ap;
    ap.gravity = {0, -20, 0};
    a.set(ap);
    a.player.productName = "Test Game";
    a.packages.enabled["me.profiler"] = false;
    a.packages.installed.push_back({"com.example.inventory", "git+https://example.com/inventory.git#v1"});
    a.section("MyModule") = nlohmann::json{{"answer", 42}};
    CHECK(a.save(dir));
    CHECK(fs::exists(dir / "Network.json") && fs::exists(dir / "Physics.json") && fs::exists(dir / "MyModule.json"));
    ProjectSettings b;
    CHECK(b.load(dir));
    CHECK(b.get<NetworkSettings>().port == 7800 && b.get<NetworkSettings>().tickRate == 30 && b.get<PhysicsSettings>().gravity.y == -20.0f);
    CHECK(b.player.productName == "Test Game");
    CHECK(b.packages.enabled.count("me.profiler") && !b.packages.enabled["me.profiler"]);
    CHECK(b.packages.installed.size() == 1 && b.packages.installed[0].id == "com.example.inventory");
    CHECK(b.findSection("MyModule") && (*b.findSection("MyModule"))["answer"] == 42);
    ProjectSettings c;
    c.fromJson(b.toJson());  // game.json path
    CHECK(c.get<NetworkSettings>().port == 7800 && c.findSection("MyModule"));
    c.fromJson(nlohmann::json{{"Network", {{"tickRate", 100000}, {"port", "oops"}}}});
    c.fromJson(nlohmann::json{{"Network", {{"interestRadius", 50}}}});
    CHECK(c.get<NetworkSettings>().tickRate == 10000 && c.get<NetworkSettings>().interestRadius == 50.0f);  // clamped; other keys kept
    CHECK(c.get<NetworkSettings>().port == 7777);  // wrong type: the default
    CHECK(serverSettings(c).tickRate == 10000 && clientSettings(c).predictCharacter);
    fs::remove_all(dir);
}

// Profiler: nothing is recorded without a recording; with one, server ticks become frames with
// nested zones and counters, and captures survive a save / load.
static void testProfiler() {
    namespace fs = std::filesystem;
    PackageSet modules;
    modules.load(ProjectSettings{}, kContextServer | kContextClient);
    CHECK(modules.enabled("me.profiler"));
    profiling::Controller* control = profiling::controller();
    CHECK(control != nullptr);
    if (!control) return;
    CHECK(profiling::sink() == nullptr && !control->recording());  // free until a recording starts

    demo::NativeDemoModule demo;
    PlaySettings ps;
    ps.clientCount = 2;
    PlaySession session(demo, ps, &modules);
    CHECK(session.start());
    auto& recorder = profiler::Recorder::instance();
    recorder.setSource("tests");
    control->start("Server", 100);
    CHECK(profiling::sink() != nullptr);
    for (int i = 0; i < 150; ++i) {  // ~50 server ticks at 20 Hz
        perf::frame();  // the main loop's statistics: they reach the recording as counters (Server entities, ...)
        session.update(1.0f / 60);
    }
    profiler::Capture capture = recorder.snapshot();
    CHECK(capture.frames.size() >= 40 && capture.frames.size() <= 51);
    int tick = capture.findName("Replication");
    int entities = capture.findName("Server entities");
    CHECK(tick >= 0 && entities >= 0);
    if (!capture.frames.empty() && entities >= 0) CHECK(capture.counter(capture.frames.back(), static_cast<uint32_t>(entities)) > 0);
    auto stats = profiler::summarize(capture, 0, capture.frames.size());
    CHECK(!stats.empty());
    bool clientZones = false;
    for (const auto& z : stats) clientZones |= capture.names[z.name] == "Client update";
    CHECK(clientZones);  // client updates happen between server ticks: they belong to its frames

    fs::path file = fs::temp_directory_path() / "me_test.meprof";
    std::string error;
    CHECK(control->stop(file, &error));
    CHECK(profiling::sink() == nullptr);
    profiler::Capture loaded;
    CHECK(profiler::Capture::load(file, loaded, &error));
    CHECK(loaded.frames.size() == capture.frames.size() && loaded.zones.size() == capture.zones.size());
    CHECK(loaded.exportChromeTrace(fs::temp_directory_path() / "me_test.trace.json", &error));
    fs::remove(file);
    fs::remove(fs::temp_directory_path() / "me_test.trace.json");
    session.stop();
}

// Profiler details (docs/design/profiler-frame-debugger.md §6): zone sources, arguments, managed
// allocations, waits, thread names, several receivers at once, callers / callees, comparison, and
// .meprof version 1 files still loading.
namespace {
struct CountingSink final : profiling::Sink {
    int begins = 0, ends = 0;
    void begin(const profiling::ZoneDesc*) override { ++begins; }
    void begin(const char*) override { ++begins; }
    void end() override { ++ends; }
    void counter(const char*, double) override {}
    void frame(const char*) override {}
};
void profiledLeaf() { ME_PROFILE_FUNCTION(); }
void profiledWork(int n) {
    ME_PROFILE_SCOPE_VALUE("Work", n);
    for (int i = 0; i < n; ++i) profiledLeaf();
    ME_PROFILE_SCOPE_TEXT("Load", std::string("level.map"));
    { ME_PROFILE_WAIT("Wait for it"); }
}
}  // namespace

static void testProfilerDetails() {
    namespace fs = std::filesystem;
    auto& recorder = profiler::Recorder::instance();
    CountingSink other;
    profiling::addReceiver(&other);  // a second receiver: both see every zone
    recorder.start("Test", 100);
    std::thread worker([] {
        profiling::setThreadName("Test worker");
        ME_PROFILE_SCOPE("Worker zone");
    });
    worker.join();
    for (int f = 0; f < 5; ++f) {
        ME_PROFILE_FRAME("Test");
        profiledWork(3);
        {  // what the renderer sends while recording: GPU work on the CPU's clock
            const int64_t t = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            CHECK(profiling::gpuTimeline());
            profiling::gpuZone({"Test GPU pass", "Test graph", 0, t - 2000, t - 500});
            profiling::gpuZone({"Test GPU group", "Test graph", 1, t - 1800, t - 900, profiling::GpuZoneKind::Label});
        }
        if (profiling::Sink* s = profiling::sink()) {  // what a C# zone sends: managed bytes
            s->begin(profiling::zoneSite("CSharpZone", "Scripts/Game.cs", 42, "Tick"));
            s->alloc(128);
            s->end();
        }
    }
    ME_PROFILE_FRAME("Test");
    recorder.stop();
    profiling::removeReceiver(&other);
    CHECK(profiling::sink() == nullptr);
    CHECK(other.begins > 0 && other.begins == other.ends);
    const profiler::Capture c = recorder.snapshot();
    CHECK(c.frames.size() >= 4);
    {  // the cost of a zone: nobody listening, and recording (docs/design/profiler-benchmark.md)
        auto timeZones = [] {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 200000; ++i) { ME_PROFILE_SCOPE("Cost zone"); }
            return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 200000.0;
        };
        const double idle = timeZones();
        recorder.start("Cost", 10);
        const double recording = timeZones();
        recorder.stop();
        std::printf("  a zone costs %.1f ns without a receiver, %.1f ns while recording\n", idle, recording);
    }
    const int work = c.findName("Work"), load = c.findName("Load"), wait = c.findName("Wait for it"), cs = c.findName("CSharpZone");
    int leaf = -1;
    for (size_t i = 0; i < c.names.size(); ++i)
        if (c.names[i].find("profiledLeaf") != std::string::npos) leaf = static_cast<int>(i);
    CHECK(work >= 0 && load >= 0 && wait >= 0 && cs >= 0 && leaf >= 0);  // ME_PROFILE_FUNCTION: named after the function
    if (work < 0 || load < 0 || wait < 0 || cs < 0 || leaf < 0) return;
    const profiler::ZoneSource* src = c.zoneSource(static_cast<uint32_t>(work));
    CHECK(src && src->file.find("engine_tests.cpp") != std::string::npos && src->line > 0 && src->function.find("profiledWork") != std::string::npos);
    CHECK(c.isWait(static_cast<uint32_t>(wait)) && !c.isWait(static_cast<uint32_t>(work)));
    const profiler::ZoneSource* csSrc = c.zoneSource(static_cast<uint32_t>(cs));
    CHECK(csSrc && csSrc->file == "Scripts/Game.cs" && csSrc->line == 42);
    bool text = false, value = false, alloc = false;
    for (const profiler::Zone& z : c.zones) {
        if (z.name == static_cast<uint32_t>(load) && z.arg < c.args.size()) text |= c.args[z.arg].isText && c.args[z.arg].text == "level.map";
        if (z.name == static_cast<uint32_t>(work) && z.arg < c.args.size()) value |= !c.args[z.arg].isText && c.args[z.arg].value == 3.0;
        if (z.name == static_cast<uint32_t>(cs)) alloc |= z.alloc == 128;
    }
    CHECK(text && value && alloc);
    bool workerNamed = false;
    for (const std::string& t : c.threads) workerNamed |= t == "Test worker";
    CHECK(workerNamed);
    // callers / callees
    const auto callers = profiler::callers(c, 0, c.frames.size(), static_cast<uint32_t>(leaf));
    CHECK(!callers.empty() && callers[0].name == static_cast<uint32_t>(work) && callers[0].calls >= 12);
    const auto callees = profiler::callees(c, 0, c.frames.size(), static_cast<uint32_t>(work));
    CHECK(callees.size() >= 2);  // the leaf and Load (the wait is inside Load)
    auto stats = profiler::summarize(c, 0, c.frames.size());
    bool allocStat = false;
    for (const auto& z : stats) allocStat |= z.name == static_cast<uint32_t>(cs) && z.allocBytes >= 128 * 4;
    CHECK(allocStat);
    const auto diff = profiler::compare(c, 0, 2, c, 2, 2);
    CHECK(!diff.empty());
    // the call tree: work -> leaf on the main thread's root, times summed, self = total - children
    const auto tree = profiler::callTree(c, 0, c.frames.size());
    bool leafUnderWork = false, selfOk = true;
    for (const profiler::CallNode& n : tree) {
        if (n.name == static_cast<uint32_t>(leaf) && n.parent < tree.size() && tree[n.parent].name == static_cast<uint32_t>(work)) leafUnderWork = n.calls >= 12;
        double inside = 0;
        for (uint32_t ch : n.children) inside += tree[ch].totalMs;
        selfOk &= std::abs(n.selfMs - std::max(0.0, n.totalMs - inside)) < 1e-6;
        if (n.parent != UINT32_MAX) selfOk &= tree[n.parent].depth + 1 == n.depth && tree[n.parent].thread == n.thread;
    }
    CHECK(leafUnderWork);
    CHECK(selfOk);
    // the GPU track: zones on the capture's clock, sorted, with their track and depth
    CHECK(!profiling::gpuTimeline());
    CHECK(c.gpuZones.size() >= 8);  // two per frame (the first frame's are before the capture starts)
    const int gpuPass = c.findName("Test GPU pass"), gpuTrack = c.findName("Test graph");
    CHECK(gpuPass >= 0 && gpuTrack >= 0 && !c.gpuZones.empty() && c.gpuZones[0].track == static_cast<uint32_t>(gpuTrack));
    for (size_t i = 1; i < c.gpuZones.size(); ++i) CHECK(c.gpuZones[i - 1].start <= c.gpuZones[i].start);
    // version 3 round trip
    std::string error;
    const fs::path file = fs::temp_directory_path() / "me_test_v2.meprof";
    CHECK(c.save(file, &error));
    profiler::Capture loaded;
    CHECK(profiler::Capture::load(file, loaded, &error));
    CHECK(loaded.zones.size() == c.zones.size() && loaded.args.size() == c.args.size());
    CHECK(loaded.zoneSource(static_cast<uint32_t>(work)) && loaded.zoneSource(static_cast<uint32_t>(work))->line == src->line);
    CHECK(loaded.isWait(static_cast<uint32_t>(wait)));
    CHECK(loaded.gpuZones.size() == c.gpuZones.size() && loaded.gpuZones.back().end == c.gpuZones.back().end && loaded.gpuZones.back().depth == c.gpuZones.back().depth);
    fs::remove(file);
    // a version 1 file (no sources, args or allocations) still loads
    const fs::path old = fs::temp_directory_path() / "me_test_v1.meprof";
    {
        std::ofstream out(old, std::ios::binary);
        out << R"j({"format":"meprof","version":1,"source":"old","frameTrack":"Server","created":"2026-11-01 10:00:00","names":["Tick","Entities"],)j"
            << R"j("threads":["Server (main)"],"frames":[[0,1000000,0,1,0,1]],"zones":[0,0,0,100,900000],"counters":[1,12.0]})j";
    }
    profiler::Capture v1;
    CHECK(profiler::Capture::load(old, v1, &error));
    CHECK(v1.zones.size() == 1 && v1.zones[0].arg == UINT32_MAX && v1.zones[0].alloc == -1 && !v1.zoneSource(0));
    fs::remove(old);
}

// Performance statistics (me/core/Performance.h, docs/design/profiler-frame-debugger.md §7): metrics,
// statistics and percentiles on known data, watched zones, spikes, CSV and benchmark files.
namespace {
void busyWait(double ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(ms);
    while (std::chrono::steady_clock::now() < end) {}
}
}  // namespace

// C++ sampling (Windows x64): the call stacks of named threads while recording, functions named from
// the PDBs, each sample in the zone that was open on its thread.
namespace {
#ifdef _MSC_VER
__declspec(noinline)
#endif
double sampledHotFunction(int rounds) {
    volatile double x = 1.0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(rounds);
    while (std::chrono::steady_clock::now() < end)
        for (int i = 0; i < 1000; ++i) x = x * 1.0000001 + 0.5;
    return x;
}
}  // namespace

static void testSampling() {
    auto& recorder = profiler::Recorder::instance();
    if (!profiler::Recorder::samplingAvailable()) {
        std::printf("  skipped (sampling: Windows x64 only)\n");
        return;
    }
    profiling::setThreadName("Main");  // only named threads are sampled
    recorder.setSampling(true, 1000);
    recorder.start("Test", 100);
    for (int f = 0; f < 6; ++f) {
        ME_PROFILE_FRAME("Test");
        ME_PROFILE_SCOPE("Test sampled zone");
        sampledHotFunction(40);
    }
    ME_PROFILE_FRAME("Test");
    recorder.stop();
    recorder.setSampling(false);
    const profiler::Capture c = recorder.snapshot();
    std::printf("  %zu samples, %zu functions, every %.2f ms\n", c.samples.size(), c.functions.size(), c.sampleIntervalMs);
    CHECK(c.samples.size() >= 100);  // ~240 ms at 1 kHz
    int hot = -1;
    for (size_t i = 0; i < c.functions.size(); ++i)
        if (c.functions[i].name.find("sampledHotFunction") != std::string::npos) hot = static_cast<int>(i);
    CHECK(hot >= 0);  // the name comes from engine_tests.pdb
    if (hot < 0) return;
    CHECK(c.functions[static_cast<size_t>(hot)].file.find("engine_tests.cpp") != std::string::npos);
    const auto stats = profiler::sampledFunctions(c, 0, c.frames.size());
    const int zone = c.findName("Test sampled zone");
    bool attributed = false;
    for (const auto& f : stats)
        if (f.function == static_cast<uint32_t>(hot)) {
            CHECK(f.totalSamples >= 50);
            attributed = static_cast<int>(f.zone) == zone && f.zoneSamples * 10 >= f.totalSamples * 8;  // most in its zone
        }
    CHECK(attributed);
    // saved and loaded with the recording
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "me_test_samples.meprof";
    std::string error;
    CHECK(c.save(file, &error));
    profiler::Capture loaded;
    CHECK(profiler::Capture::load(file, loaded, &error));
    CHECK(loaded.samples.size() == c.samples.size() && loaded.functions.size() == c.functions.size() && loaded.sampleStacks == c.sampleStacks);
    fs::remove(file);
}

// The remote profiler of game builds (me/runtime/RemoteProfiler.h): the token, statistics and a recording over HTTP.
static void testRemoteProfiler() {
    auto& recorder = profiler::Recorder::instance();
    profiling::Controller* saved = profiling::controller();
    if (!saved) profiling::setController(&recorder);
    RemoteProfiler remote;
    std::string error;
    CHECK(remote.start(0, "127.0.0.1", "", "Test", &error));
    const uint16_t port = remote.port();
    CHECK(port != 0 && remote.token().size() >= 16);
    CHECK(!remoteProfilerRequest("127.0.0.1", port, "wrong", {{"command", "status"}}).value("ok", true));  // the token is required
    nlohmann::json r = remoteProfilerRequest("127.0.0.1", port, remote.token(), {{"command", "status"}});
    CHECK(r.value("ok", false) && r.value("profiler", false) && !r.value("recording", true));
    for (int i = 0; i < 5; ++i) perf::frame();
    r = remoteProfilerRequest("127.0.0.1", port, remote.token(), {{"command", "stats"}, {"seconds", 1}});
    CHECK(r.value("ok", false) && r["stats"].contains("Frame time"));
    r = remoteProfilerRequest("127.0.0.1", port, remote.token(), {{"command", "start"}});
    CHECK(r.value("ok", false) && recorder.recording());
    for (int f = 0; f < 6; ++f) {
        ME_PROFILE_FRAME("Test");
        ME_PROFILE_SCOPE("Remote test zone");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ME_PROFILE_FRAME("Test");
    r = remoteProfilerRequest("127.0.0.1", port, remote.token(), {{"command", "stop"}}, 10000);
    CHECK(r.value("ok", false) && r.contains("capture") && !recorder.recording());
    if (r.contains("capture")) {
        const auto& names = r["capture"]["names"];
        CHECK(r["capture"]["frames"].size() >= 4 && std::find(names.begin(), names.end(), "Remote test zone") != names.end());
    }
    remote.stop();
    if (!saved) profiling::setController(nullptr);
}

// A future package's metric (stage 10): registered by it alone, it is in the performance statistics and
// in a profiler recording as a counter of its own module, with nothing changed in either (a Chart binds to it
// by name: ui_tests "charts", a metric registered after the document loaded).
static void testPackageManifestLicense() {
    PackageManifest m;
    CHECK(PackageManifest::fromJson(nlohmann::json{{"id", "com.example.licensed"}, {"license", "MIT"}}, m));
    CHECK(m.license == "MIT");
    PackageManifest back;
    CHECK(PackageManifest::fromJson(m.toJson(), back) && back.license == "MIT");
    PackageManifest none;
    CHECK(PackageManifest::fromJson(nlohmann::json{{"id", "com.example.unlicensed"}}, none) && none.license.empty());
}

static void testFuturePackageMetric() {
    auto& recorder = profiler::Recorder::instance();
    recorder.start("Test", 100);
    const perf::MetricId widgets = perf::metric("Future package: widgets", perf::Unit::Count, perf::Kind::Value, "Future package");
    for (int f = 0; f < 8; ++f) {
        perf::set(widgets, 10 + f);
        perf::frame();
        ME_PROFILE_FRAME("Test");
    }
    recorder.stop();
    perf::Stats s;
    CHECK(perf::find("Future package: widgets") == widgets && perf::stats(widgets, 8, s) && s.max == 17.0f);
    const profiler::Capture c = recorder.snapshot();
    const int n = c.findName("Future package: widgets");
    CHECK(n >= 0);
    if (n < 0) return;
    const profiler::CounterInfo* info = c.counterMeta(static_cast<uint32_t>(n));
    CHECK(info && info->group == "Future package");
    CHECK(!c.frames.empty() && c.counter(c.frames.back(), static_cast<uint32_t>(n)) >= 10);
}

static void testPerformance() {
    namespace fs = std::filesystem;
    // built-in statistics have their fixed ids and names
    CHECK(perf::find("Frame time") == perf::id(perf::Stat::FrameTime));
    CHECK(perf::find("Ping") == perf::id(perf::Stat::Ping));
    CHECK(perf::info(perf::id(perf::Stat::ServerTickTime)).group == std::string("Server"));
    // a metric: the same name gives the same id
    const perf::MetricId m = perf::metric("Test: values", perf::Unit::Count, perf::Kind::Value, "Tests");
    CHECK(m != perf::kNoMetric && perf::metric("Test: values") == m && perf::find("Test: values") == m);
    perf::Stats s;
    CHECK(!perf::stats(m, 0, s));  // no frames yet
    for (int i = 1; i <= 100; ++i) {  // values 1..100, shuffled order must not matter
        perf::set(m, static_cast<double>((i * 37) % 100 + 1));
        perf::frame();
    }
    CHECK(perf::value(m) == static_cast<float>((100 * 37) % 100 + 1));
    CHECK(perf::stats(m, 0, s) && s.samples == 100);
    auto near = [](float a, double b) { return std::abs(a - b) < 1e-3; };
    CHECK(near(s.average, 50.5) && near(s.min, 1) && near(s.max, 100));
    CHECK(near(s.median, 50.5));   // between 50 and 51
    CHECK(near(s.p95, 95.05));     // position 0.95 * 99 = 94.05: 95 + 0.05
    CHECK(near(s.p99, 99.01));
    CHECK(near(s.low1, 1) && near(s.high1, 100));  // 1% of 100 values: one each
    // a window of the last 10 frames: values of i = 91..100
    double sum = 0;
    for (int i = 91; i <= 100; ++i) sum += (i * 37) % 100 + 1;
    CHECK(perf::stats(m, 10, s) && s.samples == 10 && near(s.average, sum / 10));
    float hist[8];
    CHECK(perf::history(m, hist) == 8 && hist[7] == perf::value(m) && hist[6] == static_cast<float>((99 * 37) % 100 + 1));
    // 1% low of 1000 values: the 10 lowest
    for (int i = 0; i < 1000; ++i) {
        perf::set(m, i < 10 ? 5.0 : 100.0);
        perf::frame();
    }
    CHECK(perf::stats(m, 1000, s) && s.samples == 1000 && near(s.low1, 5) && near(s.high1, 100));
    // the cost of the always-on part (budget: 0.05 ms per frame, docs/design/profiler-benchmark.md)
    {
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 2000; ++i) {
            perf::set(perf::Stat::DrawCalls, i);
            perf::add(perf::Stat::CpuRender, 0.1);
            perf::frame();
        }
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 2000.0;
        std::printf("  perf::frame() with %u metrics: %.2f us\n", perf::count(), us);
        CHECK(us < 50.0);
    }
    // per-frame sums and times
    const perf::MetricId spawned = perf::metric("Test: spawned", perf::Unit::Count, perf::Kind::PerFrame, "Tests");
    const perf::MetricId timed = perf::metric("Test: timed", perf::Unit::Milliseconds, perf::Kind::Time, "Tests");
    perf::add(spawned, 2);
    perf::add(spawned, 3);
    { perf::Measure t(timed); busyWait(1.0); }
    perf::frame();
    CHECK(perf::value(spawned) == 5.0f && perf::value(timed) >= 0.9f);
    perf::frame();
    CHECK(perf::value(spawned) == 0.0f && perf::value(timed) == 0.0f);  // nothing added: 0
    // watched zones: the time of a zone each frame without recording, nested ones counted once
    CHECK(profiling::sink() == nullptr);
    const perf::MetricId watched = perf::watch("Test watched zone");
    CHECK(watched != perf::kNoMetric && profiling::sink() != nullptr);
    {
        ME_PROFILE_SCOPE("Test watched zone");
        busyWait(1.0);
        { ME_PROFILE_SCOPE("Test watched zone"); busyWait(1.0); }
        { ME_PROFILE_SCOPE("Not watched"); busyWait(0.5); }
    }
    std::thread other([] {
        ME_PROFILE_SCOPE("Test watched zone");
        busyWait(1.0);
    });
    other.join();
    perf::frame();
    const float watchedMs = perf::value(watched);
    CHECK(watchedMs >= 3.4f && watchedMs < 10.0f);  // 2.5 ms on this thread + 1 ms on the other
    // spikes: a frame over the threshold, with the watched zone that made it long
    perf::setSpikeThreshold(20.0f);
    const uint64_t spikesBefore = perf::spikeCount();
    perf::frame();
    {
        ME_PROFILE_SCOPE("Test watched zone");
        busyWait(25.0);
    }
    perf::frame();
    CHECK(perf::spikeCount() == spikesBefore + 1);
    perf::Spike spike[1];
    CHECK(perf::spikes(spike) == 1 && spike[0].frameMs > 20.0f && spike[0].zoneCount >= 1);
    bool cause = false;
    for (uint32_t i = 0; i < spike[0].zoneCount; ++i) cause |= spike[0].zones[i].metric == watched && spike[0].zones[i].ms >= 24.0f;
    CHECK(cause);
    perf::setSpikeThreshold(0);
    perf::unwatch("Test watched zone");
    CHECK(profiling::sink() == nullptr);  // no receiver left: zones cost one branch again
    perf::frame();
    CHECK(perf::value(watched) == 0.0f);
    // text and files
    const std::string line = perf::summary(100);
    CHECK(line.find("FPS") != std::string::npos && line.find("frame") != std::string::npos);
    const fs::path csv = fs::temp_directory_path() / "me_perf_test.csv";
    std::string error;
    CHECK(perf::writeCsv(csv, 20, &error));
    {
        std::ifstream in(csv);
        std::string header, row;
        std::getline(in, header);
        int rows = 0;
        while (std::getline(in, row)) ++rows;
        CHECK(header.find("\"Frame time (ms)\"") != std::string::npos && header.find("\"Test: values\"") != std::string::npos && rows == 20);
    }
    fs::remove(csv);
    // benchmark mode: every frame for a time, then the files
    const fs::path bench = fs::temp_directory_path() / "me_perf_bench.csv";
    fs::path benchSummary = bench;
    benchSummary.replace_extension(".summary.csv");
    perf::startBenchmark(0.05, bench);
    CHECK(perf::benchmarkRunning() && !perf::benchmarkFinished());
    int frames = 0;
    while (!perf::benchmarkFinished() && frames < 10000) {
        perf::set(m, frames);
        busyWait(1.0);
        perf::frame();
        ++frames;
    }
    CHECK(perf::benchmarkFinished() && frames >= 20);
    {
        std::ifstream in(bench);
        std::string header, row;
        std::getline(in, header);
        int rows = 0;
        while (std::getline(in, row)) ++rows;
        CHECK(rows >= frames - 2 && rows <= frames);  // the first frame starts it
        std::ifstream sumFile(benchSummary);
        std::string first, values;
        std::getline(sumFile, first);
        bool found = false;
        while (std::getline(sumFile, values)) found |= values.rfind("\"Test: values\"", 0) == 0;
        CHECK(first.rfind("metric,unit,group,average", 0) == 0 && found);
    }
    fs::remove(bench);
    fs::remove(benchSummary);
}

// ---------------------------------------------------------------- events

struct TestDamage {
    EntityId target = 0;
    int32_t amount = 0;
};
struct TestChain {
    int32_t depth = 0;
};

static void testEventBus() {
    EventBus bus;
    const std::vector<FieldDesc> damageFields = {ME_FIELD(TestDamage, target, UInt, None), ME_FIELD(TestDamage, amount, Int, None)};
    const int32_t dmg = bus.registerType<TestDamage>("Test.Damage", damageFields);
    const int32_t chain = bus.registerType<TestChain>("Test.Chain", {ME_FIELD(TestChain, depth, Int, None)});
    CHECK(dmg == 0 && chain == 1);
    CHECK(bus.registerType<TestDamage>("Test.Damage", damageFields) == dmg);  // same name, same layout: same type
    CHECK(bus.find("Test.Chain") == chain && bus.findHash(fnv1a32("Test.Damage")) == dmg);
    CHECK(bus.type(static_cast<uint32_t>(dmg)).layout.fields.size() == 2);

    // Deferred: nothing runs inside emit(); dispatch() delivers in emission order, and what a
    // subscriber emits comes after what was already queued, in the same dispatch.
    std::vector<std::string> order;
    int total = 0;
    bus.subscribe<TestDamage>([&](const TestDamage& e) {
        total += e.amount;
        order.push_back("dmg" + std::to_string(e.amount));
    }, "sum");
    bus.subscribe<TestChain>([&](const TestChain& e) {
        order.push_back("chain" + std::to_string(e.depth));
        if (e.depth < 3) bus.emit(TestChain{e.depth + 1});
    }, "chain");
    bus.emit(TestDamage{5, 10}, "test");
    bus.emit(TestChain{0});
    bus.emit(TestDamage{6, 1});
    CHECK(total == 0 && bus.pending() == 3 && *bus.pendingCounter() == 3);
    CHECK(bus.dispatch() == 6);
    CHECK(total == 11);
    CHECK((order == std::vector<std::string>{"dmg10", "chain0", "dmg1", "chain1", "chain2", "chain3"}));
    CHECK(bus.pending() == 0 && *bus.pendingCounter() == 0);
    CHECK(bus.dispatch() == 0);

    // Pull: every reader sees each event once; events stay readable for this and the next frame.
    const EventChannelView* ch = bus.channel(static_cast<uint32_t>(dmg));
    CHECK(ch && ch->count == 2 && ch->stride == sizeof(TestDamage));
    auto readNew = [&](uint64_t& cursor) {
        std::vector<int> out;
        for (uint64_t seq = std::max(cursor, ch->firstSeq); seq < ch->firstSeq + ch->count; ++seq)
            out.push_back(reinterpret_cast<const TestDamage*>(ch->data)[seq - ch->firstSeq].amount);
        cursor = ch->firstSeq + ch->count;
        return out;
    };
    uint64_t early = 0;
    CHECK((readNew(early) == std::vector<int>{10, 1}));
    bus.endFrame();
    CHECK(ch->count == 2);  // still there during the next frame
    bus.emit(TestDamage{7, 3});
    CHECK((readNew(early) == std::vector<int>{3}));  // only what is new for this reader
    uint64_t late = 0;
    CHECK(readNew(late).size() == 3);  // a reader that starts now gets everything still kept
    bus.endFrame();
    CHECK(ch->count == 1 && reinterpret_cast<const TestDamage*>(ch->data)[0].amount == 3);
    CHECK(total == 14);  // endFrame() dispatched the last one
    bus.endFrame();
    CHECK(ch->count == 0 && bus.frame() == 3);

    // Unsubscribing inside a callback; a subscriber added during dispatch starts with the next event.
    int once = 0, added = 0;
    EventBus::SubscriptionId onceId = 0;
    onceId = bus.subscribe<TestChain>([&](const TestChain&) {
        ++once;
        bus.unsubscribe(onceId);
        bus.subscribe<TestChain>([&](const TestChain&) { ++added; }, "added");
    }, "once");
    bus.emit(TestChain{10});
    bus.emit(TestChain{10});
    bus.dispatch();
    CHECK(once == 1 && added == 1);

    // A throwing subscriber does not stop the others (and nothing escapes dispatch()).
    int after = 0;
    bus.subscribe<TestDamage>([](const TestDamage&) { throw std::runtime_error("boom"); }, "thrower");
    bus.subscribe<TestDamage>([&](const TestDamage&) { ++after; }, "after");
    setLogSink([](LogLevel, std::string_view) {});
    bus.emit(TestDamage{1, 1});
    bus.dispatch();
    setLogSink(nullptr);
    CHECK(after == 1);

    // Tracing (the editor's Events window): source, handler count, capacity.
    bus.setTracing(true, 16);
    bus.emit(TestDamage{2, 2}, "Tester");
    CHECK(bus.trace().size() == 1 && !bus.trace().back().dispatched && std::string(bus.trace().back().source) == "Tester");
    setLogSink([](LogLevel, std::string_view) {});
    bus.dispatch();
    setLogSink(nullptr);
    CHECK(bus.trace().back().dispatched && bus.trace().back().handlers == 3);  // sum, thrower, after
    for (int i = 0; i < 40; ++i) bus.emit(TestChain{100});
    CHECK(bus.trace().size() == 16);
    size_t readers = 0, handlers = 0;
    bus.addReader(static_cast<uint32_t>(dmg), "Hud (Read)");
    bus.forEachSubscriber([&](const EventBus::Subscriber& sub) { ++(sub.reader ? readers : handlers); });
    CHECK(readers == 1 && handlers == 5);  // sum, chain, added, thrower, after
    bus.setTracing(false);
    bus.endFrame();

    // A changed layout (hot reload) keeps the index and drops the queued events of the old one.
    const int before = total;
    bus.emit(TestDamage{3, 3});
    ComponentDesc bigger;
    bigger.name = "Test.Damage";
    bigger.size = 16;
    CHECK(bus.registerType(bigger) == dmg);
    CHECK(bus.channel(static_cast<uint32_t>(dmg))->count == 0 && bus.channel(static_cast<uint32_t>(dmg))->stride == 16);
    bus.dispatch();
    CHECK(total == before);

    // Two subscribers that keep emitting each other's event are cut off (and the rest waits).
    EventBus loop;
    loop.registerType<TestChain>("Test.Loop");
    size_t calls = 0;
    loop.subscribe<TestChain>([&](const TestChain& e) {
        ++calls;
        loop.emit(TestChain{e.depth + 1});
    }, "forever");
    loop.emit(TestChain{0});
    setLogSink([](LogLevel, std::string_view) {});
    CHECK(loop.dispatch() == EventBus::kMaxEmittedPerDispatch + 1);
    setLogSink(nullptr);
    CHECK(calls == EventBus::kMaxEmittedPerDispatch + 1 && loop.pending() == 1);

    // However many events a tick emitted, they are all delivered.
    EventBus busy;
    busy.registerType<TestDamage>("Test.Busy");
    size_t delivered = 0;
    busy.subscribe<TestDamage>([&](const TestDamage&) { ++delivered; }, "busy");
    const size_t many = EventBus::kMaxEmittedPerDispatch * 2 + 5;
    for (size_t i = 0; i < many; ++i) busy.emit(TestDamage{1, 1});
    CHECK(busy.dispatch() == many && delivered == many && busy.pending() == 0);
}

// Hosts dispatch what gameplay emits during the tick and end the event frame.
static void testEventsInHosts() {
    demo::NativeDemoModule module({.npcCount = 10, .areaSize = 50.0f});
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession session(module, ps);
    CHECK(session.start());
    EventBus& server = session.server().defaultInstance()->world().events();
    const int32_t type = server.registerType<TestDamage>("Test.Damage");
    int received = 0;
    server.subscribe<TestDamage>([&](const TestDamage& e) { received += e.amount; }, "test");
    server.emit(TestDamage{1, 7});
    const uint64_t frame = server.frame();
    for (int i = 0; i < 10; ++i) session.update(1.0f / 60.0f);  // > 1 server tick
    CHECK(received == 7);
    CHECK(server.frame() > frame);
    CHECK(server.channel(static_cast<uint32_t>(type))->count == 0);  // dropped after two ticks

    EventBus& client = session.client(0).world().events();
    const uint64_t clientFrame = client.frame();
    session.update(1.0f / 60.0f);
    CHECK(client.frame() == clientFrame + 1);  // one event frame per client frame
}

// A package built outside the engine against its SDK (build.bat test builds
// tests/sdk_project/Packages/com.example.hello into <project>/Library/PackageBuilds): the
// engine finds it in the project, loads its library and the package adds its component.
// ClientOnly entities of a scene (cameras, ...) are not created on the server; every client makes
// its own copy with a local id. Through a whole play session too.
static void testSceneLayers() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    World edit(reg);
    const EntityId ground = edit.create();  // replicated
    edit.add<Transform>(ground);
    const EntityId camera = edit.create();  // ClientOnly
    edit.add<Transform>(camera)->position = {0, 5, 10};
    edit.add<Camera>(camera)->priority = 2;
    edit.add(reg.idOf(kClientOnlyName), camera);
    const EntityId wall = edit.create();  // Static with a collider: the server needs it
    edit.add<Transform>(wall)->position = {3, 0, 0};
    edit.add<Collider>(wall)->size = {1, 4, 8};
    edit.add(reg.idOf(kStaticName), wall);
    const EntityId tree = edit.create();  // Static decoration: clients only
    edit.add<Transform>(tree)->position = {6, 0, 0};
    edit.add<Model>(tree);
    edit.add(reg.idOf(kStaticName), tree);
    const EntityId spawner = edit.create();  // ServerOnly wins over Static
    edit.add<Transform>(spawner);
    edit.add(reg.idOf(kServerOnlyName), spawner);
    edit.add(reg.idOf(kStaticName), spawner);
    const nlohmann::json scene = scene::saveWorld(edit, true);
    CHECK(scene["entities"].size() == 5);
    CHECK(sceneLayer(scene["entities"][0]) == SceneLayer::Replicated);
    CHECK(sceneLayer(scene["entities"][1]) == SceneLayer::ClientOnly);
    CHECK(sceneLayer(scene["entities"][2]) == SceneLayer::Static);
    CHECK(sceneLayer(scene["entities"][3]) == SceneLayer::Static);
    CHECK(sceneLayer(scene["entities"][4]) == SceneLayer::ServerOnly);

    World server(reg);
    std::vector<EntityId> created;
    CHECK(scene::loadWorld(server, serverPart(scene, reg), &created, nullptr, true));
    CHECK(created.size() == 3);  // ground, wall (collides), spawner
    CHECK(server.alive(ground) && server.alive(wall) && server.alive(spawner));
    CHECK(!server.alive(camera) && !server.alive(tree));

    World client(reg);
    client.useLocalIdRange();
    std::vector<std::string> warnings;
    const std::vector<EntityId> local = loadClientPart(client, scene, &warnings);
    CHECK(local.size() == 3);  // camera, wall, tree
    CHECK(warnings.empty());
    bool allLocal = true;
    for (EntityId e : local) allLocal &= e >= kFirstLocalEntity;  // never collides with the server's ids
    CHECK(allLocal);
    CHECK(client.entitiesWith(reg.idOf(kCameraName)).size() == 1);
    CHECK(client.entitiesWith(reg.idOf(kColliderName)).size() == 1);
    CHECK(client.entitiesWith(reg.idOf(kModelName)).size() == 1);
    CHECK(client.entitiesWith(reg.idOf(kServerOnlyName)).empty());
    if (local.size() == 3) {
        CHECK(client.get<Camera>(local[0]) && client.get<Camera>(local[0])->priority == 2);
        CHECK(client.get<Transform>(local[0]) && client.get<Transform>(local[0])->position.z == 10.0f);
    }

    // A component a client does not know (server data) on a static entity is skipped silently.
    nlohmann::json withServerData = scene;
    withServerData["entities"][2]["components"]["Game.Server.LootTable"] = {{"Rolls", 3}};
    withServerData["entities"][1]["components"]["Game.Server.Unknown"] = {{"X", 1}};
    World client2(reg);
    client2.useLocalIdRange();
    warnings.clear();
    CHECK(loadClientPart(client2, withServerData, &warnings).size() == 3);
    CHECK(warnings.size() == 1);  // only the ClientOnly entity's unknown component is worth a warning

    // A play session: the server without the camera and the decoration, every client with its own
    // copies of both, and nothing static arrives through replication.
    struct SceneModule : IGameModule {
        const char* name() const override { return "scene"; }
        bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
            registerNetComponents(c);
            registerRenderComponents(c);
            registerPhysicsComponents(c);
            return true;
        }
        std::unique_ptr<IServerListener> createServerListener(MapInstance&) override { return std::make_unique<IServerListener>(); }
        std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    } module;
    PlaySettings settings;
    settings.clientCount = 2;
    settings.maps = {PlayMap::fromScene("Main", scene.dump())};
    PlaySession session(module, settings);
    CHECK(session.start());
    if (session.running()) {
        const ComponentId cameraId = session.components().idOf(kCameraName);
        const ComponentId colliderId = session.components().idOf(kColliderName);
        const ComponentId modelId = session.components().idOf(kModelName);
        CHECK(session.server().defaultInstance()->world().entitiesWith(cameraId).empty());
        CHECK(session.server().defaultInstance()->world().entitiesWith(modelId).empty());           // decoration stays on clients
        CHECK(session.server().defaultInstance()->world().entitiesWith(colliderId).size() == 1);   // the wall collides on the server
        for (int i = 0; i < session.clientCount(); ++i) {
            const auto& cams = session.client(i).world().entitiesWith(cameraId);
            CHECK(cams.size() == 1 && cams[0] >= kFirstLocalEntity);
        }
        for (int i = 0; i < 30; ++i) session.update(1.0f / 30.0f);
        for (int i = 0; i < session.clientCount(); ++i) {
            World& cw = session.client(i).world();
            CHECK(cw.entitiesWith(cameraId).size() == 1);  // replication leaves it alone
            const auto& walls = cw.entitiesWith(colliderId);
            CHECK(walls.size() == 1 && walls[0] >= kFirstLocalEntity);  // its own copy, not a replicated one
            CHECK(!session.server().defaultInstance()->knows(session.client(i).id(), wall));
            CHECK(!cw.alive(spawner));
        }
    }
}

// ---------------------------------------------------------------- interest management, sleeping cells

static void testStructuralChanges() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    reg.finalize();
    World w(reg);
    const EntityId a = w.create();  // before tracking: not reported
    CHECK(w.takeStructuralChanges().empty());
    w.trackStructuralChanges(true);
    const EntityId b = w.create();
    w.add<Transform>(b);
    w.add<Transform>(b);  // already there: no change
    std::vector<EntityId> changes = w.takeStructuralChanges();
    CHECK(changes.size() == 1 && changes[0] == b);
    w.get<Transform>(b)->position.x = 5.0f;  // field writes are not structural
    CHECK(w.takeStructuralChanges().empty());
    w.setOwner(a, 3);
    w.setOwner(a, 3);  // same owner: no change
    w.destroy(b);
    changes = w.takeStructuralChanges();
    CHECK(changes.size() == 2 && std::count(changes.begin(), changes.end(), a) == 1 && std::count(changes.begin(), changes.end(), b) == 1);
    w.add<Static>(a);
    w.remove(reg.idOf(kStaticName), a);
    changes = w.takeStructuralChanges();
    CHECK(changes.size() == 1 && changes[0] == a);

    // forEachWith: every entity with the component, with its data
    World v(reg);
    for (int i = 0; i < 5; ++i) v.add<Transform>(v.create())->position.x = static_cast<float>(i);
    float sum = 0;
    size_t count = 0;
    v.forEachWith(reg.id<Transform>(), [&](EntityId e, const void* data) {
        sum += static_cast<const Transform*>(data)->position.x;
        count += v.alive(e) ? 1 : 0;
    });
    CHECK(count == 5 && sum == 10.0f);
}

static void testInterestGrid() {
    InterestGrid grid(32.0f);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> place(-500.0f, 500.0f), step(-3.0f, 3.0f);
    std::vector<Vec3> pos(400);
    for (size_t i = 0; i < pos.size(); ++i) {
        pos[i] = {place(rng), 0.0f, place(rng)};
        grid.update(static_cast<EntityId>(i + 1), pos[i]);
    }
    CHECK(grid.size() == pos.size());
    size_t updates = 0, mismatches = 0;
    for (int frame = 0; frame < 60; ++frame) {
        for (size_t i = 0; i < pos.size(); ++i) {
            pos[i].x += step(rng);
            pos[i].z += step(rng);
            if (grid.contains(static_cast<EntityId>(i + 1))) {
                grid.update(static_cast<EntityId>(i + 1), pos[i]);
                ++updates;
            }
        }
        if (frame % 10 == 0) grid.remove(static_cast<EntityId>(frame + 1));  // some leave
        const Vec3 center{place(rng), 0.0f, place(rng)};
        const float radius = 120.0f;
        std::vector<EntityId> found;
        grid.query(center, radius, [&](EntityId e, float, float) { found.push_back(e); });
        std::sort(found.begin(), found.end());
        std::vector<EntityId> expected;
        for (size_t i = 0; i < pos.size(); ++i) {
            const EntityId e = static_cast<EntityId>(i + 1);
            const float dx = pos[i].x - center.x, dz = pos[i].z - center.z;
            if (grid.contains(e) && dx * dx + dz * dz <= radius * radius) expected.push_back(e);
        }
        if (found != expected) ++mismatches;
    }
    CHECK(mismatches == 0);
    CHECK(grid.size() == pos.size() - 6);
    // Incremental: entities change cells only when they cross a border (a few percent of the moves).
    std::printf("  %zu updates, %llu cell changes\n", updates, static_cast<unsigned long long>(grid.cellChanges()));
    CHECK(grid.cellChanges() > 0 && grid.cellChanges() < updates / 5);
}

static void testSimulationCells() {
    SimulationSettings s;
    s.cellSize = 100.0f;
    s.sleepDelay = 5.0f;
    s.farTickInterval = 4;
    SimulationCells cells(s, 150.0f);  // wake radius: 150 + 100
    cells.update({}, 0.0);
    CHECK(cells.lod({0, 0, 0}) == SimulationLod::Asleep && cells.awakeCount() == 0);
    cells.update({{10, 0, 10}}, 1.0);
    CHECK(cells.lod({50, 0, 50}) == SimulationLod::Near);
    CHECK(cells.lod({220, 0, 0}) == SimulationLod::Far);     // cell 2: 190 m away, awake but unseen
    CHECK(cells.lod({420, 0, 0}) == SimulationLod::Asleep);  // cell 4: beyond the wake radius
    bool wokeOrigin = false;
    for (const CellWoke& w : cells.woke())
        if (w.cellX == 0 && w.cellZ == 0) wokeOrigin = std::abs(w.sleptSeconds - 1.0f) < 1e-4f && w.center.x == 50.0f;
    CHECK(wokeOrigin);
    int ticks = 0;
    for (Tick t = 0; t < 8; ++t) ticks += cells.shouldTick({220, 0, 0}, 7, t) ? 1 : 0;
    CHECK(ticks == 2);  // far: every 4th tick
    CHECK(cells.shouldTick({50, 0, 50}, 7, 3) && !cells.shouldTick({420, 0, 0}, 7, 0));

    cells.update({{5000, 0, 0}}, 2.0);  // the player left: still awake for a while
    CHECK(cells.lod({50, 0, 50}) == SimulationLod::Far);
    CHECK(!cells.woke().empty());  // around the new position
    cells.update({{5000, 0, 0}}, 7.5);
    CHECK(cells.lod({50, 0, 50}) == SimulationLod::Asleep);
    cells.update({{10, 0, 10}}, 10.0);
    float slept = -1;
    for (const CellWoke& w : cells.woke())
        if (w.cellX == 0 && w.cellZ == 0) slept = w.sleptSeconds;
    CHECK(std::abs(slept - 2.5f) < 1e-3f);

    s.sleep = false;
    SimulationCells off(s, 150.0f);
    off.update({}, 0.0);
    CHECK(off.lod({10000, 0, 0}) == SimulationLod::Near && off.woke().empty());
}

// Per-entity view distance (Relevance) and the incremental index in a play session.
class RelevanceTestModule final : public IGameModule {
public:
    const char* name() const override { return "relevance-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        registerNetComponents(c);  // Relevance, Static (a session without packages has none)
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, RelevanceTestModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            auto make = [&](Vec3 p, float radius) {
                const EntityId e = w.create();
                w.add<Transform>(e)->position = p;
                if (radius > 0) w.add<Relevance>(e)->radius = radius;
                return e;
            };
            m_.near = make({50, 0, 0}, 0);         // within the view distance (120 m)
            m_.landmark = make({400, 0, 0}, 500);  // far, but seen from 500 m
            m_.pebble = make({0, 0, 60}, 30);      // close, but only seen from 30 m
            m_.away = make({0, 0, 300}, 0);        // too far
        }
        void onClientConnected(ClientId c) override {
            World& w = s_.world();
            const EntityId e = w.create();
            w.add<Transform>(e);
            w.setOwner(e, c);
            s_.setViewer(c, e);
        }

    private:
        MapInstance& s_;
        RelevanceTestModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    EntityId near = kInvalidEntity, landmark = kInvalidEntity, pebble = kInvalidEntity, away = kInvalidEntity;
};

static void testRelevance() {
    RelevanceTestModule module;
    PlaySettings ps;
    ps.server.interestRadius = 120.0f;
    PlaySession session(module, ps);
    CHECK(session.start());
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) session.update(1.0f / 30.0f);
    };
    run(30);
    MapInstance& server = *session.server().defaultInstance();
    const ClientId c = session.client(0).id();
    CHECK(server.knows(c, module.near));
    CHECK(server.knows(c, module.landmark));
    CHECK(!server.knows(c, module.pebble));
    CHECK(!server.knows(c, module.away));
    CHECK(session.client(0).world().alive(module.landmark));

    // Radii are plain fields: a change is noticed without any structural change.
    server.world().get<Relevance>(module.pebble)->radius = 100.0f;
    run(10);
    CHECK(server.knows(c, module.pebble));
    // Leaving and coming back through the grid.
    server.world().get<Transform>(module.near)->position = {1000, 0, 0};
    run(10);
    CHECK(!server.knows(c, module.near) && !session.client(0).world().alive(module.near));
    server.world().get<Transform>(module.near)->position = {30, 0, 0};
    run(10);
    CHECK(server.knows(c, module.near));
    // Static at run time: taken out of replication.
    server.world().add<Static>(module.near);
    run(10);
    CHECK(!server.knows(c, module.near) && !session.client(0).world().alive(module.near));
    CHECK(!server.interest().contains(module.near));
}

// NPC characters stand still in sleeping cells; CellWoke is emitted when a player comes.
class SleepTestModule final : public IGameModule {
public:
    const char* name() const override { return "sleep-test"; }
    bool registerTypes(ComponentRegistry&, RpcRegistry&) override { return true; }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, SleepTestModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            addBox(w, {0, -1, 0}, {400, 1, 400}, BodyMotion::Static, false);
            addBox(w, {3000, -1, 0}, {400, 1, 400}, BodyMotion::Static, false);
            auto npc = [&](Vec3 p) {
                const EntityId e = w.create();
                w.add<Transform>(e)->position = p;
                *w.add<CharacterController>(e) = CharacterController{};
                w.get<CharacterController>(e)->move = {1, 0, 0};
                return e;
            };
            m_.awakeNpc = npc({5, 0, 5});
            m_.sleepingNpc = npc({3000, 0, 0});
        }
        void onClientConnected(ClientId c) override {
            World& w = s_.world();
            const EntityId e = w.create();
            w.add<Transform>(e)->position = {0, 0, -5};
            w.setOwner(e, c);
            s_.setViewer(c, e);
            m_.viewer = e;
        }

    private:
        MapInstance& s_;
        SleepTestModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    EntityId awakeNpc = kInvalidEntity, sleepingNpc = kInvalidEntity, viewer = kInvalidEntity;
};

static void testSleepingCells() {
    SleepTestModule module;
    PlaySettings ps;
    PackageSet modules;  // physics on
    modules.load(ProjectSettings{}, kContextServer | kContextClient);
    PlaySession session(module, ps, &modules);
    CHECK(session.start());
    auto run = [&](float seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i) session.update(1.0f / 60.0f);
    };
    run(2.0f);
    World& w = session.server().defaultInstance()->world();
    const Vec3 a = w.get<Transform>(module.awakeNpc)->position, b = w.get<Transform>(module.sleepingNpc)->position;
    std::printf("  awake NPC walked %.2f m, sleeping NPC %.2f m\n", a.x - 5.0f, b.x - 3000.0f);
    CHECK(a.x > 6.0f);                     // walked
    CHECK(b.x == 3000.0f && b.y == 0.0f);  // did not move at all (not even fall)
    const int32_t woke = w.events().find(kCellWokeName);
    CHECK(woke >= 0);
    if (woke < 0) return;
    const uint64_t emitted = w.events().type(static_cast<uint32_t>(woke)).stats.emitted;
    CHECK(emitted > 0);
    // The player goes there: that cell wakes up (CellWoke) and its NPC starts walking.
    w.get<Transform>(module.viewer)->position = {2990, 0, 0};
    run(1.0f);
    CHECK(w.get<Transform>(module.sleepingNpc)->position.x > 3000.5f);
    CHECK(w.events().type(static_cast<uint32_t>(woke)).stats.emitted > emitted);
}

// Replication fingerprint: a deterministic session (the native demo: 200 wandering NPCs, abilities,
// damage RPCs; 3 clients 60 ms away) puts exactly these bytes on the wire. It caught nothing when the
// server was split into ServerHost + MapInstance (the same bytes as before); a change of the numbers
// means the wire format or replication changed: make sure that was intended, then update them.
struct ReplicationFingerprint {
    uint64_t reliableBytes, unreliableBytes, snapshotsSent, snapshotsTruncated;
    uint64_t clientBytes[3], applied[3], discarded[3];
    size_t entities[3];
};

static ReplicationFingerprint runReplicationFingerprint() {
    demo::NativeDemoModule module;
    PlaySettings ps;
    ps.clientCount = 3;
    ps.network = {.latencyMs = 60};  // no jitter or loss: nothing depends on the order packets are sent in
    ps.server.snapshotBudgetBytes = 800;
    ps.seed = 99;
    PlaySession session(module, ps);
    ReplicationFingerprint f{};
    if (!session.start()) return f;
    for (int i = 0; i < 60 * 8; ++i) session.update(1.0f / 60.0f);
    const auto& s = session.server().defaultInstance()->stats();
    f.reliableBytes = s.reliableBytes;
    f.unreliableBytes = s.unreliableBytes;
    f.snapshotsSent = s.snapshotsSent;
    f.snapshotsTruncated = s.snapshotsTruncated;
    for (int i = 0; i < 3; ++i) {
        f.clientBytes[i] = session.client(i).stats().bytesReceived;
        f.applied[i] = session.client(i).stats().snapshotsApplied;
        f.discarded[i] = session.client(i).stats().snapshotsDiscarded;
        f.entities[i] = session.client(i).world().entityCount();
    }
    return f;
}

static void testReplicationFingerprint() {
    const ReplicationFingerprint a = runReplicationFingerprint(), b = runReplicationFingerprint();
    std::printf("  REGRESSION %llu %llu %llu %llu", (unsigned long long)a.reliableBytes, (unsigned long long)a.unreliableBytes,
                (unsigned long long)a.snapshotsSent, (unsigned long long)a.snapshotsTruncated);
    for (int i = 0; i < 3; ++i)
        std::printf(" | %llu %llu %llu %zu", (unsigned long long)a.clientBytes[i], (unsigned long long)a.applied[i],
                    (unsigned long long)a.discarded[i], a.entities[i]);
    std::printf("\n");
    CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);  // deterministic
    // Protocol 3: joining waits for Ready (one round trip later than protocol 2: 151 snapshots instead
    // of 154) and every unreliable message starts with the map epoch.
    // Protocol 4: Welcome carries the account; play mode clients connect on their first update (once they
    // have a credential), one frame later than before: 150 snapshots instead of 151.
    // Transform rotation as a quaternion: the demo's NPCs turn every tick, which now costs 32 bits
    // ("smallest three") instead of a 12-bit yaw; spawns are smaller (no reliable pitch / roll).
    // Protocol 9 (crowds, docs/design/crowd-replication.md): numeric fields as differences to confirmed values and the
    // distance-based send rate halve the unreliable bytes (120857 before).
    // Protocol 10: positions are quantized in doubles (a bigger world needs more than a float's 24 bits), so a few round
    // to the neighboring 2 mm step: two clients' deltas moved by a byte. The format of this game's traffic is the same.
    const ReplicationFingerprint before{2704, 60473, 456, 0, {21696, 22537, 18101}, {150, 150, 150}, {0, 0, 0}, {15, 21, 15}};
#ifndef __EMSCRIPTEN__
    CHECK(std::memcmp(&a, &before, sizeof(a)) == 0);
#else
    // The web build's C library computes the demo NPCs' circles (std::sin / std::cos) a last bit differently, so a
    // few quantized positions differ and the deltas take a few bytes more or less; the format is the same.
    (void)before;
#endif
}

// ---------------------------------------------------------------- crowds (docs/design/crowd-replication.md)

// Numeric fields as differences to a confirmed value: the same bits as the full encoding gives, fewer of them, angles the
// short way round, and a difference to a value the client does not have is skipped without losing the stream.
static void testDeltaFields() {
    struct D {
        int32_t i;
        uint64_t u;
        float q;
        float a;
        Vec3 p;
        float raw;
    };
    ComponentRegistry reg;
    CHECK(reg.add<D>("T.Delta", {ME_FIELD(D, i, Int, Unreliable), ME_FIELD(D, u, UInt, Unreliable), ME_FIELD_Q(D, q, Float, Unreliable, 16, -100.0f, 100.0f),
                                 ME_FIELD_ANGLE(D, a, Float, Unreliable, 24), ME_FIELD_Q(D, p, Vec3, Unreliable, 24, -kWorldExtent, kWorldExtent),
                                 ME_FIELD(D, raw, Float, Unreliable)}));
    reg.finalize();
    const ComponentDesc& desc = reg.get(reg.idOf("T.Delta"));
    // bit for bit, field by field (memcmp of the whole struct would compare its padding too, which the web build's
    // compiler does not zero)
    const auto same = [](const D& x, const D& y) {
        return std::memcmp(&x.i, &y.i, sizeof(x.i)) == 0 && std::memcmp(&x.u, &y.u, sizeof(x.u)) == 0 && std::memcmp(&x.q, &y.q, sizeof(x.q)) == 0 &&
               std::memcmp(&x.a, &y.a, sizeof(x.a)) == 0 && std::memcmp(&x.p, &y.p, sizeof(x.p)) == 0 && std::memcmp(&x.raw, &y.raw, sizeof(x.raw)) == 0;
    };
    CHECK(proto::deltaLaneCount(desc) == 7);  // i, u, q, a, p x 3; raw floats are sent as they are
    const uint64_t all = desc.allFieldsMask();
    const D before{1000000, 5000000000ull, 12.3f, kPi - 0.0001f, {1000.0f, 2.0f, -3000.0f}, 1.5f};
    const D after{1000003, 5000000007ull, 12.31f, -kPi + 0.0001f, {1000.25f, 2.0f, -3000.5f}, 2.5f};

    // tick 10: in full, recorded by the client
    proto::DeltaHistory history;
    BitWriter full;
    CHECK(proto::writeSnapshotFields(full, desc, reinterpret_cast<const uint8_t*>(&before), all, {}) == 0);
    D seen{};
    uint64_t missing = 0;
    {
        BitReader r(full.bytes());
        CHECK(proto::readSnapshotFields(r, desc, reinterpret_cast<uint8_t*>(&seen), all, 10, &history, true, &missing) && missing == 0);
    }
    D expected{};  // what the old full encoding gives
    {
        BitWriter w;
        proto::writeFields(w, desc, reinterpret_cast<const uint8_t*>(&before), all);
        BitReader r(w.bytes());
        CHECK(proto::readFields(r, desc, reinterpret_cast<uint8_t*>(&expected), all));
    }
    CHECK(same(seen, expected));

    // tick 14: differences to tick 10 (the server's acked copy holds the raw values it sent then); the angle crossed
    // from +pi to -pi: a small difference the short way round
    const Tick fieldTicks[6] = {10, 10, 10, 10, 10, 10};
    BitWriter delta;
    CHECK(proto::writeSnapshotFields(delta, desc, reinterpret_cast<const uint8_t*>(&after), all, {reinterpret_cast<const uint8_t*>(&before), fieldTicks, 14}) == 5);
    delta.writeBits(0x2A, 6);  // whatever follows must still be read right
    BitWriter afterFull;
    proto::writeSnapshotFields(afterFull, desc, reinterpret_cast<const uint8_t*>(&after), all, {});
    std::printf("  one component: %zu bits in full, %zu as differences\n", afterFull.bitCount(), delta.bitCount() - 6);
    CHECK(delta.bitCount() - 6 < afterFull.bitCount() * 2 / 3);
    {
        BitReader r(delta.bytes());
        D now = seen;
        CHECK(proto::readSnapshotFields(r, desc, reinterpret_cast<uint8_t*>(&now), all, 14, &history, true, &missing) && missing == 0);
        CHECK(r.readBits(6) == 0x2A);
        D want{};
        BitWriter w;
        proto::writeFields(w, desc, reinterpret_cast<const uint8_t*>(&after), all);
        BitReader rf(w.bytes());
        CHECK(proto::readFields(rf, desc, reinterpret_cast<uint8_t*>(&want), all));
        CHECK(same(now, want));  // bit for bit what the full encoding gives
        CHECK(now.i == 1000003 && now.u == 5000000007ull && std::abs(now.a - (-kPi + 0.0001f)) < 1e-5f);
    }
    // a client without tick 10 (another history): those fields are left alone and reported, the rest is read
    {
        proto::DeltaHistory empty;
        BitReader r(delta.bytes());
        D now{};
        missing = 0;
        CHECK(proto::readSnapshotFields(r, desc, reinterpret_cast<uint8_t*>(&now), all, 14, &empty, true, &missing));
        CHECK(missing == (all & ~(uint64_t{1} << 5)) && now.raw == 2.5f && now.i == 0);
        CHECK(r.readBits(6) == 0x2A);
    }
    // a baseline older than the window: in full
    const Tick old[6] = {1, 1, 1, 1, 1, 1};
    BitWriter tooOld;
    CHECK(proto::writeSnapshotFields(tooOld, desc, reinterpret_cast<const uint8_t*>(&after), all, {reinterpret_cast<const uint8_t*>(&before), old, 1 + proto::kDeltaWindow}) == 0);
    // malformed: an age of 0
    BitWriter bad;
    bad.writeBool(true);
    bad.writeBits(0, proto::kDeltaAgeBits);
    bad.writeBits(0, 8);
    BitReader r(bad.bytes());
    D sink{};
    CHECK(!proto::readSnapshotFields(r, desc, reinterpret_cast<uint8_t*>(&sink), 1, 20, &history, true, &missing));
}

namespace {
struct CrowdHot {
    int32_t count = 0;
};
struct CrowdCold {
    int32_t count = 0;
};
// A crowd around a player who stands still: NPCs walking in circles at every distance up to the view distance.
class CrowdModule final : public IGameModule {
public:
    const char* name() const override { return "crowd-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        c.add<CrowdHot>("T.CrowdHot", {ME_FIELD(CrowdHot, count, Int, Unreliable)});
        c.add<CrowdCold>("T.CrowdCold", {ME_FIELD(CrowdCold, count, Int, Unreliable)});
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, CrowdModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            std::mt19937 rng(7);
            std::uniform_real_distribution<float> unit(0.0f, 1.0f);
            for (int i = 0; i < m_.count; ++i) {
                const EntityId e = w.create();
                Npc npc{e, 5.0f + 105.0f * std::sqrt(unit(rng)), unit(rng) * 2 * kPi, 1.5f / (5.0f + 10.0f * unit(rng))};
                npcs_.push_back(npc);
                w.add<Transform>(e)->position = place(npc, 0.0f);
                if (m_.counters) {
                    if (i % 2) w.add<CrowdHot>(e);
                    else w.add<CrowdCold>(e);
                }
            }
        }
        void onClientConnected(ClientId c) override {
            const EntityId e = s_.world().create();
            s_.world().add<Transform>(e);
            s_.world().setOwner(e, c);
            s_.setViewer(c, e);
        }
        void onTick(float dt) override {
            if (!m_.moving) return;
            time_ += dt;
            World& w = s_.world();
            for (const Npc& npc : npcs_) {
                Transform* t = w.get<Transform>(npc.entity);
                t->position = place(npc, time_);
                t->rotation = quatFromYawPitchRoll(npc.phase + npc.speed * time_);
                if (auto* hot = w.get<CrowdHot>(npc.entity)) ++hot->count;
                if (auto* cold = w.get<CrowdCold>(npc.entity)) ++cold->count;
            }
        }

    private:
        struct Npc {
            EntityId entity;
            float radius, phase, speed;
        };
        static Vec3 place(const Npc& n, float t) {
            const float a = n.phase + n.speed * t;
            return {n.radius * std::cos(a), 0.0f, n.radius * std::sin(a)};
        }
        MapInstance& s_;
        CrowdModule& m_;
        std::vector<Npc> npcs_;
        float time_ = 0.0f;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    int count = 300;
    bool counters = false;
    bool moving = true;
};

struct CrowdRun {
    uint64_t unreliableBytes = 0, deltaFields = 0, deferred = 0, truncated = 0;
    size_t mismatches = 0, known = 0;
    float stalledFrames = 0.0f;  // share of frames in which a far NPC stood still on the client while it walked
    double hotLag = 0.0, coldLag = 0.0;  // ticks the counters are behind on the client, on average
    float tickMs = 0.0f;                 // the server's tick while the crowd walked (smoothed)
};

CrowdRun runCrowd(bool deltas, uint32_t farInterval, uint32_t budget, bool counters, float hotPriority) {
    CrowdModule module;
    module.counters = counters;
    PlaySettings ps;
    ps.clientCount = 1;
    ps.network = {.latencyMs = 50};
    ps.server.snapshotBudgetBytes = budget;
    ps.server.crowd.deltaCompression = deltas;
    ps.server.crowd.farSendInterval = farInterval;
    if (hotPriority != 1.0f) ps.server.crowd.priorities = {{"T.CrowdHot", hotPriority}};
    ps.seed = 5;
    PlaySession session(module, ps);
    CrowdRun run;
    if (!session.start()) return run;
    const float dt = 1.0f / 60.0f;
    MapInstance& server = *session.server().defaultInstance();
    World& sw = server.world();
    ClientHost& client = session.client(0);
    // a far NPC (about 100 m away) to watch on the client
    EntityId far = kInvalidEntity;
    for (EntityId e : sw.entitiesWith(sw.registry().idOf(kTransformName)))
        if (const auto* t = sw.get<Transform>(e); t && std::sqrt(t->position.x * t->position.x + t->position.z * t->position.z) > 95.0f) {
            far = e;
            break;
        }
    Vec3 last{};
    int frames = 0, stalled = 0;
    uint64_t lagSamples = 0;
    for (int i = 0; i < 60 * 8; ++i) {
        session.update(dt);
        Transform seen;
        if (i > 60 * 3 && client.sampleTransform(far, seen)) {
            ++frames;
            if (distanceSq(seen.position, last) < 1e-8f) ++stalled;
            last = seen.position;
        }
        if (counters && i > 60 * 3 && i % 10 == 0) {
            for (EntityId e : sw.entitiesWith(sw.registry().idOf("T.CrowdHot")))
                if (const auto* c = client.world().get<CrowdHot>(e)) run.hotLag += sw.get<CrowdHot>(e)->count - c->count, ++lagSamples;
            for (EntityId e : sw.entitiesWith(sw.registry().idOf("T.CrowdCold")))
                if (const auto* c = client.world().get<CrowdCold>(e)) run.coldLag += sw.get<CrowdCold>(e)->count - c->count;
        }
    }
    if (lagSamples) run.hotLag /= static_cast<double>(lagSamples), run.coldLag /= static_cast<double>(lagSamples);
    run.stalledFrames = frames ? static_cast<float>(stalled) / static_cast<float>(frames) : 1.0f;
    run.tickMs = server.stats().tickMsAverage;
    module.moving = false;
    for (int i = 0; i < 60 * 3; ++i) session.update(dt);
    const auto& stats = server.stats();
    run.unreliableBytes = stats.unreliableBytes;
    run.deltaFields = stats.deltaFields;
    run.deferred = stats.updatesDeferred;
    run.truncated = stats.snapshotsTruncated;
    sw.forEachEntity([&](EntityId e) {
        if (!server.knows(client.id(), e)) return;
        ++run.known;
        const auto* st = sw.get<Transform>(e);
        const auto* ct = client.world().get<Transform>(e);
        if (!st || !ct || std::sqrt(distanceSq(st->position, ct->position)) > 0.01f || angleBetween(st->rotation, ct->rotation) > 0.01f) ++run.mismatches;
        if (const auto* h = sw.get<CrowdHot>(e)) {
            const auto* c = client.world().get<CrowdHot>(e);
            if (!c || c->count != h->count) ++run.mismatches;
        }
    });
    return run;
}
}  // namespace

// A crowd: fewer bytes with differences, fewer again with the distance-based send rate, the same state on the client in the
// end, far entities still moving smoothly; and with a small budget, the component type with the higher priority goes first.
static void testCrowdReplication() {
    {  // Project Settings > Network > Crowds reach the server
        NetworkSettings n;
        n.crowd.deltaCompression = false;
        n.crowd.farSendInterval = 5;
        n.crowd.priorities = {{"T.CrowdHot", 3.0f}};
        NetworkSettings back;
        back.read(nlohmann::json::parse(n.write().dump()));
        CHECK(!back.crowd.deltaCompression && back.crowd.farSendInterval == 5 && back.crowd.priorities.size() == 1 &&
              back.crowd.priorities[0].first == "T.CrowdHot" && back.crowd.priorities[0].second == 3.0f);
        back.read(nlohmann::json::parse(R"({"crowd": {"farSendInterval": 99, "priorities": {"X": -4}}})"));
        CHECK(back.crowd.farSendInterval == 99 && back.crowd.priorities[0].second == 0.0001f);
        ProjectSettings ps;
        ps.set(n);
        const ServerSettings server = serverSettings(ps);
        CHECK(!server.crowd.deltaCompression && server.crowd.farSendInterval == 5 && server.crowd.priorities.size() == 1);
    }
    const CrowdRun off = runCrowd(false, 1, 60000, false, 1.0f);
    const CrowdRun deltas = runCrowd(true, 1, 60000, false, 1.0f);
    const CrowdRun both = runCrowd(true, 3, 60000, false, 1.0f);
    std::printf("  300 NPCs, 8 s at 20 Hz, unreliable bytes: %llu in full, %llu with differences (%llu fields), %llu with the send rate too (%llu updates deferred)\n",
                (unsigned long long)off.unreliableBytes, (unsigned long long)deltas.unreliableBytes, (unsigned long long)deltas.deltaFields,
                (unsigned long long)both.unreliableBytes, (unsigned long long)both.deferred);
    std::printf("  a far NPC stood still in %.1f%% / %.1f%% / %.1f%% of the frames; server tick %.3f / %.3f / %.3f ms\n", off.stalledFrames * 100,
                deltas.stalledFrames * 100, both.stalledFrames * 100, off.tickMs, deltas.tickMs, both.tickMs);
    CHECK(off.known == 301 && deltas.known == 301 && both.known == 301);
    CHECK(off.mismatches == 0 && deltas.mismatches == 0 && both.mismatches == 0);
    CHECK(off.deltaFields == 0 && deltas.deltaFields > 0 && deltas.deferred == 0 && both.deferred > 0);
    CHECK(deltas.unreliableBytes < off.unreliableBytes * 4 / 5);
    CHECK(both.unreliableBytes < deltas.unreliableBytes * 4 / 5);
    CHECK(both.stalledFrames < 0.05f);  // interpolated over the longer gaps, not held

    // priorities: a budget too small for everything; T.CrowdHot entities come first
    const CrowdRun even = runCrowd(true, 1, 1500, true, 1.0f);
    const CrowdRun hot = runCrowd(true, 1, 1500, true, 4.0f);
    std::printf("  budget 1500 B: counters behind by %.1f / %.1f ticks (equal priority), %.1f / %.1f (T.CrowdHot priority 4)\n", even.hotLag,
                even.coldLag, hot.hotLag, hot.coldLag);
    CHECK(even.truncated > 0 && hot.truncated > 0);
    CHECK(hot.hotLag < hot.coldLag * 0.75);
    CHECK(hot.hotLag < even.hotLag);
    CHECK(hot.mismatches == 0);  // everything arrives once nothing changes
}

// Sheets of far crowd members: every pose comes back as it went in, anywhere in a big world, in about 4 bytes; garbage is
// refused; a pose holds until its entity really moved.
static void testCrowdSheets() {
    using proto::CrowdEntry;
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    for (const Vec3 origin : {Vec3{0, 0, 0}, Vec3{-15990.0f, -300.0f, 15800.0f}}) {
        std::vector<CrowdEntry> in;
        const proto::CrowdPose corner = proto::crowdPose(origin, {}, 0.1f);
        for (EntityId e = 1000; in.size() < 60; e += 1 + static_cast<EntityId>(unit(rng) * 30)) {
            CrowdEntry m{e, corner};
            m.pose.x = ((corner.x >> proto::kCrowdCellBits) * (1 << proto::kCrowdCellBits)) + static_cast<int64_t>(unit(rng) * 255);
            m.pose.z = ((corner.z >> proto::kCrowdCellBits) * (1 << proto::kCrowdCellBits)) + static_cast<int64_t>(unit(rng) * 255);
            m.pose.y += static_cast<int64_t>(unit(rng) * 12);
            m.pose.yaw = static_cast<uint32_t>(unit(rng) * 63);
            in.push_back(m);
        }
        BitWriter w;
        proto::writeCrowdSheet(w, in);
        std::vector<CrowdEntry> out;
        BitReader r(w.bytes());
        CHECK(proto::readCrowdSheet(r, [&](const CrowdEntry& m) { out.push_back(m); }));
        CHECK(out.size() == in.size());
        for (size_t i = 0; i < in.size() && i < out.size(); ++i) CHECK(in[i].entity == out[i].entity && in[i].pose == out[i].pose);
        CHECK(w.byteCount() < in.size() * 5);
        for (size_t cut = 0; cut < w.byteCount(); cut += 7) {  // truncated: refused, never read past the end
            BitReader t(w.bytes().first(cut));
            CHECK(!proto::readCrowdSheet(t, [](const CrowdEntry&) {}));
        }
    }
    for (int i = 0; i < 2000; ++i) {  // garbage: whatever it says, no crash
        std::vector<uint8_t> noise(40);
        for (uint8_t& b : noise) b = static_cast<uint8_t>(rng());
        BitReader r(noise);
        proto::readCrowdSheet(r, [](const CrowdEntry&) {});
    }
    const Vec3 at{12.34f, 1.0f, -77.7f};
    const Quat turned = quatFromYawPitchRoll(3.1f);
    const proto::CrowdPose p = proto::crowdPose(at, turned, 0.1f);
    CHECK(std::sqrt(distanceSq(proto::crowdPosition(p, 0.1f), at)) < 0.09f && angleBetween(proto::crowdRotation(p), turned) < 0.05f);
    CHECK(proto::crowdPoseHolds(p, at, turned, 0.1f) && proto::crowdPoseHolds(p, at + Vec3{0.02f, 0, 0}, quatFromYawPitchRoll(3.12f), 0.1f));
    CHECK(!proto::crowdPoseHolds(p, at + Vec3{0.2f, 0, 0}, turned, 0.1f) && !proto::crowdPoseHolds(p, at, quatFromYawPitchRoll(-2.9f), 0.1f));
}

namespace {
// Crowd members on the same circles as CrowdModule, with a component that is no part of their look.
struct FarCrowdModule final : IGameModule {
    const char* name() const override { return "far-crowd-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        registerNetComponents(c);  // (no packages in this session)
        c.add<CrowdHot>("T.CrowdHot", {ME_FIELD(CrowdHot, count, Int, Unreliable)});
        c.add<CrowdCold>("T.CrowdCold", {ME_FIELD(CrowdCold, count, Int, Reliable)});
        c.setCrowdLook("T.CrowdCold");
        return true;
    }
    struct Server final : IServerListener {
        Server(MapInstance& s, FarCrowdModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            std::mt19937 rng(7);
            std::uniform_real_distribution<float> unit(0.0f, 1.0f);
            for (int i = 0; i < m_.count; ++i) {
                const EntityId e = w.create();
                const float radius = m_.nearest + (m_.farthest - m_.nearest) * std::sqrt(unit(rng));
                m_.npcs.push_back({e, radius, unit(rng) * 2 * kPi, 1.4f / radius});
                w.add<Transform>(e)->position = m_.place(m_.npcs.back());
                w.add<CrowdHot>(e);
                w.add<CrowdCold>(e)->count = i;
                if (m_.members) w.add<CrowdMember>(e);
            }
        }
        void onClientConnected(ClientId c) override {
            const EntityId e = s_.world().create();
            s_.world().add<Transform>(e);
            s_.world().setOwner(e, c);
            s_.setViewer(c, e);
            m_.players.push_back(e);
        }
        void onTick(float dt) override {
            World& w = s_.world();
            for (const EntityId p : m_.players)
                if (auto* t = w.get<Transform>(p)) t->position = m_.playerAt;
            if (!m_.moving) return;
            m_.time += dt;
            for (const Npc& npc : m_.npcs) {
                Transform* t = w.get<Transform>(npc.entity);
                t->position = m_.place(npc);
                t->rotation = quatFromYawPitchRoll(-(npc.phase + npc.speed * m_.time));
                if (m_.counters) ++w.get<CrowdHot>(npc.entity)->count;
            }
        }
        MapInstance& s_;
        FarCrowdModule& m_;
    };
    struct Npc {
        EntityId entity;
        float radius, phase, speed;
    };
    Vec3 place(const Npc& n) const {
        const float a = n.phase + n.speed * time;
        return {n.radius * std::cos(a), 0.02f * n.radius * std::sin(3 * a), n.radius * std::sin(a)};
    }
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    int count = 1000;
    float nearest = 5.0f, farthest = 115.0f;
    bool members = true, moving = true, counters = false;
    float time = 0.0f;
    Vec3 playerAt{};
    std::vector<Npc> npcs;
    std::vector<EntityId> players;
};

// What the client has of every entity against the server: far ones only their look and a rounded place, the others all.
struct CrowdCheck {
    size_t simplified = 0, full = 0, wrong = 0;
};
CrowdCheck checkCrowd(PlaySession& session, const FarCrowdModule& module) {
    CrowdCheck out;
    MapInstance& server = *session.server().defaultInstance();
    const World &sw = server.world(), &cw = session.client(0).world();
    for (const auto& npc : module.npcs) {
        if (!server.knows(session.client(0).id(), npc.entity)) continue;
        const auto *st = sw.get<Transform>(npc.entity), *ct = cw.get<Transform>(npc.entity);
        const auto *sc = sw.get<CrowdCold>(npc.entity), *cc = cw.get<CrowdCold>(npc.entity);
        const auto *sh = sw.get<CrowdHot>(npc.entity), *ch = cw.get<CrowdHot>(npc.entity);
        const float off = ct ? std::sqrt(distanceSq(st->position, ct->position)) : 1e9f;
        if (!ct || !cc || cc->count != sc->count) {
            ++out.wrong;
        } else if (!ch) {
            ++out.simplified;
            out.wrong += off > 0.14f || angleBetween(st->rotation, ct->rotation) > 0.1f;
        } else {
            ++out.full;
            out.wrong += off > 0.01f || angleBetween(st->rotation, ct->rotation) > 0.01f || ch->count != sh->count;
        }
    }
    return out;
}
}  // namespace

// Far members of a crowd: a fraction of the bytes, only their look on the client, smooth and close to where they are; all
// of them exactly right once near, also those that stand still; nothing changes for a player without a budget.
static void testFarCrowds() {
    const float dt = 1.0f / 60.0f;
    auto settings = [](uint32_t budget, double loss) {
        PlaySettings ps;
        ps.clientCount = 1;
        ps.network = {.latencyMs = 50, .lossPercent = loss};
        ps.server.snapshotBudgetBytes = budget;
        ps.seed = 5;
        return ps;
    };
    uint64_t bytes[2] = {}, poses = 0, sheetBytes = 0;
    float tickMs[2] = {};
    for (const bool members : {false, true}) {
        FarCrowdModule module;
        module.members = members;
        PlaySession session(module, settings(200000, 0));
        CHECK(session.start());
        for (int i = 0; i < 60 * 2; ++i) session.update(dt);
        MapInstance& server = *session.server().defaultInstance();
        const auto before = server.stats();
        // how a far one moves on the client: steps between frames, and the distance to where the server had it
        const auto far = std::find_if(module.npcs.begin(), module.npcs.end(), [](const auto& n) { return n.radius > 100.0f; });
        Vec3 last{};
        int frames = 0, stalled = 0;
        float worstStep = 0.0f, worstOff = 0.0f;
        for (int i = 0; i < 60 * 6; ++i) {
            session.update(dt);
            Transform seen;
            if (!session.client(0).sampleTransform(far->entity, seen)) continue;
            if (i > 60) {
                const float step = std::sqrt(distanceSq(seen.position, last));
                stalled += step < 1e-4f;
                worstStep = std::max(worstStep, step);
                worstOff = std::max(worstOff, std::sqrt(distanceSq(seen.position, module.place(*far))));
                ++frames;
            }
            last = seen.position;
        }
        const auto& stats = server.stats();
        bytes[members] = stats.unreliableBytes - before.unreliableBytes;
        tickMs[members] = stats.tickMsAverage;
        if (members) {
            poses = stats.crowdPoses, sheetBytes = stats.crowdBytes;
            std::printf("  a far member: stood still in %d of %d frames, at most %.3f m a frame, at most %.2f m from the server's\n", stalled, frames,
                        worstStep, worstOff);
            CHECK(stalled * 20 < frames);           // 1.4 m/s: 0.023 m a frame
            CHECK(worstStep < 0.08f);
            CHECK(worstOff < 1.4f * 0.95f + 0.3f);  // how long ago the client shows it: delay, latency, interval
        } else {
            CHECK(stats.crowdPoses == 0);
        }
        module.moving = false;
        for (int i = 0; i < 60 * 3; ++i) session.update(dt);
        const CrowdCheck end = checkCrowd(session, module);
        CHECK(end.wrong == 0 && end.simplified + end.full == module.npcs.size());
        CHECK(members ? end.simplified > 500 && end.full > 100 : end.simplified == 0);
        const uint64_t still = stats.unreliableBytes;
        for (int i = 0; i < 60; ++i) session.update(dt);
        CHECK(stats.unreliableBytes == still);  // nobody moves: nothing to send
    }
    std::printf("  1000 NPCs, 6 s at 20 Hz: %llu bytes, %llu as crowd members (%.1f bytes a place); server tick %.2f / %.2f ms\n",
                (unsigned long long)bytes[0], (unsigned long long)bytes[1], static_cast<double>(sheetBytes) / static_cast<double>(std::max<uint64_t>(poses, 1)),
                tickMs[0], tickMs[1]);
    CHECK(bytes[1] * 5 < bytes[0] * 3);  // (300 of them are near)
    {  // only far ones, many more of them
        uint64_t sent[2] = {};
        float ms[2] = {};
        for (const bool members : {false, true}) {
            FarCrowdModule module;
            module.members = members;
            module.count = 2000;
            module.nearest = 70.0f;
            PlaySession session(module, settings(200000, 0));
            CHECK(session.start());
            for (int i = 0; i < 60; ++i) session.update(dt);
            const auto before = session.server().defaultInstance()->stats();
            for (int i = 0; i < 60 * 3; ++i) session.update(dt);
            const auto& stats = session.server().defaultInstance()->stats();
            sent[members] = stats.unreliableBytes - before.unreliableBytes;
            ms[members] = stats.tickMsAverage;
            if (members) poses = stats.crowdPoses - before.crowdPoses, sheetBytes = stats.crowdBytes - before.crowdBytes;
        }
        std::printf("  2000 NPCs at 70 to 115 m, 3 s: %llu bytes, %llu as crowd members (%.1f bytes a place); server tick %.2f / %.2f ms\n",
                    (unsigned long long)sent[0], (unsigned long long)sent[1], static_cast<double>(sheetBytes) / static_cast<double>(std::max<uint64_t>(poses, 1)),
                    ms[0], ms[1]);
        CHECK(sent[1] * 6 < sent[0]);
    }

    {  // a small budget and lost packets, the player walks through the crowd: members change sides all the time
        FarCrowdModule module;
        module.counters = true;
        PlaySession session(module, settings(1200, 5));
        CHECK(session.start());
        for (int i = 0; i < 60 * 8; ++i) {
            module.playerAt = {static_cast<float>(i) * 0.12f, 0, 0};
            session.update(dt);
        }
        module.moving = false;
        for (int i = 0; i < 60 * 8; ++i) session.update(dt);
        const CrowdCheck end = checkCrowd(session, module);
        CHECK(end.wrong == 0 && end.simplified > 100 && end.full > 100);
        MapInstance::PlayerTelemetry t;
        CHECK(session.server().defaultInstance()->telemetry(session.client(0).id(), t));
        CHECK(t.simplified == end.simplified && t.crowdInterval == 10 && t.snapshotBudget == 1200);  // the interval is back to normal
        // back in the middle: members that stood still all along are exactly in place once they are near
        module.playerAt = {0, 0, 0};
        for (int i = 0; i < 60 * 4; ++i) session.update(dt);
        CHECK(checkCrowd(session, module).wrong == 0);
    }
    {  // no budget (the player of a local game): everything in full
        FarCrowdModule module;
        module.count = 100;
        PlaySession session(module, settings(0, 0));
        CHECK(session.start());
        for (int i = 0; i < 60 * 2; ++i) session.update(dt);
        module.moving = false;
        for (int i = 0; i < 60; ++i) session.update(dt);
        const CrowdCheck end = checkCrowd(session, module);
        CHECK(end.wrong == 0 && end.simplified == 0 && end.full == 100);
    }
}

// The budget of a player follows the connection: up to what is needed on a fast one, down to what a slow one carries
// (without filling its queue), not down because of a few lost packets or a client that says nothing for a while.
static void testAdaptiveBudget() {
    struct Result {
        uint32_t budget = 0;
        double kilobytes = 0.0, queueMs = 0.0, seconds = 0.0;
        uint64_t dropped = 0;
    };
    const float dt = 1.0f / 60.0f;
    auto run = [&](bool adaptive, double kilobytesPerSecond, double loss, uint32_t tickRate = 20) {
        FarCrowdModule module;
        module.members = false;  // 700 walking NPCs in full: far more than any budget here
        module.count = 700;
        PlaySettings ps;
        ps.clientCount = 1;
        ps.network = {.latencyMs = 40, .lossPercent = loss, .kilobytesPerSecond = kilobytesPerSecond};
        ps.server.tickRate = tickRate;
        ps.server.snapshotBudgetBytes = 1200;
        ps.server.adaptiveBudget.enabled = adaptive;
        ps.seed = 9;
        PlaySession session(module, ps);
        Result out;
        if (!session.start()) return out;
        MapInstance& server = *session.server().defaultInstance();
        for (int i = 0; i < 60 * 20; ++i) session.update(dt);
        const uint64_t before = server.stats().unreliableBytes, droppedBefore = session.network().stats().packetsDropped;
        double age = 0.0;
        for (int i = 0; i < 60 * 10; ++i) {
            session.update(dt);
            age += static_cast<double>(server.currentTick() - session.client(0).latestServerTick()) / tickRate;
        }
        MapInstance::PlayerTelemetry t;
        server.telemetry(session.client(0).id(), t);
        out.budget = t.snapshotBudget;
        out.kilobytes = static_cast<double>(server.stats().unreliableBytes - before) / 1024.0 / 10.0;
        out.dropped = session.network().stats().packetsDropped - droppedBefore;
        out.queueMs = age / 600.0 * 1000.0 - 40.0;
        std::printf("  %s, %3.0f KB/s, %.0f%% loss, %u Hz: %u B a tick, %.1f KB/s sent, newest state %.0f ms late beside the latency, %llu packets lost\n",
                    adaptive ? "adaptive" : "fixed   ", kilobytesPerSecond, loss, tickRate, out.budget, out.kilobytes, out.queueMs, (unsigned long long)out.dropped);
        return out;
    };
    const Result fast = run(true, 0, 0);
    CHECK(fast.kilobytes > 60.0 && fast.kilobytes < 130.0);  // from 23 KB/s to what the crowd needs, at most 128
    const Result slow = run(true, 12, 0), slowFixed = run(false, 12, 0);
    CHECK(slow.kilobytes < 13.0 && slow.kilobytes > 7.5);
    CHECK(slow.queueMs < slowFixed.queueMs * 0.6 && slow.dropped * 4 < slowFixed.dropped);
    const Result middle = run(true, 50, 0);
    CHECK(middle.kilobytes > 32.0 && middle.kilobytes < 52.0);
    const Result lossy = run(true, 0, 2);
    CHECK(lossy.kilobytes > 40.0);
    const Result quick = run(true, 50, 0, 60);  // the same connection at 60 Hz: the same bytes a second
    CHECK(quick.kilobytes > 30.0 && quick.kilobytes < 52.0);

    // on its own: silence changes nothing, it never leaves its limits, the same traffic gives the same budget
    AdaptiveBudget b;
    b.start(1200, {400, 3000, 20});
    Tick tick = 0;
    for (; tick < 200; ++tick) {
        b.update(tick);
        b.sent(tick, b.bytes(), true);
    }
    CHECK(b.bytes() == 1200 && b.decreases() == 0);
    b.reset();
    b.start(1200, {400, 3000, 20});
    for (; tick < 600; ++tick) {
        b.update(tick);
        b.sent(tick, b.bytes(), true);
        if (tick > 203) b.acked(tick - 3, tick);
    }
    CHECK(b.bytes() == 3000 && b.baseDelay() == 3);
    for (; tick < 1000; ++tick) {  // a queue of 7 ticks
        b.update(tick);
        b.sent(tick, b.bytes(), true);
        b.acked(tick - 10, tick);
    }
    CHECK(b.bytes() < 3000 && b.bytes() >= 400 && b.decreases() > 0);

    // the settings reach the server
    NetworkSettings n;
    CHECK(n.adaptiveBudget.enabled);
    n.adaptiveBudget = {false, 5.0f, 0.0f};
    n.crowd.simplifyDistance = 33.0f;
    n.crowd.simplifiedInterval = 7;
    n.crowd.simplifiedPrecision = 0.25f;
    n.crowd.lookComponents = {"T.Hat"};
    NetworkSettings back;
    back.read(nlohmann::json::parse(n.write().dump()));
    ProjectSettings project;
    project.set(back);
    const ServerSettings server = serverSettings(project);
    CHECK(!server.adaptiveBudget.enabled && server.adaptiveBudget.minKilobytesPerSecond == 5.0f && server.adaptiveBudget.maxKilobytesPerSecond == 0.0f);
    CHECK(server.crowd.simplifyDistance == 33.0f && server.crowd.simplifiedInterval == 7 && server.crowd.simplifiedPrecision == 0.25f);
    CHECK(server.crowd.lookComponents == std::vector<std::string>{"T.Hat"});
}

// ---------------------------------------------------------------- maps

static void testMapFiles() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_test_maps";
    fs::remove_all(root);
    fs::create_directories(root / "Assets" / "Maps");

    MapDefinition crypt;
    crypt.scenes = {"Assets/Scenes/Crypt.scene", "Assets/Scenes/CryptLights.scene"};
    crypt.policy = InstancingPolicy::PerParty;
    crypt.maxPlayers = 5;
    crypt.emptyLifetime = 120;
    crypt.persistent = false;
    crypt.spawnPoints = {{"Entrance", {1, 2, 3}, 0.5f}};
    crypt.streaming = {true, 512};
    CHECK(crypt.save(root / "Assets" / "Maps" / "Dungeon_Crypt.map"));
    MapDefinition back;
    CHECK(back.load(root / "Assets" / "Maps" / "Dungeon_Crypt.map"));
    CHECK(back.name == "Dungeon_Crypt");  // the file's name
    CHECK(back.scenes == crypt.scenes && back.policy == InstancingPolicy::PerParty && back.maxPlayers == 5);
    CHECK(back.emptyLifetime == 120.0f && !back.persistent && back.streaming.enabled && back.streaming.cellSize == 512.0f);
    CHECK(back.spawnPoints.size() == 1 && back.spawnPoints[0].name == "Entrance" && back.spawnPoints[0].position.y == 2.0f);
    CHECK(back.spawnPoint("Entrance") && back.spawnPoint("") && !back.spawnPoint("Exit"));
    // Hand-written files: bad values are clamped, unknown policies keep the default, nothing throws.
    MapDefinition odd;
    CHECK(odd.fromJson(nlohmann::json::parse(R"({"instancing": {"policy": "Nope", "emptyLifetime": -5}, "streaming": {"cellSize": 1}})")));
    CHECK(odd.policy == InstancingPolicy::Shared && odd.emptyLifetime == 0.0f && odd.streaming.cellSize == 1.0f);
    CHECK(!odd.fromJson(nlohmann::json::array()));
    MapDefinition channels;
    channels.policy = InstancingPolicy::Channels;
    CHECK(channels.playerLimit() == 100);

    // The registry: maps listed in Project Settings > Maps, read through the asset database.
    AssetDatabase assets;
    CHECK(assets.open(root));
    const AssetId cryptId = assets.ensure(root / "Assets" / "Maps" / "Dungeon_Crypt.map");
    CHECK(cryptId != 0 && assets.find(cryptId)->type == AssetType::Map);
    MapDefinition town = MapDefinition::fromScene("", "Assets/Scenes/Town.scene");
    CHECK(town.save(root / "Assets" / "Maps" / "Town.map"));
    const AssetId townId = assets.ensure(root / "Assets" / "Maps" / "Town.map");
    ProjectSettings settings;
    MapSettings ms;
    ms.maps = {cryptId, townId, AssetDatabase::newId()};  // the last one does not exist
    ms.defaultMap = townId;
    settings.set(ms);
    MapRegistry registry;
    std::vector<std::string> warnings;
    registry.load(settings, assets, "Assets/Scenes/Old.scene", &warnings);
    CHECK(!registry.migrated() && registry.maps().size() == 2 && warnings.size() == 1);
    CHECK(registry.defaultMap() && registry.defaultMap()->name == "Town");
    CHECK(registry.find("Dungeon_Crypt") && registry.findById(cryptId) == registry.find("Dungeon_Crypt"));
    // Round trip of the section.
    MapSettings again;
    again.read(ms.write());
    CHECK(again.maps == ms.maps && again.defaultMap == townId);

    // A project from before maps: its startup scene becomes "Main", in memory only.
    MapRegistry old;
    old.load(ProjectSettings{}, assets, "Assets/Scenes/Old.scene");
    CHECK(old.migrated() && old.maps().size() == 1 && old.defaultMap()->name == "Main");
    CHECK(old.defaultMap()->scenes == std::vector<std::string>{"Assets/Scenes/Old.scene"} && old.defaultMap()->policy == InstancingPolicy::Shared);
    CHECK(!fs::exists(root / "Assets" / "Maps" / "Main.map"));
    MapRegistry none;
    none.load(ProjectSettings{}, assets, "");
    CHECK(none.empty() && !none.defaultMap());
    assets.close();
    fs::remove_all(root);
}

// Where players go by the instancing policy of a map, locked instances, empty ones closing.
static void testInstancePolicies() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    reg.finalize();
    RpcRegistry rpcs;
    LoopbackNetwork net;
    ServerSettings ss;
    ss.tickRate = 10;
    ServerHost server(net.server(), reg, rpcs, ss);
    MapRegistry maps;
    MapDefinition world = MapDefinition::fromScene("World", "");
    world.policy = InstancingPolicy::Channels;
    world.maxPlayers = 2;
    MapDefinition dungeon = MapDefinition::fromScene("Dungeon", "");
    dungeon.policy = InstancingPolicy::PerParty;
    dungeon.persistent = false;
    dungeon.emptyLifetime = 1.0f;
    MapDefinition home = MapDefinition::fromScene("Home", "");
    home.policy = InstancingPolicy::Personal;
    MapDefinition arena = MapDefinition::fromScene("Arena", "");
    arena.policy = InstancingPolicy::Manual;
    MapDefinition town = MapDefinition::fromScene("Town", "");
    for (const MapDefinition& m : {world, dungeon, home, arena, town}) maps.add(m);
    server.setMaps(&maps);
    int setups = 0;
    server.setInstanceCallbacks([&](MapInstance&) { ++setups; }, nullptr);

    auto join = [&](std::string_view map, ClientId c, uint64_t group = 0) {
        MapInstance* i = server.placeFor(map, c, group);
        if (i) i->addMember(c);
        return i;
    };
    // Channels: a new channel when the open ones are full.
    MapInstance* w1 = join("World", 1);
    CHECK(w1 && join("World", 2) == w1);
    MapInstance* w2 = join("World", 3);
    CHECK(w2 && w2 != w1 && w2->map() == "World");
    // Shared: always the same one.
    MapInstance* t = join("Town", 4);
    CHECK(t && join("Town", 5) == t);
    // PerParty: one per party; a player without a party is a party of one.
    MapInstance* d1 = join("Dungeon", 6, 77);
    CHECK(d1 && join("Dungeon", 7, 77) == d1 && join("Dungeon", 8, 78) != d1);
    MapInstance* solo = join("Dungeon", 9);
    CHECK(solo && solo != d1 && join("Dungeon", 10) != solo);
    // Personal: one each.
    MapInstance* h1 = join("Home", 11);
    CHECK(h1 && join("Home", 12) != h1 && server.groupOf(h1->id()) != 0);
    // Manual: only instances someone opened.
    CHECK(join("Arena", 13) == nullptr);
    MapInstance& arenaInstance = server.createInstance("Arena");
    CHECK(join("Arena", 13) == &arenaInstance);
    // Unknown maps: nowhere.
    CHECK(server.placeFor("Nowhere", 14) == nullptr);
    // Locked: no new players (a Channels map opens another channel).
    server.setLocked(w2->id(), true);
    CHECK(server.locked(w2->id()));
    MapInstance* w3 = join("World", 15);
    CHECK(w3 && w3 != w2 && w3 != w1);
    CHECK(setups == static_cast<int>(server.instances().size()));

    // Empty instances close after their map's emptyLifetime (persistent maps never).
    const size_t before = server.instances().size();
    for (ClientId c : {6u, 7u}) d1->removeMember(c);
    const MapInstanceId d1Id = d1->id();
    for (int i = 0; i < 15; ++i) server.tick();  // 1.5 s
    CHECK(server.instance(d1Id) == nullptr);
    CHECK(server.instances().size() == before - 1);
    w1->removeMember(1);
    w1->removeMember(2);
    for (int i = 0; i < 40; ++i) server.tick();
    CHECK(server.instance(w1->id()) != nullptr);  // World is persistent (the default)
}

// Moving players between maps: ChangeMap / Ready / epoch, the player's entity going along, the
// client's map part being swapped, nothing of the old instance left on the client.
class TransferTestModule final : public IGameModule {
public:
    const char* name() const override { return "transfer-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        registerNetComponents(c);
        registerRenderComponents(c);
        registerPhysicsComponents(c);  // colliders of streamed cells
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, TransferTestModule& m) : s_(s), m_(m) {}
        void onClientConnected(ClientId c) override {
            World& w = s_.world();
            const EntityId e = w.create();
            w.add<Transform>(e)->position = {5, 0, 5};
            w.setOwner(e, c);
            s_.setViewer(c, e);
            ++m_.joined[s_.map()];
        }
        void onPlayerEntered(ClientId, EntityId e) override {
            ++m_.entered[s_.map()];
            m_.lastEntered = e;
        }
        void onPlayerLeft(ClientId c) override {
            ++m_.left[s_.map()];
            m_.leftWithEntity = s_.world().alive(s_.viewerOf(c));  // still there while it leaves
        }

    private:
        MapInstance& s_;
        TransferTestModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    std::map<std::string, int> joined, entered, left;
    EntityId lastEntered = kInvalidEntity;
    bool leftWithEntity = false;
};

static std::string mapScene(const ComponentRegistry& reg, Vec3 landmark, int cameraPriority) {
    World w(reg);
    const EntityId hall = w.create();  // replicated
    w.add<Transform>(hall)->position = landmark;
    const EntityId camera = w.create();  // this map's own camera
    w.add<Transform>(camera);
    w.add<Camera>(camera)->priority = cameraPriority;
    w.add(reg.idOf(kClientOnlyName), camera);
    return scene::saveWorld(w, true).dump();
}

static void testMapTransfer() {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerPhysicsComponents(reg);  // as TransferTestModule (the same component ids)
    reg.finalize();
    TransferTestModule module;
    PlaySettings ps;
    ps.clientCount = 2;
    ps.network = {.latencyMs = 50, .jitterMs = 20, .lossPercent = 5};
    PlayMap town = PlayMap::fromScene("Town", mapScene(reg, {1, 0, 1}, 3));
    PlayMap dungeon = PlayMap::fromScene("Dungeon", mapScene(reg, {2, 0, 2}, 7));
    dungeon.map.policy = InstancingPolicy::PerParty;
    dungeon.map.spawnPoints = {{"Gate", {10, 0, 10}, 1.0f}};
    ps.maps = {town, dungeon};
    PlaySession session(module, ps);
    CHECK(session.start());
    auto run = [&](float seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i) session.update(1.0f / 60.0f);
    };
    run(1.0f);
    ServerHost& server = session.server();
    ClientHost& client = session.client(0);
    const ClientId cid = client.id();
    auto cameraPriority = [&](World& w) {
        const auto& cams = w.entitiesWith(reg.idOf(kCameraName));
        return cams.size() == 1 ? w.get<Camera>(cams[0])->priority : -1;
    };
    // Joined: the default map, epoch 1, the player's entity spawned by game code.
    CHECK(client.map() == "Town" && client.epoch() == 1 && client.mapReady());
    MapInstance* townInstance = server.instanceOf(cid);
    CHECK(townInstance && townInstance->map() == "Town");
    if (!townInstance) return;
    const EntityId p = townInstance->viewerOf(cid);
    CHECK(p != kInvalidEntity && client.world().alive(p));
    CHECK(module.joined["Town"] == 2 && cameraPriority(client.world()) == 3);

    // A sword in its hand (attached): it goes along.
    World& townWorld = townInstance->world();
    const EntityId sword = townWorld.create();
    townWorld.add<Transform>(sword);
    townWorld.add<Attachment>(sword)->parent = p;

    // Game code reads the map while the old map's entities go (C#: the map by epoch, [OnMaps]): epoch and
    // map change together, so it never sees the new epoch with the old map's name.
    struct MapReader : IClientListener {
        ClientHost* client = nullptr;
        std::vector<std::pair<uint32_t, std::string>> seen;
        void onEntityDespawned(EntityId) override { seen.emplace_back(client->epoch(), client->map()); }
        void onMapChanged(const std::string&, uint32_t) override { seen.emplace_back(client->epoch(), client->map()); }
    };
    auto reader = std::make_unique<MapReader>();
    reader->client = &client;
    MapReader* mapReader = reader.get();
    client.setListener(std::move(reader));

    // To the dungeon of party 42, at its gate.
    CHECK(server.transfer(cid, "Dungeon", 42, "Gate"));
    CHECK(!townWorld.alive(sword));
    CHECK(module.left["Town"] == 1 && module.leftWithEntity);
    CHECK(!townInstance->world().alive(p) && !townInstance->hasMember(cid) && server.instanceOf(cid) == nullptr);
    run(1.5f);
    MapInstance* dungeonInstance = server.instanceOf(cid);
    CHECK(dungeonInstance && dungeonInstance->map() == "Dungeon" && server.groupOf(dungeonInstance->id()) == 42);
    if (!dungeonInstance) return;
    const EntityId q = dungeonInstance->viewerOf(cid);
    CHECK(q != kInvalidEntity && q == module.lastEntered && module.entered["Dungeon"] == 1);
    CHECK(dungeonInstance->world().owner(q) == cid);
    const std::vector<EntityId> carriedParts = attachedTo(dungeonInstance->world(), q);
    CHECK(carriedParts.size() == 1);  // the sword, pointing at the character's new id
    const Transform* qt = dungeonInstance->world().get<Transform>(q);
    CHECK(qt && qt->position.x == 10.0f && std::abs(yawOf(qt->rotation) - 1.0f) < 1e-5f);  // at the spawn point
    CHECK(client.map() == "Dungeon" && client.epoch() == 2 && client.mapReady());
    bool consistent = !mapReader->seen.empty();
    for (const auto& [epoch, map] : mapReader->seen) consistent &= (epoch == 1 && map == "Town") || (epoch == 2 && map == "Dungeon");
    CHECK(consistent);
    CHECK(cameraPriority(client.world()) == 7);  // the dungeon's own entities replaced the town's
    size_t stale = 0, replicated = 0;
    client.world().forEachEntity([&](EntityId e) {
        if (e >= kFirstLocalEntity) return;
        ++replicated;
        if (!dungeonInstance->knows(cid, e)) ++stale;  // something of the town left behind
    });
    CHECK(stale == 0 && replicated >= 2 && client.world().alive(q) && client.owns(q));
    // The other player stays in town and no longer sees this one.
    CHECK(session.client(1).map() == "Town" && !session.client(1).world().alive(p));

    // Back to town (the town's camera again), anywhere (the town has no spawn points).
    CHECK(server.transfer(cid, "Town"));
    run(1.5f);
    CHECK(client.map() == "Town" && client.epoch() == 3 && server.instanceOf(cid) == townInstance);
    CHECK(cameraPriority(client.world()) == 3 && module.entered["Town"] == 1);
    const EntityId back = townInstance->viewerOf(cid);
    CHECK(back != kInvalidEntity && townInstance->world().get<Transform>(back) &&
          townInstance->world().get<Transform>(back)->position.x == 10.0f);  // where it was
    CHECK(session.client(1).world().alive(back));  // the other player sees it again
    // Unknown maps: nothing happens.
    CHECK(!server.transfer(cid, "Nowhere") && client.epoch() == 3);
}

// What game code hears about maps: PlayerEntered / PlayerLeft in instance worlds, MapChanged on
// clients, global (process) code getting every player and RPC, the process services instances see.
class GlobalTestModule final : public IGameModule {
public:
    const char* name() const override { return "global-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry& rpcs) override {
        registerNetComponents(c);
        rpcs.add("T.Say", RpcDirection::ToServer);
        rpcs.add("T.Line", RpcDirection::ToClient);
        return true;
    }
    class Instance final : public IServerListener {
    public:
        Instance(MapInstance& s, GlobalTestModule& m) : s_(s), m_(m) {}
        void onClientConnected(ClientId c) override {
            const EntityId e = s_.world().create();
            s_.world().add<Transform>(e);
            s_.world().setOwner(e, c);
            s_.setViewer(c, e);
        }
        void onRpc(ClientId, RpcId, std::span<const uint8_t>) override { ++m_.instanceRpcs; }

    private:
        MapInstance& s_;
        GlobalTestModule& m_;
    };
    class Process final : public IProcessListener {
    public:
        explicit Process(GlobalTestModule& m) : m_(m) {}
        void onStart() override { m_.started = true; }
        void onTick(float) override { ++m_.globalTicks; }
        void onClientConnected(ClientId c) override { m_.connected.push_back(c); }
        void onClientDisconnected(ClientId c) override { m_.disconnected.push_back(c); }
        void onRpc(ClientId, RpcId, std::span<const uint8_t>) override { ++m_.globalRpcs; }

    private:
        GlobalTestModule& m_;
    };
    class Client final : public IClientListener {
    public:
        explicit Client(GlobalTestModule& m) : m_(m) {}
        void onRpc(RpcId, std::span<const uint8_t>) override { ++m_.linesReceived; }

    private:
        GlobalTestModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Instance>(s, *this); }
    std::unique_ptr<IProcessListener> createProcessListener(ServerHost&) override { return std::make_unique<Process>(*this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<Client>(*this); }
    bool started = false;
    int globalTicks = 0, globalRpcs = 0, instanceRpcs = 0, linesReceived = 0;
    std::vector<ClientId> connected, disconnected;
};

static void testMapEventsAndGlobalCode() {
    GlobalTestModule module;
    PlaySettings ps;
    ps.clientCount = 2;
    PlayMap town = PlayMap::fromScene("Town", R"({"entities": []})");
    PlayMap arena = PlayMap::fromScene("Arena", R"({"entities": []})");
    arena.map.policy = InstancingPolicy::Manual;
    arena.map.spawnPoints = {{"North", {0, 0, 50}, 3.0f}};
    ps.maps = {town, arena};
    PlaySession session(module, ps);
    CHECK(session.start());
    auto run = [&](float seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i) session.update(1.0f / 60.0f);
    };
    // Event readers: what the instances' worlds emitted.
    ServerHost& server = session.server();
    MapInstance& townInstance = *server.defaultInstance();
    World& tw = townInstance.world();
    const int32_t enteredType = tw.events().find(kPlayerEnteredName), leftType = tw.events().find(kPlayerLeftName);
    CHECK(enteredType >= 0 && leftType >= 0);
    if (enteredType < 0 || leftType < 0) return;
    std::vector<PlayerEntered> entered;
    std::vector<PlayerLeft> left;
    tw.events().subscribe(static_cast<uint32_t>(enteredType), [&](const void* e) { entered.push_back(*static_cast<const PlayerEntered*>(e)); }, "test");
    tw.events().subscribe(static_cast<uint32_t>(leftType), [&](const void* e) { left.push_back(*static_cast<const PlayerLeft*>(e)); }, "test");
    run(1.0f);

    CHECK(module.started && module.globalTicks > 10);
    CHECK(module.connected.size() == 2);  // global code heard both, before they entered a map
    CHECK(entered.size() == 2 && !entered[0].transferred && entered[0].entity != 0);  // with the entity game code made
    const ClientId a = session.client(0).id(), b = session.client(1).id();

    // The process as instances see it (the Maps API of game code goes through this).
    IInstanceHost& process = townInstance.host();
    CHECK(process.clients().size() == 2 && process.mapDefinition("Arena") && !process.mapDefinition("Nowhere"));
    CHECK(process.openInstance("Nowhere") == kNoMapInstance);
    const MapInstanceId arenaId = process.openInstance("Arena");  // Manual: game code opens it
    CHECK(arenaId != kNoMapInstance);
    auto summaries = process.instanceSummaries();
    CHECK(summaries.size() == 2 && summaries[0].map == "Town" && summaries[0].players == 2 && summaries[1].map == "Arena");
    process.setLocked(arenaId, true);
    CHECK(process.instanceSummaries()[1].locked);
    process.setLocked(arenaId, false);

    // RPCs: global code hears every one, the player's instance too.
    BitWriter w;
    w.writeU8(1);
    session.client(0).sendRpc(fnv1a32("T.Say"), w.bytes());
    run(0.5f);
    CHECK(module.globalRpcs == 1 && module.instanceRpcs == 1);
    // To a player anywhere (global code: chat).
    process.sendRpcTo(b, fnv1a32("T.Line"), w.bytes(), true);
    run(0.5f);
    CHECK(module.linesReceived == 1);

    // Into the arena: PlayerLeft (not disconnected) here, MapChanged on the client.
    ClientHost& client = session.client(0);
    World& cw = client.world();
    const int32_t changedType = cw.events().find(kMapChangedName);
    CHECK(changedType >= 0);
    std::vector<std::string> changes;
    if (changedType >= 0)
        cw.events().subscribe(static_cast<uint32_t>(changedType), [&](const void* e) { changes.push_back(static_cast<const MapChanged*>(e)->map); }, "test");
    CHECK(process.transferTo(a, arenaId, "North"));
    run(1.0f);
    CHECK(left.size() == 1 && left[0].player == a && !left[0].disconnected);
    CHECK(changes.size() == 1 && changes[0] == "Arena" && client.instanceId() == arenaId);
    MapInstance* arenaInstance = server.instance(arenaId);
    CHECK(arenaInstance && arenaInstance->hasMember(a));
    if (arenaInstance) {
        const Transform* t = arenaInstance->world().get<Transform>(arenaInstance->viewerOf(a));
        CHECK(t && t->position.z == 50.0f && std::abs(yawOf(t->rotation) - 3.0f) < 1e-5f);
    }

    // Leaving the game: PlayerLeft (disconnected), global code hears it.
    session.removeClient(1);
    run(1.0f);
    CHECK(left.size() == 2 && left[1].player == b && left[1].disconnected);
    CHECK(module.disconnected.size() == 1 && module.disconnected[0] == b);
}

// Play mode with several instances: each test client starts where Play Settings say ("Map" by the
// map's policy, "Map#2" its second instance), instances report what the Instances window shows.
static void testPlaySessionStartMaps() {
    TransferTestModule module;
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerPhysicsComponents(reg);  // as TransferTestModule (the same component ids)
    reg.finalize();
    PlaySettings ps;
    ps.clientCount = 3;
    PlayMap town = PlayMap::fromScene("Town", mapScene(reg, {1, 0, 1}, 3));
    PlayMap arena = PlayMap::fromScene("Arena", mapScene(reg, {2, 0, 2}, 7));
    arena.map.policy = InstancingPolicy::Channels;
    ps.maps = {town, arena};
    ps.clientStartMaps = {"", "Arena#2", "Arena"};
    PlaySession session(module, ps);
    CHECK(session.start());
    for (int i = 0; i < 60; ++i) session.update(1.0f / 60.0f);
    ServerHost& server = session.server();
    MapInstance* a = server.instanceOf(session.client(0).id());
    MapInstance* b = server.instanceOf(session.client(1).id());
    MapInstance* c = server.instanceOf(session.client(2).id());
    CHECK(a && a->map() == "Town" && session.client(0).map() == "Town");
    CHECK(b && b->map() == "Arena" && session.client(1).map() == "Arena");
    CHECK(c && c->map() == "Arena" && c != b);  // the policy picked the first channel, client 1 asked for the second
    CHECK(server.instances().size() == 3);
    // Each client preloaded its own start map: its camera is that map's.
    const auto& cams = session.client(1).world().entitiesWith(reg.idOf(kCameraName));
    CHECK(cams.size() == 1 && session.client(1).world().get<Camera>(cams[0])->priority == 7);
    // What the Instances window shows.
    CHECK(a && a->stats().tickMsAverage > 0.0f && a->world().approximateBytes() > 0);
}

// Cells of a streaming map: which entities go where, the files, a region, the server loading them all.
// Instances ticking side by side: one per player (Personal) with moving entities, players sent to
// another map from inside their instance's tick (done after the tick), and an empty instance that
// ticks less often. One thread or four: the same bytes reach every client.
class ParallelTestModule final : public IGameModule {
public:
    const char* name() const override { return "parallel-test"; }
    bool registerTypes(ComponentRegistry& c, RpcRegistry&) override {
        registerNetComponents(c);
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, ParallelTestModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            for (int k = 0; k < 40; ++k) {
                const EntityId e = w.create();
                w.add<Transform>(e)->position = {static_cast<float>(k), 0, static_cast<float>(s_.id())};
                movers_.push_back(e);
            }
        }
        void onClientConnected(ClientId c) override {
            World& w = s_.world();
            const EntityId e = w.create();
            w.add<Transform>(e);
            w.setOwner(e, c);
            s_.setViewer(c, e);
        }
        void onTick(float) override {
            ++ticks_;
            World& w = s_.world();
            for (size_t k = 0; k < movers_.size(); ++k)
                w.get<Transform>(movers_[k])->position.x = static_cast<float>(k) + std::sin(0.1f * static_cast<float>(ticks_ + k) + static_cast<float>(s_.id()));
            if (s_.map() == "Home" && ticks_ == 30)
                for (ClientId c : s_.clients()) {
                    m_.accepted += s_.host().transfer(c, "Hub") ? 1 : 0;
                    m_.stayedDuringTick += s_.hasMember(c) ? 1 : 0;  // the move happens after the tick
                }
        }

    private:
        MapInstance& s_;
        ParallelTestModule& m_;
        std::vector<EntityId> movers_;
        uint32_t ticks_ = 0;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    std::atomic<int> accepted{0}, stayedDuringTick{0};
};

static void testParallelInstances() {
    struct Result {
        std::vector<uint64_t> bytes;
        std::vector<size_t> entities;
        std::vector<MapInstanceId> where;
        std::vector<std::pair<MapInstanceId, Tick>> instances;
        uint32_t threads = 0;
        int accepted = 0, stayed = 0;
        Tick emptyTicks = 0;
    };
    auto run = [](uint32_t threads) {
        ParallelTestModule module;
        PlaySettings ps;
        ps.clientCount = 4;
        PlayMap home = PlayMap::fromScene("Home", R"({"entities": []})");
        home.map.policy = InstancingPolicy::Personal;  // an instance per player: 4 at once
        PlayMap hub = PlayMap::fromScene("Hub", R"({"entities": []})");
        PlayMap quiet = PlayMap::fromScene("Quiet", R"({"entities": []})");
        quiet.map.policy = InstancingPolicy::Manual;
        quiet.map.persistent = true;
        ps.maps = {home, hub, quiet};
        ps.network = {.latencyMs = 30};  // no jitter or loss: nothing depends on the order packets are sent in
        ps.server.instanceThreads = threads;
        ps.server.emptyTickInterval = 5;
        Result r;
        PlaySession session(module, ps);
        if (!session.start()) return r;
        ServerHost& server = session.server();
        const MapInstanceId quietId = server.openInstance("Quiet");
        const Tick quietStart = server.instance(quietId) ? server.instance(quietId)->currentTick() : 0;
        const Tick serverStart = server.currentTick();
        for (int i = 0; i < 60; ++i) {
            session.update(1.0f / 60.0f);
            r.threads = std::max(r.threads, server.tickThreads());
        }
        for (int i = 0; i < 60 * 3; ++i) session.update(1.0f / 60.0f);
        if (MapInstance* q = server.instance(quietId)) r.emptyTicks = (q->currentTick() - quietStart) * 1000 / std::max<Tick>(1, server.currentTick() - serverStart);
        for (int i = 0; i < 4; ++i) {
            r.bytes.push_back(session.client(i).stats().bytesReceived);
            r.entities.push_back(session.client(i).world().entityCount());
            r.where.push_back(session.client(i).instanceId());
        }
        for (const auto& i : server.instances()) r.instances.emplace_back(i->id(), i->currentTick());
        r.accepted = module.accepted;
        r.stayed = module.stayedDuringTick;
        return r;
    };
    const Result serial = run(1), parallel = run(4);
    std::printf("  threads %u / %u, empty instance: %.2f ticks per server tick\n", serial.threads, parallel.threads,
                static_cast<double>(serial.emptyTicks) / 1000.0);
    CHECK(serial.threads == 1 && parallel.threads == 4);  // four players at Home: four instances at once
    CHECK(serial.accepted == 4 && serial.stayed == 4);    // transfer from a tick: taken, done after it
    CHECK(serial.where.size() == 4 && serial.where[0] != kNoMapInstance && serial.where[0] == serial.where[3]);  // all in the Hub
    CHECK(serial.emptyTicks >= 150 && serial.emptyTicks <= 250);  // every 5th tick
    CHECK(serial.bytes == parallel.bytes && serial.entities == parallel.entities && serial.where == parallel.where);
    CHECK(serial.instances == parallel.instances && serial.accepted == parallel.accepted && serial.emptyTicks == parallel.emptyTicks);
}

// Running a server from outside: the admin commands (console, admin channel, the editor's tools),
// the admin channel over HTTP with its token, and the log prefix of instance code.
static std::vector<std::string> g_logLines;
static void captureLog(LogLevel, std::string_view message) { g_logLines.emplace_back(message); }

static void testServerAdmin() {
    TransferTestModule module;
    PlaySettings ps;
    ps.clientCount = 2;
    PlayMap town = PlayMap::fromScene("Town", R"({"entities": []})");
    PlayMap arena = PlayMap::fromScene("Arena", R"({"entities": []})");
    arena.map.policy = InstancingPolicy::Manual;
    ps.maps = {town, arena};
    PlaySession session(module, ps);
    CHECK(session.start());
    auto run = [&](float seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i) session.update(1.0f / 60.0f);
    };
    run(1.0f);
    ServerHost& server = session.server();
    using nlohmann::json;
    json status = runAdminCommand(server, {{"command", "status"}});
    CHECK(status.value("ok", false) && status["instances"].size() == 1 && status["instances"][0]["players"].size() == 2);
    CHECK(status["maps"].size() == 2 && status["maps"][1]["policy"] == "Manual");
    const uint32_t player = status["instances"][0]["players"][0]["id"];

    // Commands and their mistakes.
    CHECK(!runAdminCommand(server, {{"command", "create_instance"}, {"map", "Nowhere"}}).value("ok", true));
    CHECK(!runAdminCommand(server, {{"command", "fly"}}).value("ok", true));
    CHECK(!runAdminCommand(server, {{"command", "transfer_player"}, {"player", player}, {"map", "Arena"}}).value("ok", true));  // Manual: none open
    const json opened = runAdminCommand(server, {{"command", "create_instance"}, {"map", "Arena"}});
    CHECK(opened.value("ok", false) && opened.value("name", std::string()).starts_with("Arena#"));
    const uint32_t arenaId = opened.value("instance", 0u);
    CHECK(runAdminCommand(server, {{"command", "lock_instance"}, {"instance", "#" + std::to_string(arenaId)}, {"locked", true}}).value("locked", false));
    CHECK(runAdminCommand(server, {{"command", "lock_instance"}, {"instance", arenaId}, {"locked", false}}).value("ok", false));
    CHECK(runAdminCommand(server, {{"command", "transfer_player"}, {"player", player}, {"instance", arenaId}}).value("ok", false));
    run(1.0f);
    CHECK(server.instanceOf(player) && server.instanceOf(player)->id() == arenaId);

    // The console.
    std::string why;
    auto parsed = parseAdminCommand("transfer 7 #3 North", &why);
    CHECK(parsed && (*parsed)["command"] == "transfer_player" && (*parsed)["player"] == "7" && (*parsed)["instance"] == "#3" && (*parsed)["spawn"] == "North");
    parsed = parseAdminCommand("open Arena", &why);
    CHECK(parsed && (*parsed)["command"] == "create_instance" && (*parsed)["map"] == "Arena");
    parsed = parseAdminCommand("unlock 4", &why);
    CHECK(parsed && (*parsed)["locked"] == false);
    CHECK(!parseAdminCommand("transfer 7", &why) && why.starts_with("usage: transfer"));
    CHECK(!parseAdminCommand("dance", &why) && why.find("help") != std::string::npos);
    const std::string table = formatAdminAnswer({{"command", "status"}}, runAdminCommand(server, {{"command", "status"}}));
    CHECK(table.find("Arena#") != std::string::npos && table.find("players: ") != std::string::npos);
    CHECK(formatAdminAnswer({{"command", "help"}}, runAdminCommand(server, {{"command", "help"}})).find("transfer <player>") != std::string::npos);

    // The admin channel: HTTP with a token; requests wait for the server's thread (poll).
    namespace fs = std::filesystem;
    const fs::path tokenFile = fs::temp_directory_path() / "me_test_admin" / "admin.token";
    fs::remove_all(tokenFile.parent_path());
    bool created = false;
    std::string error;
    const std::string token = loadAdminToken(tokenFile, &created, &error);
    CHECK(token.size() == 32 && created);
    CHECK(loadAdminToken(tokenFile, &created, &error) == token && !created);  // the same one next time
    AdminChannel channel;
    CHECK(channel.start({.port = 0, .token = token}, &error));
    auto ask = [&](const std::string& t, const json& command) {
        auto answer = std::async(std::launch::async, [&, t, command] { return adminRequest("127.0.0.1", channel.port(), t, command); });
        while (answer.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) channel.poll(server);
        return answer.get();
    };
    const json remote = ask(token, {{"command", "list_instances"}});
    CHECK(remote.value("ok", false) && remote["instances"].size() == 2);
    const json refused = ask("wrong", {{"command", "status"}});
    CHECK(!refused.value("ok", true) && refused.value("error", std::string()).find("token") != std::string::npos);
    CHECK(ask(token, {{"command", "close_instance"}, {"instance", arenaId}}).value("ok", false) && !server.instance(arenaId));
    channel.stop();
    const json gone = adminRequest("127.0.0.1", channel.port(), token, {{"command", "status"}}, 500);
    CHECK(!gone.value("ok", true));
    fs::remove_all(tokenFile.parent_path());

    // Instance code logs with the instance's name in front (C# names it itself: not twice).
    g_logLines.clear();
    const LogLevel level = logLevel();
    setLogLevel(LogLevel::Warn);
    setLogSink(captureLog);
    {
        const LogContext context("Town#1");
        logWarn("hello");
        logWarn("[Town#1] from C#");
    }
    logWarn("outside");
    setLogSink(nullptr);
    setLogLevel(level);
    CHECK(g_logLines.size() == 3 && g_logLines[0] == "[Town#1] hello" && g_logLines[1] == "[Town#1] from C#" && g_logLines[2] == "outside");
}

static void testMapCells() {
    namespace fs = std::filesystem;
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World w(reg);
    auto at = [&](Vec3 p) {
        const EntityId e = w.create();
        w.add<Transform>(e)->position = p;
        return e;
    };
    at({10, 0, 10});                            // cell 0, 0
    at({300, 0, -10});                          // cell 1, -1
    at({-1, 0, 0});                             // cell -1, 0
    const EntityId sun = at({0, 50, 0});
    w.add<DirectionalLight>(sun);               // always relevant: the whole map
    const EntityId camera = at({500, 2, 500});
    w.add<Camera>(camera);                      // the client's camera: the whole map
    const EntityId settings = w.create();       // no position
    (void)settings;
    nlohmann::json scene = scene::saveWorld(w, true);
    scene["folders"] = nlohmann::json::array({"Lights"});
    const CellSplit split = splitIntoCells(scene, 256.0f, &reg);
    CHECK(split.global["entities"].size() == 3 && split.global["folders"].size() == 1);
    CHECK(split.cells.size() == 3 && split.cells.count(CellCoord{0, 0}) && split.cells.count(CellCoord{1, -1}) && split.cells.count(CellCoord{-1, 0}));
    CHECK(cellOf({-0.5f, 0, 255.9f}, 256.0f) == (CellCoord{-1, 0}) && cellFileName(CellCoord{-2, 5}) == "-2_5.cell");
    CHECK(cellsFolderOf("Assets/Maps/Overworld.map") == "Assets/Maps/Overworld.cells");

    const fs::path root = fs::temp_directory_path() / "me_test_map_cells";
    fs::remove_all(root);
    const fs::path folder = root / "Assets" / "Maps" / "Overworld.cells";
    CHECK(saveCells(folder, split, 256.0f, nullptr));
    CellIndex index;
    CHECK(index.read(folder) && index.cells.size() == 3);
    const CellIndex::Entry* e = index.find(CellCoord{1, -1});
    CHECK(e && e->entities == 1 && e->boundsMin.x == 300.0f);
    std::vector<CellCoord> loaded;
    CHECK(loadCells(folder, nullptr, &loaded)["entities"].size() == 6 && loaded.size() == 3);
    const CellRegion region{{0, -1}, {1, 0}};
    loaded.clear();
    CHECK(loadCells(folder, &region, &loaded)["entities"].size() == 5 && loaded.size() == 2);  // global 3 + two cells

    // A streaming map: the server loads its scenes and every cell.
    MapDefinition map = MapDefinition::fromScene("Overworld", "");
    map.scenes.clear();
    map.streaming.enabled = true;
    map.cells = "Assets/Maps/Overworld.cells";
    const std::vector<nlohmann::json> scenes = loadMapScenes(map, root);
    size_t total = 0;
    for (const auto& s : scenes) total += s["entities"].size();
    CHECK(total == 6);
    // The asset database leaves the cells alone (no .meta files: they are the map's data).
    AssetDatabase assets;
    CHECK(assets.open(root));
    CHECK(!fs::exists(folder / "0_0.cell.meta") && !fs::exists(fs::path(folder) += ".meta"));
    assets.close();
    fs::remove_all(root);
}

// Streaming the cells of an open world on a client: rings, what is loaded per level, the worker,
// the per-frame budget, the memory budget, and a play session whose clients stream.
static nlohmann::json streamingRow(const ComponentRegistry& reg, int cells, float cellSize) {
    World w(reg);
    for (int x = 0; x < cells; ++x) {
        const float cx = (static_cast<float>(x) + 0.5f) * cellSize;
        const EntityId rock = w.create();  // static with a collider
        w.add<Transform>(rock)->position = {cx, 0, 10};
        w.add<Collider>(rock);
        w.add(reg.idOf(kStaticName), rock);
        const EntityId bush = w.create();  // static decoration
        w.add<Transform>(bush)->position = {cx + 5, 0, 20};
        w.add<Model>(bush);
        w.add(reg.idOf(kStaticName), bush);
        const EntityId npc = w.create();  // replicated: the server sends it, a cell never loads it on a client
        w.add<Transform>(npc)->position = {cx, 0, 30};
    }
    return scene::saveWorld(w, true);
}

static void testCellStreaming() {
    namespace fs = std::filesystem;
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerPhysicsComponents(reg);
    reg.finalize();
    const float size = 100.0f;
    const fs::path folder = fs::temp_directory_path() / "me_test_streaming" / "Row.cells";
    fs::remove_all(folder.parent_path());
    CHECK(saveCells(folder, splitIntoCells(streamingRow(reg, 12, size), size, &reg), size, nullptr));
    CellIndex index;
    CHECK(index.read(folder) && index.cells.size() == 12);
    for (auto& e : index.cells)
        if (e.cell.x == 6) e.hlod = 0xABCDEFull;  // a baked HLOD for cell 6
    CHECK(index.write(folder));

    World client(reg);
    client.useLocalIdRange();
    StreamingSettings settings;
    settings.fullDistance = 100;     // cells 0..1 around x = 50
    settings.reducedDistance = 300;  // ..3
    settings.hlodDistance = 700;     // cell 6 has an HLOD
    settings.entitiesPerFrame = 3;
    CellStreamer streamer(cellsFromFolder(folder), settings);
    auto settle = [&](Vec3 center) {
        for (int i = 0; i < 400; ++i) {
            streamer.update(client, center);
            if (streamer.stats().pending == 0 && i > 2) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    // A frame creates at most entitiesPerFrame entities. (The first one may already find a cell loaded: without threads
    // always, with them when the worker is quick.)
    streamer.update(client, {50, 0, 0});
    const size_t firstFrame = client.entityCount();
    CHECK(firstFrame <= 3u);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    streamer.update(client, {50, 0, 0});
    CHECK(client.entityCount() <= firstFrame + 3u);
    settle({50, 0, 0});
    CHECK(streamer.levelOf({0, 0}) == CellLevel::Full && streamer.levelOf({1, 0}) == CellLevel::Full);
    CHECK(streamer.levelOf({2, 0}) == CellLevel::Reduced && streamer.levelOf({3, 0}) == CellLevel::Reduced);
    CHECK(streamer.levelOf({4, 0}) == CellLevel::None && streamer.levelOf({6, 0}) == CellLevel::Hlod);
    CHECK(streamer.levelOf({11, 0}) == CellLevel::None);
    // Full: rock with its collider + bush; reduced: the same without colliders; never the NPC.
    const ComponentId colliderId = reg.idOf(kColliderName), modelId = reg.idOf(kModelName);
    CHECK(client.entitiesWith(colliderId).size() == 2);  // cells 0 and 1
    CHECK(client.entityCount() == 2 * 2 + 2 * 2 + 1);    // full + reduced + one HLOD entity
    bool hlodMesh = false;
    for (EntityId e : client.entitiesWith(modelId)) hlodMesh |= client.get<Model>(e)->mesh == 0xABCDEFull;
    CHECK(hlodMesh);
    CHECK(streamer.stats().full == 2 && streamer.stats().reduced == 2 && streamer.stats().hlod == 1 && streamer.stats().bytes > 0);

    // Hysteresis: a little farther, nothing changes; far away, everything around the old place goes.
    settle({60, 0, 0});
    CHECK(streamer.levelOf({1, 0}) == CellLevel::Full && streamer.levelOf({0, 0}) == CellLevel::Full);
    settle({1150, 0, 0});
    CHECK(streamer.levelOf({0, 0}) == CellLevel::None && streamer.levelOf({11, 0}) == CellLevel::Full);
    // The memory budget: only the nearest cells stay.
    StreamingSettings tight = settings;
    tight.memoryBudget = streamer.stats().bytes / 3;
    streamer.unloadAll(client);
    CHECK(client.entityCount() == 0);
    CellStreamer small(cellsFromFolder(folder), tight);
    for (int i = 0; i < 300; ++i) {
        small.update(client, {1150, 0, 0});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(small.stats().bytes <= tight.memoryBudget && small.levelOf({11, 0}) == CellLevel::Full);
    small.unloadAll(client);
    fs::remove_all(folder.parent_path());

    // A play session with a streaming map: the server holds every cell, clients stream around their camera.
    TransferTestModule module;
    PlaySettings ps;
    PlayMap world = PlayMap::fromScene("Open", R"({"entities": []})");
    world.map.streaming = {true, size};
    auto split = std::make_shared<CellSplit>(splitIntoCells(streamingRow(reg, 12, size), size, &reg));
    {
        World g(reg);  // the camera: global, at the start of the row
        const EntityId cam = g.create();
        g.add<Transform>(cam)->position = {50, 2, 0};
        g.add<Camera>(cam);
        g.add(reg.idOf(kClientOnlyName), cam);
        split->global = scene::saveWorld(g, true);
    }
    world.cells = split;
    ps.maps = {world};
    PlaySession session(module, ps);
    CHECK(session.start());
    for (int i = 0; i < 90; ++i) {
        session.update(1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(session.server().defaultInstance()->world().entitiesWith(session.components().idOf(kColliderName)).size() == 12);  // every rock collides on the server
    ClientHost& c = session.client(0);
    CHECK(c.cellStreamer() != nullptr);
    if (c.cellStreamer()) {
        CHECK(c.cellStreamer()->levelOf({0, 0}) == CellLevel::Full && c.cellStreamer()->levelOf({11, 0}) == CellLevel::None);
        CHECK(c.streamingCenter().x == 50.0f);  // the camera
    }
}

static void testFoliageFiles() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "me_test_grass.foliage";
    std::vector<FoliageInstance> in = {{{1, 0, 2}, 0.5f, 1.2f}, {{-3, 0.5f, 4}, 1.5f, 0.8f}};
    CHECK(writeFoliage(file, in));
    std::vector<FoliageInstance> out;
    CHECK(readFoliage(file, out) && out.size() == 2 && out[1].position.y == 0.5f && out[1].yaw == 1.5f && out[1].scale == 0.8f);
    CHECK(AssetDatabase::typeFromExtension(file) == AssetType::Foliage);
    fs::remove(file);
}

// The player's display settings the game client reads from prefs.json at start (C# DisplaySettings writes them).
static void testDisplayPrefs() {
    int32_t w = 0, h = 0;
    CHECK(parseResolution("1920x1080", w, h) && w == 1920 && h == 1080);
    CHECK(parseResolution(" 2560 X 1440 ", w, h) && w == 2560 && h == 1440);
    CHECK(!parseResolution("1920x", w, h) && !parseResolution("x1080", w, h) && !parseResolution("100x100", w, h));
    CHECK(!parseResolution("1920x1080x3", w, h) && !parseResolution("-1920x1080", w, h) && !parseResolution("99999999x1080", w, h));

    DisplayPrefs d;
    CHECK(!readDisplayPrefs(nlohmann::json::object(), d) && d.mode == -1 && d.width == 0 && d.vsync == -1);
    CHECK(!readDisplayPrefs(nlohmann::json::array(), d));
    const nlohmann::json all = {{"display.windowMode", "fullscreen"}, {"display.resolution", "1280x720"}, {"display.vsync", false}, {"volume", 0.5}};
    CHECK(readDisplayPrefs(all, d) && d.mode == 2 && d.width == 1280 && d.height == 720 && d.vsync == 0);
    const nlohmann::json wrong = {{"display.windowMode", "huge"}, {"display.resolution", "big"}, {"display.vsync", "yes"}};
    CHECK(!readDisplayPrefs(wrong, d) && d.mode == -1 && d.width == 0 && d.height == 0 && d.vsync == -1);
    CHECK(readDisplayPrefs({{"display.windowMode", "borderless"}}, d) && d.mode == 1 && d.width == 0 && d.vsync == -1);
}

// The control table the editor binds input actions to (the C# side has the same one).
static void testInputControls() {
    CHECK(sizeof(InputState) == 4768);  // = NativeInput.Size in C# (Devices.cs)
    const InputControlInfo* space = findInputControl("Keyboard/Space");
    CHECK(space && space->code == 44 && space->kind == InputControlKind::Button);
    CHECK(keyboardControl(26) && std::string_view(keyboardControl(26)->path) == "Keyboard/W");
    CHECK(mouseButtonControl(kMouseRight) && std::string_view(mouseButtonControl(kMouseRight)->path) == "Mouse/Right");
    CHECK(gamepadButtonControl(kGamepadSouth) && std::string_view(gamepadButtonControl(kGamepadSouth)->path) == "Gamepad/South");
    const InputControlInfo* stick = findInputControl("Gamepad/LeftStick");
    CHECK(stick && stick->kind == InputControlKind::Vector2);
    CHECK(findInputControl("Keyboard/Nope") == nullptr);
    // paths are unique
    std::vector<std::string_view> paths;
    for (const InputControlInfo& c : inputControls()) paths.push_back(c.path);
    std::sort(paths.begin(), paths.end());
    CHECK(std::adjacent_find(paths.begin(), paths.end()) == paths.end());
    // releaseAll: held things go up in this frame
    InputState s;
    s.clear();
    s.keys[26] = 1;
    s.mouseButtons = 1u << kMouseLeft;
    s.releaseAll();
    CHECK(s.keys[26] == 0 && s.released[26] == 1 && s.mouseButtons == 0 && (s.mouseReleased & 1u) != 0);
    s.endFrame();
    CHECK(s.released[26] == 0 && s.mouseReleased == 0);
    CHECK(findInputControl("Touch/Press") && findInputControl("Touch/Press")->device == InputDevice::Touch);
    CHECK(std::string_view(inputDeviceName(InputDevice::Touch)) == "Touch");
    // several gamepads: the single fields are all of them together
    s.clear();
    s.gamepads[0].connected = s.gamepads[2].connected = 1;
    s.gamepads[0].buttons = s.gamepads[0].pressed = 1u << kGamepadSouth;
    s.gamepads[2].buttons = s.gamepads[2].pressed = 1u << kGamepadEast;
    s.gamepads[0].axes[kGamepadLeftX] = 0.3f;
    s.gamepads[2].axes[kGamepadLeftX] = -0.8f;
    s.mergeGamepads();
    CHECK(s.gamepadConnected == 1 && s.gamepadButtons == ((1u << kGamepadSouth) | (1u << kGamepadEast)));
    CHECK(s.gamepadPressed == s.gamepadButtons && s.gamepadAxes[kGamepadLeftX] == -0.8f);
    s.takeGamepadPresses(1u << kGamepadSouth);  // the UI used it
    CHECK((s.gamepadPressed & (1u << kGamepadSouth)) == 0 && s.gamepads[0].pressed == 0 && s.gamepads[2].pressed != 0);
    s.releaseAll();
    CHECK(s.gamepads[0].buttons == 0 && s.gamepads[0].released == (1u << kGamepadSouth) && s.gamepads[2].axes[kGamepadLeftX] == 0.0f);
    s.endFrame();
    CHECK(s.gamepads[0].released == 0 && s.gamepads[2].pressed == 0);
    // what the game asks of the motors and what on-screen controls hold last one frame, the device used last stays
    s.usedDevice(kDeviceGamepad, 2);
    s.usedDevice(kDeviceTouch);
    s.gamepads[2].rumble[kRumbleRightTrigger] = 1.0f;
    s.holdOnScreen(inputActionHash("Player/Jump", 11), -1, 1.0f, 0.0f);
    CHECK(s.onScreenCount == 1 && s.onScreen[0].action == 0x71661da5u);
    s.endFrame();
    CHECK(s.onScreenCount == 0 && s.gamepads[2].rumble[kRumbleRightTrigger] == 0.0f && s.lastDevice == kDeviceTouch && s.lastGamepad == 2);
    for (int i = 0; i < InputState::kMaxOnScreen + 5; ++i) s.holdOnScreen(1, -1, 1.0f, 0.0f);
    CHECK(s.onScreenCount == static_cast<uint32_t>(InputState::kMaxOnScreen));
    // touches: an ended one stays one frame, edges and movement last one frame
    s.clear();
    s.touchCount = 2;
    s.touches[0] = {1, kTouchDown | kTouchBegan | kTouchMoved, 10.0f, 20.0f, 1.0f, 2.0f, 1.0f};
    s.touches[1] = {2, kTouchEnded, 30.0f, 40.0f, 0.0f, 0.0f, 1.0f};
    s.endFrame();
    CHECK(s.touchCount == 1 && s.touches[0].id == 1 && s.touches[0].phase == kTouchDown && s.touches[0].deltaX == 0.0f);
    s.releaseAll();  // focus lost: the finger is up this frame
    CHECK(s.touches[0].phase == kTouchEnded);
    s.endFrame();
    CHECK(s.touchCount == 0);
    // simulated input (play_input): written into whatever InputState the client reads, held for
    // its time but always seen at least once, replaced by the same action, released
    {
        ComponentRegistry reg2;
        registerBuiltins(reg2);
        reg2.finalize();
        LoopbackNetwork net;
        RpcRegistry rpcs;
        ClientHost client(net.connect(), reg2, rpcs);
        client.simulateAction("Player/Jump", 1.0f, 0.0f, 0.1);
        client.update(0.5f);  // a slow frame: the press has not been read yet, so it stays
        InputState& in = client.input();  // no device: the client's own (cleared) state, plus the simulated actions
        CHECK(in.simulatedCount == 1 && std::string_view(in.simulated[0].name) == "Player/Jump" && in.simulated[0].x == 1.0f);
        client.update(0.5f);  // seen and expired
        CHECK(client.input().simulatedCount == 0);
        client.simulateAction("Move", 0.0f, 1.0f, 0.0);  // until released
        client.simulateAction("Move", 0.5f, 0.5f, 0.0);  // the same action: replaced
        InputState device;
        device.clear();
        client.setInput(&device);
        for (int i = 0; i < 5; ++i) client.update(1.0f);
        CHECK(client.input().simulatedCount == 1 && device.simulated[0].x == 0.5f && client.simulatedActions().size() == 1);
        for (int i = 0; i < 12; ++i) client.simulateAction("A" + std::to_string(i), 1.0f, 0.0f, 0.0);
        CHECK(client.simulatedActions().size() == static_cast<size_t>(InputState::kSimulatedCount));  // the oldest dropped
        client.releaseSimulated("A11");
        CHECK(client.simulatedActions().size() == static_cast<size_t>(InputState::kSimulatedCount) - 1);
        client.releaseSimulated();
        CHECK(client.input().simulatedCount == 0);
        client.setInput(nullptr);
    }
    // the simulated mouse / keyboard (play_pointer, ui_interact) go in once a frame, at the start of update():
    // what the UI masks after that (a Modal document) stays masked for every later input() of the frame (E45)
    {
        ComponentRegistry reg2;
        registerBuiltins(reg2);
        reg2.finalize();
        LoopbackNetwork net;
        RpcRegistry rpcs;
        ClientHost client(net.connect(), reg2, rpcs);
        for (bool device : {true, false}) {
            InputState deviceState;
            deviceState.clear();
            client.setInput(device ? &deviceState : nullptr);
            ClientHost::SimulatedStep down;
            down.kind = ClientHost::SimulatedStep::Kind::Button;
            down.code = kMouseLeft;
            down.down = true;
            client.queueSimulated(down);
            ClientHost::SimulatedStep key;
            key.kind = ClientHost::SimulatedStep::Kind::Key;
            key.code = 44;  // Space
            key.down = true;
            client.queueSimulated(key);
            client.update(0.016f);  // the button goes down
            InputState& in = client.input();
            CHECK((in.mouseButtons & (1u << kMouseLeft)) && (in.mousePressed & (1u << kMouseLeft)));
            in.mouseButtons = in.mousePressed = 0;  // what UiWorld::processInput does under a Modal document
            CHECK(client.input().mouseButtons == 0 && client.input().mousePressed == 0);  // game code: still masked
            if (device) deviceState.endFrame();
            client.update(0.016f);  // the key goes down; the button is still held, written again
            CHECK((client.input().mouseButtons & (1u << kMouseLeft)) && client.input().mousePressed == 0);
            CHECK(client.input().keys[44] == 1 && client.input().pressed[44] == 1);
            std::memset(client.input().keys, 0, sizeof(InputState::keys));
            std::memset(client.input().pressed, 0, sizeof(InputState::pressed));
            CHECK(client.input().keys[44] == 0 && client.input().pressed[44] == 0);
            ClientHost::SimulatedStep release;
            release.kind = ClientHost::SimulatedStep::Kind::Release;
            client.queueSimulated(release);
            if (device) deviceState.endFrame();
            client.update(0.016f);  // everything goes up
            CHECK(client.input().mouseButtons == 0 && (client.input().mouseReleased & (1u << kMouseLeft)) && client.input().keys[44] == 0);
            if (device) deviceState.endFrame();
            client.update(0.016f);  // the player's devices again
            CHECK(client.input().simulatedDevices == 0 && !client.simulatingDevices());
        }
        client.setInput(nullptr);
    }
}

static void testSdkPackage(const std::filesystem::path& project) {
    PackageCatalog& catalog = PackageCatalog::instance();
    catalog.scanProject(project);
    const PackageManifest* m = catalog.find("com.example.hello");
    CHECK(m != nullptr && m->source == PackageSource::Project);
    if (!m) return;
    std::string error;
    const PackageEntry* entry = catalog.loadRuntime(*m, &error);
    if (!entry) std::printf("  %s\n", error.c_str());
    CHECK(entry != nullptr && entry->abiVersion == kPackageAbiVersion && entry->create != nullptr);
    PackageSet packages;  // project packages are on unless switched off
    std::vector<std::string> warnings;
    packages.load(ProjectSettings{}, kContextServer | kContextClient, &warnings);
    for (const auto& w : warnings) std::printf("  %s\n", w.c_str());
    CHECK(packages.enabled("com.example.hello") && packages.find("com.example.hello") != nullptr);
    ComponentRegistry reg;
    registerBuiltins(reg);
    packages.registerComponents(reg);
    reg.finalize();
    CHECK(reg.find("Hello") != nullptr);

    // its signing key is revoked while the library is loaded: no longer used, and an update with a trusted key does not
    // bring the old library in memory back
    packages.clear();
    PackageSigningKey leaked, fresh;
    CHECK(generatePackageSigningKey(leaked) && generatePackageSigningKey(fresh));
    CHECK(signPackage(m->folder, leaked, &error));
    catalog.forgetSignatures();
    CHECK(catalog.loadRuntime(*m, &error) == entry);
    catalog.setRevokedKeys({{packagePublicKeyText(leaked.publicKey), "2026-12-23", "leaked"}});
    CHECK(catalog.loadRuntime(*m, &error) == nullptr && error.find("not trusted any more") != std::string::npos);
    CHECK(signPackage(m->folder, fresh, &error));
    catalog.forgetSignatures();
    CHECK(catalog.loadRuntime(*m, &error) == nullptr && error.find("restart the editor") != std::string::npos);
    catalog.setRevokedKeys({});
    std::filesystem::remove(m->folder / kPackageSignatureFile);
    catalog.forgetSignatures();
}

int main(int argc, char** argv) {
    me::navtest::installCrashReport();  // a crash prints its stack
    std::filesystem::path sdkProject;
    std::string_view only;  // --only TEXT: the tests whose name contains it
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--only") only = argv[i + 1];
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--sdk-project") sdkProject = argv[i + 1];
    struct Test {
        const char* name;
        std::function<void()> fn;
    };
    Test tests[] = {
        {"bitstream", testBitStream},
        {"loopback ordering", testLoopbackOrdering},
        {"replication converges under loss", testReplicationConverges},
        {"angles wrap when replicated", testAnglesWrap},
        {"rotations (quaternions, wire format, old scenes)", testRotations},
        {"transient quaternion fields", testTransientQuat},
        {"Model defaults and the version 4 upgrade", testModelDefaults},
        {"attachments and prefabs with parts", testAttachments},
        {"schema mismatch rejected", testSchemaMismatchIsRejected},
        {"authentication in the handshake", testAuthenticationHandshake},
        {"handshake without authentication", testHandshakeWithoutAuthentication},
        {"limits against abusive clients", testClientLimits},
#ifndef __EMSCRIPTEN__
        {"a refused client frees its slot (ENet)", testEnetRefusedClientFreesSlot},
#endif
        {"secure channel (key exchange, sealed packets, replays)", testSecureChannel},
#ifndef __EMSCRIPTEN__
        {"encrypted connections over ENet", testEnetEncryption},
        {"unreliable messages are all sent (ENet)", testEnetSendsEverything},
        {"HTTP server: stopping with clients connected", testHttpServerStop},
        {"port mapping (NAT-PMP, UPnP) for host co-op", testPortMapping},
#ifndef _WIN32
        {"HTTP server: a child process does not keep the port", testHttpServerChildProcess},
#endif
        {"rendezvous, hole punching and relay for host co-op", testRendezvous},
        {"IPv4 and IPv6 on one port, connections per address (ENet)", testEnetAddresses},
#endif
        {"game type and local network settings", testGameTypeSettings},
        {"client.json and server.json", testConnectionFiles},
        {"local game: client with a local server (GameSession)", testLocalServerGame},
        {"network settings: every limit is a setting", testLimitsAreSettings},
        {"local game: host co-op (a second transport, guests)", testHostCoop},
        {"local game: server loops (frame, after commands, own thread)", testLocalServerLoops},
        {"play mode: Session (menu, StartLocal, Connect, Leave)", testPlayModeSession},
        {"split screen: parts, numbers and devices of the players (LocalPlayers)", testLocalPlayers},
        {"split screen: a connection and an account per player (GameSession)", testSplitScreenSession},
        {"split screen: play mode (PlaySession)", testSplitScreenPlayMode},
        {"pause and time scale", testPauseAndTimeScale},
        {"saved games (slots, Transient, load, .bak, other versions)", testSaveGames},
        {"native demo gameplay", testNativeDemoGameplay},
#ifndef __EMSCRIPTEN__
        {"gameplay over UDP (ENet)", testEnetGameplay},
#endif
        {"scenes, prefabs and assets", testScenesAndAssets},
        {"physics world (Jolt)", testPhysicsWorld},
        {"character drive (root motion of actions)", testCharacterDrive},
        {"physics zones (triggers)", testPhysicsTriggers},
        {"physics collision layers", testPhysicsLayers},
        {"physics queries (overlaps, sphere cast)", testPhysicsQueries},
        {"physics joints (hinge, slider, distance, breaking welds)", testPhysicsJoints},
        {"physics joints (cone, six degrees of freedom, gears, pulleys, several on one body)", testPhysicsJointsMore},
        {"physics joint motors (cone, six degrees of freedom), reference pose, ignored entities", testPhysicsJointMotors},
        {"collider shapes (cylinder, tapered, hull, plane), rotated", testColliderShapes},
        {"several colliders on one body", testColliderParts},
        {"several colliders on one body, on clients", testColliderPartsOnClients},
        {"character prediction and correction", testCharacterPrediction},
        {"modules and project settings", testModulesAndSettings},
        {"profiler", testProfiler},
        {"profiler details", testProfilerDetails},
        {"performance", testPerformance},
        {"C++ sampling", testSampling},
        {"remote profiler", testRemoteProfiler},
        {"package manifest license", testPackageManifestLicense},
        {"a future package's metric", testFuturePackageMetric},
        {"event bus", testEventBus},
        {"events in server / client hosts", testEventsInHosts},
        {"scene layers (ClientOnly, Static, ServerOnly)", testSceneLayers},
        {"replication fingerprint (bytes on the wire)", testReplicationFingerprint},
        {"delta fields (crowds)", testDeltaFields},
        {"crowd replication", testCrowdReplication},
        {"crowd sheets", testCrowdSheets},
        {"far crowds", testFarCrowds},
        {"adaptive budget", testAdaptiveBudget},
        {"map files and the map registry", testMapFiles},
        {"instancing policies", testInstancePolicies},
        {"moving players between maps", testMapTransfer},
        {"map events and global (process) game code", testMapEventsAndGlobalCode},
        {"play mode: start maps per client, instance statistics", testPlaySessionStartMaps},
        {"map instances ticking in parallel", testParallelInstances},
        {"server admin: commands, console, admin channel", testServerAdmin},
        {"cells of streaming maps", testMapCells},
        {"streaming cells on clients", testCellStreaming},
        {"foliage files", testFoliageFiles},
        {"world structural changes", testStructuralChanges},
        {"interest grid (incremental)", testInterestGrid},
        {"simulation cells (sleep, level of detail)", testSimulationCells},
        {"per-entity view distance (Relevance)", testRelevance},
        {"NPCs in sleeping cells", testSleepingCells},
        {"input controls", testInputControls},
        {"display settings in the player's prefs", testDisplayPrefs},
        {"system schedule (phases, order)", testSystemSchedule},
        {"world storage (sparse pages, handles, views)", testWorldStorage},
        {"job system (jobs, parallelFor, worker pool)", testJobSystem},
        {"asset manager (loading, hot reload, memory)", testAssetManager},
        {"assets by type and folder, text assets", testAssetListing},
        {"asset index read apart from taking it over", testAssetScan},
        {"package built against the SDK", [&] {
             if (sdkProject.empty()) std::printf("  skipped (no --sdk-project: build.bat test builds one)\n");
             else testSdkPackage(sdkProject);
         }},
    };
    setLogLevel(LogLevel::Warn);
    // Engine packages: package.json files in the source tree, libraries next to this executable.
    PackageCatalog::instance().scanEngine(ME_PACKAGES_DIR, native::executableDirectory());
    for (const auto& e : PackageCatalog::instance().scanErrors()) std::printf("package scan: %s\n", e.c_str());
#ifdef __EMSCRIPTEN__
    // The web build has no threads (cmake/Web.cmake): tests that start threads themselves, or check what only runs on
    // threads (the HTTP admin channel, the sampling profiler), are left out there.
    const std::string_view needThreads[] = {"authentication in the handshake", "remote profiler", "server admin: commands, console, admin channel",
                                            "C++ sampling", "job system (jobs, parallelFor, worker pool)", "profiler details", "performance"};
#endif
    for (auto& t : tests) {
        if (std::string_view(t.name).find(only) == std::string_view::npos) continue;
        int before = g_failures;
#ifdef __EMSCRIPTEN__
        if (std::find(std::begin(needThreads), std::end(needThreads), std::string_view(t.name)) != std::end(needThreads)) {
            std::printf("[ SKIP ] %s (needs threads)\n", t.name);
            continue;
        }
#endif
        std::printf("[ RUN  ] %s\n", t.name);
        std::fflush(stdout);  // a crash still shows which test it was
#ifdef __EMSCRIPTEN__
        try {  // (Node.js shows an uncaught C++ exception without its message)
            t.fn();
        } catch (const std::exception& e) {
            std::printf("  exception: %s\n", e.what());
            ++g_failures;
        }
#else
        t.fn();
#endif
        std::printf("[ %s ] %s\n", g_failures == before ? " OK " : "FAIL", t.name);
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
