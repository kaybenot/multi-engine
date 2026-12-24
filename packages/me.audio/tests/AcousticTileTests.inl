// Baked acoustics in tiles (included by AudioTests.cpp): splitting a volume, the file with its table, and AudioSystem
// keeping the tiles around the listener in memory.

namespace {

// Bakes nothing: a version 1 file with the volume it was asked for and a payload that names it. No floor west of x = -90.
bool fakeBake(const AcousticBakeInput& input, AcousticBakeResult& out, const std::function<bool(float)>& progress, std::string* error) {
    const AcousticProbeVolume& v = input.volume;
    if (v.center.x + v.axes[0].x < -90.0f) {
        out.empty = true;
        *error = "no floor";
        return false;
    }
    if (progress && !progress(0.5f)) {
        *error = "cancelled";
        return false;
    }
    auto put = [&](const void* data, size_t n) { out.data.insert(out.data.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + n); };
    put("MEAC", 4);
    const uint32_t header[4] = {1, 3, 1, 10};
    put(header, sizeof(header));
    const float volume[14] = {v.center.x,  v.center.y,  v.center.z,  v.axes[0].x, v.axes[0].y, v.axes[0].z, v.axes[1].x,
                              v.axes[1].y, v.axes[1].z, v.axes[2].x, v.axes[2].y, v.axes[2].z, v.spacing,   v.height};
    put(volume, sizeof(volume));
    put(&v.center.x, 4);
    out.probes = 10;
    return true;
}

// A client world without a network: what AudioSystem needs of its host.
struct TestHost final : WorldHost {
    explicit TestHost(World& w) : world(w) {}
    World& hostWorld() override { return world; }
    const World& hostWorld() const override { return world; }
    bool hostIsServer() const override { return false; }
    double hostTime() const override { return 0.0; }
    bool hostPaused() const override { return false; }
    bool hostTransform(EntityId e, Transform& out) const override {
        const auto* t = static_cast<const Transform*>(world.get(world.registry().idOf(kTransformName), e));
        if (t) out = *t;
        return t != nullptr;
    }
    PhysicsWorld* hostPhysics() const override { return nullptr; }
    void addHostSystem(std::unique_ptr<HostSystem>) override {}
    const SystemSchedule& hostSystems() const override { return schedule; }
    World& world;
    SystemSchedule schedule;
};

struct ProbeSpatializer final : Spatializer {
    const char* name() const override { return "probes"; }
    bool start(const SpatializerSetup&, std::string*) override { return true; }
    void stop() override {}
    std::unique_ptr<SpatialVoice> createVoice(uint32_t) override { return nullptr; }
    void setProbes(const std::vector<std::shared_ptr<const std::vector<uint8_t>>>& p) override { probes = p; }
    std::vector<std::shared_ptr<const std::vector<uint8_t>>> probes;
};

void testAcousticTiles(AssetDatabase& assets, const fs::path& root) {
    AcousticProbeVolume v;
    v.center = {0, 5, 0};
    v.axes[0] = {128, 0, 0};  // 256 x 10 x 100 m
    v.axes[1] = {0, 5, 0};
    v.axes[2] = {0, 0, 50};
    v.spacing = 4.0f;
    // ---- splitting
    CHECK(splitAcousticVolume(v, 0.0f, 16.0f).size() == 1 && splitAcousticVolume(v, 256.0f, 16.0f).size() == 1);
    const std::vector<AcousticProbeVolume> tiles = splitAcousticVolume(v, 64.0f, 16.0f);
    CHECK(tiles.size() == 8);  // 4 x 2
    CHECK(near(tiles[0].center.x, -88.0f) && near(tiles[0].axes[0].x, 40.0f));   // -128..-48: the overlap only inwards
    CHECK(near(tiles[1].center.x, -32.0f) && near(tiles[1].axes[0].x, 48.0f));   // -80..16
    CHECK(near(tiles[0].center.z, -17.0f) && near(tiles[0].axes[2].z, 33.0f) && near(tiles[0].center.y, 5.0f) && near(tiles[0].spacing, 4.0f));
    // turned a quarter around Y, the tiles follow the volume's axes
    AcousticProbeVolume turned = v;
    turned.axes[0] = {0, 0, -128};
    turned.axes[2] = {50, 0, 0};
    const std::vector<AcousticProbeVolume> turnedTiles = splitAcousticVolume(turned, 64.0f, 0.0f);
    CHECK(turnedTiles.size() == 8 && near(turnedTiles[0].center.z, 96.0f) && near(turnedTiles[0].center.x, -25.0f));
    // ---- distances
    CHECK(near(distanceToVolume(v, {100, 5, 20}), 0.0f) && near(distanceToVolume(v, {131, 5, 54}), 5.0f) && near(distanceToVolume(v, {0, 13, 0}), 3.0f));

    // ---- what is in a file, at its end
    {
        std::vector<uint8_t> data(100, uint8_t{7});  // (longer than the header)
        AcousticProbeDetails none, out;
        CHECK(!readAcousticProbeDetails(data, out) && !readAcousticProbeDetails(std::vector<uint8_t>{}, out));
        AcousticProbeDetails in;
        in.probes = {{{1, 2, 3}, 4.0f}, {{5, 6, 7}, 8.0f}};
        in.sounds.push_back({{{9, 10, 11}, 12.0f}, 2});
        appendAcousticProbeDetails(data, in);
        CHECK(readAcousticProbeDetails(data, out) && out.probes.size() == 2 && out.sounds.size() == 1);
        CHECK(out.probes.size() == 2 && near(out.probes[1].position.y, 6.0f) && near(out.probes[1].radius, 8.0f));
        CHECK(out.sounds.size() == 1 && near(out.sounds[0].position.z, 11.0f) && near(out.sounds[0].radius, 12.0f) && out.sounds[0].order == 2);
        std::vector<uint8_t> damaged = data;
        damaged[100] = 200;  // more probes than there are bytes
        CHECK(!readAcousticProbeDetails(damaged, out) && out.probes.empty());
        std::vector<uint8_t> empty(100, uint8_t{7});
        appendAcousticProbeDetails(empty, {});
        CHECK(readAcousticProbeDetails(empty, out) && out.probes.empty() && out.sounds.empty());
    }

    // ---- the file: one tile stays the spatializer's own file
    AcousticBakeInput input;
    input.volume = v;
    AcousticBakeResult whole, baked;
    std::string error;
    CHECK(bakeAcousticTiles(fakeBake, input, 0.0f, 16.0f, whole, {}, &error));
    AcousticProbeInfo info;
    CHECK(readAcousticProbeInfo(whole.data, info) && info.version == 1);
    float last = 0.0f;
    CHECK(bakeAcousticTiles(fakeBake, input, 32.0f, 0.0f, baked, [&](float p) {
        CHECK(p >= last);
        last = p;
        return true;
    }, &error));
    CHECK(near(last, 1.0f));
    // 8 x 4 tiles of 32 x 25 m, without the column that has no floor (its east side at -96)
    CHECK(baked.probes == 280 && baked.summary.find("28 tiles") != std::string::npos);
    CHECK(!bakeAcousticTiles(fakeBake, input, 32.0f, 0.0f, whole, [](float) { return false; }, &error) && error == "cancelled");
    AcousticBakeInput nowhere = input;
    nowhere.volume.center.x = -400.0f;
    CHECK(!bakeAcousticTiles(fakeBake, nowhere, 32.0f, 0.0f, whole, {}, &error) && whole.empty && error == "no floor");

    const fs::path path = root / "Audio" / "Acoustics" / "World.acoustics";
    fs::create_directories(path.parent_path());
    auto write = [&](const std::vector<uint8_t>& bytes) {
        std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write(baked.data);
    AcousticProbeFile file;
    {
        const auto f = vfs::open(path);
        CHECK(f && readAcousticProbeFile(*f, file));
        CHECK(file.info.version == 2 && file.info.reverb && file.info.pathing && file.info.probes == 280 && file.tiles.size() == 28);
        // each tile's data is the file of its volume
        bool same = !file.tiles.empty();
        for (const AcousticTile& t : file.tiles) {
            std::vector<uint8_t> data(static_cast<size_t>(t.size));
            same = same && f->read(t.offset, data.data(), data.size()) == data.size() && readAcousticProbeInfo(data, info) && info.version == 1 &&
                   near(info.volume.center.x, t.volume.center.x) && near(info.volume.center.z, t.volume.center.z);
        }
        CHECK(same);
    }
    {  // cut short: a table that points past the end is refused
        std::vector<uint8_t> damaged(baked.data.begin(), baked.data.end() - 20);
        write(damaged);
        const auto f = vfs::open(path);
        CHECK(f && !readAcousticProbeFile(*f, file));
    }
    write(baked.data);
    assets.refresh();
    const AssetInfo* asset = assets.findByPath(path);
    CHECK(asset != nullptr);
    if (!asset) return;
    const AssetId id = asset->id;

    // ---- what a bake takes from the scene: probes placed by hand, emitters whose reflections are baked
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        registerAudioComponents(reg);
        reg.finalize();
        World scene(reg);
        const ComponentId transformId = reg.idOf(kTransformName), probeId = reg.idOf(kAcousticProbeName), emitterId = reg.idOf(kAudioEmitterName);
        auto place = [&](ComponentId component, Vec3 at) {
            const EntityId e = scene.create();
            static_cast<Transform*>(scene.add(transformId, e))->position = at;
            return scene.add(component, e);
        };
        CHECK(near(static_cast<AcousticProbe*>(place(probeId, {1, 0, 0}))->radius, 5.0f));
        static_cast<AcousticProbe*>(place(probeId, {2, 0, 0}))->radius = 9.0f;
        auto emitter = [&](Vec3 at, AssetId event, bool bakeIt) {
            auto* em = static_cast<AudioEmitter*>(place(emitterId, at));
            em->event = event;
            if (bakeIt) em->flags |= kAudioEmitterBakeReflections;
        };
        emitter({0, 0, 0}, 1, true);   // heard up to 20 m
        emitter({0, 0, 0}, 2, true);   // the same place, 30 m: one sound with the larger radius
        emitter({50, 0, 0}, 3, true);  // no rolloff: heard everywhere
        emitter({80, 0, 0}, 1, false);
        const auto worldTransform = [&](EntityId e, Transform& out) {
            out = *static_cast<const Transform*>(scene.get(transformId, e));
            return true;
        };
        const auto eventOf = [](AssetId event) {
            auto d = std::make_shared<AudioEventDesc>();
            d->rolloff = event == 3 ? Rolloff::None : Rolloff::Linear;
            d->maxDistance = event == 2 ? 30.0f : 20.0f;
            return std::shared_ptr<const AudioEventDesc>(d);
        };
        AcousticBakeInput from;
        collectAcousticProbePoints(scene, worldTransform, from.probes);
        collectBakedSounds(scene, worldTransform, eventOf, from);
        CHECK(from.probes.size() == 2 && from.sounds.size() == 2);
        CHECK(from.sounds.size() == 2 && near(from.sounds[0].radius, 39.0f) && from.sounds[1].radius > 1e5f);  // 30 m + the largest probe's 9 m
    }

    // ---- a client: only the tiles around the listener are in memory
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerAudioComponents(registry);
    registry.finalize();
    CHECK(registry.find(kAcousticProbesName)->alwaysRelevant);
    World world(registry);
    TestHost host(world);
    ProbeSpatializer spatializer;
    setSpatializer(&spatializer);
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    {
        AudioSystem system(host);
        const ComponentId transformId = registry.idOf(kTransformName);
        const EntityId ear = world.create(), probes = world.create();
        world.add(transformId, ear);
        world.add(registry.idOf(kAudioListenerName), ear);
        world.add(transformId, probes);
        const ComponentId probesId = registry.idOf(kAcousticProbesName);
        world.add(probesId, probes);
        auto component = [&] { return static_cast<AcousticProbes*>(world.get(probesId, probes)); };
        CHECK(near(component()->tileSize, 64.0f) && near(component()->tileOverlap, 16.0f) && near(component()->loadDistance, 64.0f));
        component()->data = id;
        component()->loadDistance = 10.0f;
        // the tiles the spatializer has once `count` of them are there (the files are read on background jobs)
        auto at = [&](float x, size_t count) {
            static_cast<Transform*>(world.get(transformId, ear))->position = {x, 5, 12.5f};
            for (int i = 0; i < 400; ++i) {
                system.update(world, 0.016f);
                engine.update();
                if (i > 3 && spatializer.probes.size() == count) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return spatializer.probes;
        };
        // in the middle of the tile x 0..32, z 0..25; its neighbours are 12.5 (z) and 16 m (x) away
        const auto first = at(16.0f, 1);
        CHECK(first.size() == 1 && readAcousticProbeInfo(*first[0], info) && near(info.volume.center.x, 16.0f) && near(info.volume.center.z, 12.5f));
        // near the border the next one comes, the first stays the same data
        const auto two = at(26.0f, 2);
        CHECK(two.size() == 2 && !first.empty() && std::find(two.begin(), two.end(), first[0]) != two.end());
        // 11 m into the next: farther than the load distance, but it is kept a little longer
        CHECK(at(43.0f, 2).size() == 2);
        const auto next = at(48.0f, 1);
        CHECK(next.size() == 1 && readAcousticProbeInfo(*next[0], info) && near(info.volume.center.x, 48.0f));
        // outside of the volume nothing is loaded; load distance 0: everything, wherever the listener is
        CHECK(at(500.0f, 0).empty());
        component()->loadDistance = 0.0f;
        CHECK(at(500.0f, 28).size() == 28);
        // the volume goes away, and its data with it
        world.destroy(probes);
        CHECK(at(16.0f, 0).empty());
    }
    engine.shutdown();
    setSpatializer(nullptr);
}

}  // namespace
