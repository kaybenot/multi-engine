// Baked probes (included by SteamAudioTests.cpp): two concrete rooms joined by a door, baked with reverb and
// pathing; the baked reverb without any geometry, a sound in the other room heard through the door (pathing),
// and the convolution (ambisonic) reverb, traced and baked.

namespace {

// Room A (x -4..4) where the listener is (the origin, 1.5 m above the floor) and room B (x 4..12); the wall
// between them has a door at z 2..4.
std::vector<AcousticBox> twoRooms() {
    std::vector<AcousticBox> boxes;
    auto slab = [&](Vec3 c, Vec3 x, Vec3 y, Vec3 z) {
        AcousticBox b;
        b.center = c;
        b.axes[0] = x;
        b.axes[1] = y;
        b.axes[2] = z;
        b.material = 2;  // concrete
        boxes.push_back(b);
    };
    slab({4, -1.6f, 0}, {8.2f, 0, 0}, {0, 0.1f, 0}, {0, 0, 4.2f});  // floor
    slab({4, 1.6f, 0}, {8.2f, 0, 0}, {0, 0.1f, 0}, {0, 0, 4.2f});   // ceiling
    slab({-4.1f, 0, 0}, {0.1f, 0, 0}, {0, 1.5f, 0}, {0, 0, 4.2f});
    slab({12.1f, 0, 0}, {0.1f, 0, 0}, {0, 1.5f, 0}, {0, 0, 4.2f});
    slab({4, 0, -4.1f}, {8.2f, 0, 0}, {0, 1.5f, 0}, {0, 0, 0.1f});
    slab({4, 0, 4.1f}, {8.2f, 0, 0}, {0, 1.5f, 0}, {0, 0, 0.1f});
    slab({4, 0, -1}, {0.1f, 0, 0}, {0, 1.5f, 0}, {0, 0, 3});  // the wall between, up to the door
    return boxes;
}

AcousticProbeVolume twoRoomsVolume() {
    AcousticProbeVolume v;
    v.center = {4, -0.1f, 0};
    v.axes[0] = {8, 0, 0};
    v.axes[1] = {0, 1.3f, 0};
    v.axes[2] = {0, 0, 4};
    v.spacing = 2.0f;
    v.height = 1.5f;
    return v;
}

// Waits (running the engine's frame) until the spatializer's status has `text`.
bool waitForStatus(const char* text) {
    AudioEngine& engine = AudioEngine::instance();
    for (int i = 0; i < 100; ++i) {
        engine.update();
        if (engine.stats().acoustics.find(text) != std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

// The same for something that has to leave the status.
bool waitUntilGone(const char* text) {
    AudioEngine& engine = AudioEngine::instance();
    for (int i = 0; i < 100; ++i) {
        engine.update();
        if (engine.stats().acoustics.find(text) == std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

// Energy of a sound at `position` after the simulation (direct, reflections, paths) had time to follow it.
double hear(AssetId event, Vec3 position) {
    AudioEngine& engine = AudioEngine::instance();
    engine.setListener(&g_owner, Listener{});
    PlayParams p;
    p.owner = &g_owner;
    p.positioned = true;
    p.position = position;
    const InstanceId id = engine.play(event, p);
    CHECK(id != 0);
    std::vector<float> buffer(2400 * 2);
    for (int i = 0; i < 12; ++i) {  // ~0.7 s of real time: a few runs of the reflection thread
        engine.update();
        engine.readFrames(buffer.data(), 2400);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    double energy = 0.0;
    for (int i = 0; i < 4; ++i) {
        engine.update();
        engine.readFrames(buffer.data(), 2400);
        for (float s : buffer) energy += s * s;
    }
    engine.stop(id, true);
    return energy;
}

// Energy of the 0.2 s after a 0.3 s sound ended (0.35..0.55 s: its reverb's tail; nothing of the sound itself). A
// whole window, not one block: a short baked reverb has decayed by 0.5 s, and one block of it varies with where the
// reflection thread's runs fall.
double tail(AssetId tone, double& during) {
    AudioEngine& engine = AudioEngine::instance();
    AudioEventDesc shortDesc;
    shortDesc.simpleInstrument().sounds = {{tone, 1.0f}};
    shortDesc.simpleInstrument().length = 0.3f;
    auto shortEvent = std::make_shared<AudioEventDesc>(shortDesc);
    PlayParams p;
    p.owner = &g_owner;
    p.positioned = true;
    p.position = {0, 0, -2};
    const InstanceId id = engine.play(0x5151, shortEvent, p);
    CHECK(id != 0);
    std::vector<float> buffer(2400 * 2);
    double after = 0.0;
    for (int b = 0; b < 12; ++b) {
        engine.update();
        engine.readFrames(buffer.data(), 2400);
        double e = 0.0;
        for (float s : buffer) e += s * s;
        if (b >= 7 && b <= 10) after += e;
        if (b == 2) during = e;
    }
    engine.stop(id, true);
    return after;
}

void writeSpatializerSettings(const fs::path& audioDir, const nlohmann::json& spatializerSettings) {
    nlohmann::json j;
    std::ifstream(audioDir / "audio.project.json") >> j;
    j["spatializer"] = spatializerSettings;
    std::ofstream(audioDir / "audio.project.json") << j.dump(2);
}

// The same rooms baked in two tiles that come and go around the listener: the reverb and the paths where the listener is
// go on while the other tile loads and leaves.
void testProbeTiles(const fs::path& root, const AcousticBakeInput& input, AssetId dry) {
    AudioEngine& engine = AudioEngine::instance();
    AcousticBakeResult baked;
    std::string error;
    const AcousticBaker baker = [&](const AcousticBakeInput& in, AcousticBakeResult& out, const std::function<bool(float)>& progress, std::string* e) {
        return engine.bakeAcoustics(in, out, progress, e);
    };
    CHECK(bakeAcousticTiles(baker, input, 8.0f, 3.5f, baked, {}, &error));
    const fs::path path = root / "Tiles.acoustics";
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(baked.data.data()), static_cast<std::streamsize>(baked.data.size()));
    const auto file = vfs::open(path);
    AcousticProbeFile info;
    CHECK(file && readAcousticProbeFile(*file, info) && info.tiles.size() == 2);
    if (!file || info.tiles.size() != 2) return;
    std::shared_ptr<const std::vector<uint8_t>> tile[2];
    for (size_t i = 0; i < 2; ++i) {
        std::vector<uint8_t> data(static_cast<size_t>(info.tiles[i].size));
        CHECK(file->read(info.tiles[i].offset, data.data(), data.size()) == data.size());
        tile[i] = std::make_shared<const std::vector<uint8_t>>(std::move(data));
    }
    std::printf("  tiles: %s\n", baked.summary.c_str());
    // a bake of a volume without a floor says so (that tile is left out)
    AcousticBakeInput above = input;
    above.volume.center = {4, 50, 0};
    AcousticBakeResult none;
    CHECK(!engine.bakeAcoustics(above, none, {}, &error) && none.empty);

    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    engine.addWorld(&g_owner);
    engine.setListener(&g_owner, Listener{});
    engine.setGeometry(&g_owner, twoRooms());
    engine.setProbes(&g_owner, {tile[0]});
    CHECK(waitForStatus("baked "));
    CHECK(waitForStatus(", pathing"));
    // 3 m behind the wall, in the other tile: heard through the door, thanks to the overlap
    const double before = hear(dry, {7, 0, -2});
    engine.setProbes(&g_owner, {tile[0], tile[1]});
    const std::string both = std::to_string(baked.probes) + " probes";
    bool interrupted = false;
    for (int i = 0; i < 100 && engine.stats().acoustics.find(both) == std::string::npos; ++i) {
        engine.update();
        interrupted = interrupted || engine.stats().acoustics.find("baked ") == std::string::npos;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(engine.stats().acoustics.find(both) != std::string::npos && !interrupted);
    const double during = hear(dry, {7, 0, -2});
    std::printf("  through the door across the tiles' border: %.3f, with both tiles %.3f\n", before, during);
    CHECK(before > 1e-2 && during > before * 0.3 && during < before * 3.0);
    // the listener's tile leaves while a sound plays along its paths: the other one has no paths here
    engine.setProbes(&g_owner, {tile[1]});
    const double after = hear(dry, {7, 0, -2});
    CHECK(after < before * 0.1 && engine.stats().acoustics.find(std::to_string(info.tiles[1].probes) + " probes") != std::string::npos);
    // data that is no baked file is refused, and does no harm
    engine.setProbes(&g_owner, {tile[0], std::make_shared<const std::vector<uint8_t>>(100, uint8_t{7})});
    CHECK(waitForStatus(", pathing"));
    engine.removeWorld(&g_owner);
    engine.shutdown();
}

void testProbes(AssetDatabase& assets, const fs::path& root, AssetId tone) {
    AudioEngine& engine = AudioEngine::instance();
    // ---- bake (no engine needed)
    AcousticBakeInput input;
    input.boxes = twoRooms();
    input.volume = twoRoomsVolume();
    input.settings.rays = 2048;
    input.settings.bounces = 8;
    input.settings.duration = 1.0f;
    input.settings.pathRange = 40.0f;
    input.settings.visibilityRange = 30.0f;
    // (baked with ambisonic order 1: the convolution reverb below runs with order 2 and must use the probes' order)
    AcousticBakeResult baked;
    std::string error;
    float lastProgress = 0.0f;
    const auto started = std::chrono::steady_clock::now();
    const bool ok = engine.bakeAcoustics(input, baked, [&](float p) {
        lastProgress = p;
        return true;
    }, &error);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("  bake: %s (%s) in %.1f s\n", ok ? baked.summary.c_str() : "failed", error.c_str(), seconds);
    CHECK(ok);
    // 9 x 5 points over the floor, 1.5 m above it (those on the walls at the ends and between may be missing)
    CHECK(baked.probes >= 25 && baked.probes <= 50);
    CHECK(lastProgress == 1.0f);
    AcousticProbeInfo info;
    CHECK(readAcousticProbeInfo(baked.data, info));
    CHECK(info.reverb && info.pathing && info.order == 1 && info.probes == baked.probes);
    CHECK(std::fabs(info.volume.center.x - 4.0f) < 1e-5f && std::fabs(info.volume.axes[2].z - 4.0f) < 1e-5f);
    // nothing to bake in, a volume without floors, cancelled
    {
        AcousticBakeInput empty = input;
        empty.boxes.clear();
        AcousticBakeResult r;
        CHECK(!engine.bakeAcoustics(empty, r, {}, &error));
        AcousticBakeInput above = input;
        above.volume.center = {4, 50, 0};
        CHECK(!engine.bakeAcoustics(above, r, {}, &error));
        CHECK(error.find("floor") != std::string::npos);
        AcousticBakeInput cancelled = input;
        cancelled.settings.pathing = false;
        CHECK(!engine.bakeAcoustics(cancelled, r, [](float) { return false; }, &error));
        CHECK(error.find("cancelled") != std::string::npos);
    }
    auto data = std::make_shared<const std::vector<uint8_t>>(baked.data);

    // a long tone without reverb (the direct path and the paths only)
    AudioEventDesc d;
    d.simpleInstrument().sounds = {{tone, 1.0f}};
    d.reverb = false;
    writeAudioEvent(root / "Audio" / "Events" / "Dry.audioevent", d);
    assets.refresh();
    const AssetInfo* dryInfo = assets.findByPath(root / "Audio" / "Events" / "Dry.audioevent");
    CHECK(dryInfo != nullptr);
    const AssetId dry = dryInfo ? dryInfo->id : 0;

    for (int convolution = 0; convolution <= 1; ++convolution) {
        if (convolution) writeSpatializerSettings(root / "Audio", {{"reverbType", "convolution"}, {"ambisonicOrder", 2}});
        StartOptions options;
        options.noDevice = true;
        CHECK(engine.start(options));
        const char* kind = convolution ? "convolution" : "parametric";

        // ---- the baked reverb: no geometry at all, the listener inside the volume
        engine.addWorld(&g_owner);
        engine.setListener(&g_owner, Listener{});
        engine.setProbes(&g_owner, {data});
        CHECK(waitForStatus("baked "));
        std::printf("  %s, probes only: %s\n", kind, engine.stats().acoustics.c_str());
        CHECK(engine.stats().acoustics.find(std::to_string(baked.probes) + " probes") != std::string::npos);
        double bakedDuring = 0.0, openDuring = 0.0, tracedDuring = 0.0;
        const double bakedTail = tail(tone, bakedDuring);
        // outside the volume: no reverb
        Listener away;
        away.position = {0, 0, 40};
        engine.setListener(&g_owner, away);
        for (int i = 0; i < 20 && engine.stats().acoustics.find("baked ") != std::string::npos; ++i) {
            engine.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(engine.stats().acoustics.find("baked ") == std::string::npos);
        engine.setListener(&g_owner, Listener{});
        engine.setProbes(&g_owner, {});
        engine.update();
        const double openTail = tail(tone, openDuring);
        std::printf("  %s tail 0.35..0.55 s: baked %.6f, open air %.6f\n", kind, bakedTail, openTail);
        CHECK(bakedTail > 1e-3 && openTail < bakedTail * 0.01);

        // ---- traced reverb in the geometry (the convolution reverb's response comes from the simulation)
        engine.setGeometry(&g_owner, twoRooms());
        CHECK(waitForStatus(convolution ? "convolution reverb" : ", reverb "));
        const double tracedTail = tail(tone, tracedDuring);
        std::printf("  %s, traced: %s, tail %.6f\n", kind, engine.stats().acoustics.c_str(), tracedTail);
        CHECK(tracedTail > 1e-3);
        // the reverb is not louder than the sound (0.1 s in: the sound with its reverb against the sound alone)
        std::printf("  %s at 0.1 s: open %.1f, baked %.1f, traced %.1f\n", kind, openDuring, bakedDuring, tracedDuring);
        CHECK(bakedDuring < openDuring * 3.0 && tracedDuring < openDuring * 3.0);
        // (not "louder than the sound alone": a reverb of a pure tone can be out of phase with it, and was on Windows)
        CHECK(std::isfinite(bakedDuring) && std::isfinite(tracedDuring) && bakedDuring > openDuring * 0.25 && tracedDuring > openDuring * 0.25);

        // ---- pathing: the sound in room B, behind the wall, heard through the door
        if (!convolution) {
            const double occluded = hear(dry, {8, 0, -2});
            engine.setProbes(&g_owner, {data});
            CHECK(waitForStatus(", pathing"));
            const double pathed = hear(dry, {8, 0, -2});
            // in the same room the paths change little (the direct sound is there anyway)
            const double sameRoom = hear(dry, {0, 0, -2});
            engine.setProbes(&g_owner, {});
            engine.update();
            const double sameRoomNoPaths = hear(dry, {0, 0, -2});
            std::printf("  pathing: behind the wall %.3f, through the door %.3f; same room %.1f / %.1f\n", occluded, pathed, sameRoomNoPaths, sameRoom);
            CHECK(pathed > occluded * 2.0 + 1e-3);
            CHECK(sameRoom < sameRoomNoPaths * 3.0);
        }
        engine.removeWorld(&g_owner);
        engine.shutdown();
    }
    writeSpatializerSettings(root / "Audio", nlohmann::json::object());
    testProbeTiles(root, input, dry);
}

}  // namespace
