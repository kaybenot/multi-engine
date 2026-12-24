// Probes placed by hand and baked reflections of sounds that never move (included by SteamAudioTests.cpp), in the two
// rooms of SteamAudioProbeTests.inl.

namespace {

std::shared_ptr<const std::vector<uint8_t>> bakeOrFail(const AcousticBakeInput& input) {
    AcousticBakeResult baked;
    std::string error;
    float last = 0.0f;
    bool forward = true;
    const bool ok = AudioEngine::instance().bakeAcoustics(input, baked, [&](float p) {
        forward = forward && p >= last - 1e-4f;
        last = p;
        return true;
    }, &error);
    std::printf("  bake: %s\n", ok ? baked.summary.c_str() : error.c_str());
    CHECK(ok && forward && last == 1.0f);
    return std::make_shared<const std::vector<uint8_t>>(std::move(baked.data));
}

void runFrames(int count) {
    std::vector<float> buffer(2400 * 2);
    for (int i = 0; i < count; ++i) {
        AudioEngine::instance().update();
        AudioEngine::instance().readFrames(buffer.data(), 2400);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void startWorld() {
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    engine.addWorld(&g_owner);
    engine.setListener(&g_owner, Listener{});
}

void stopWorld() {
    AudioEngine::instance().removeWorld(&g_owner);
    AudioEngine::instance().shutdown();
}

AcousticBakeInput twoRoomsInput() {
    AcousticBakeInput input;
    input.boxes = twoRooms();
    input.volume = twoRoomsVolume();
    input.settings.rays = 4096;
    input.settings.bounces = 8;
    input.settings.pathRange = 40.0f;
    input.settings.visibilityRange = 30.0f;
    return input;
}

void testProbesByHand(AssetId tone, AssetId dry) {
    AudioEngine& engine = AudioEngine::instance();
    AcousticBakeInput input = twoRoomsInput();
    input.floorProbes = false;
    AcousticBakeResult none;
    std::string error;
    CHECK(!engine.bakeAcoustics(input, none, {}, &error) && none.empty && error.find("by hand") != std::string::npos);
    // one in each room and one in the door; one outside of the volume, which another volume may bake
    input.probes = {{{0, 0, 0}, 3.0f}, {{4, 0, 3}, 3.0f}, {{8, 0, 0}, 4.0f}, {{40, 0, 0}, 5.0f}};
    const auto data = bakeOrFail(input);
    AcousticProbeInfo info;
    AcousticProbeDetails details;
    CHECK(readAcousticProbeInfo(*data, info) && info.probes == 3 && info.sounds == 0);
    CHECK(readAcousticProbeDetails(*data, details) && details.probes.size() == 3 && details.sounds.empty());
    CHECK(details.probes.size() == 3 && details.probes[1].position.z == 3.0f && details.probes[2].radius == 4.0f);

    startWorld();
    engine.setProbes(&g_owner, {data});
    CHECK(waitForStatus("baked "));
    CHECK(engine.stats().acoustics.find("3 probes") != std::string::npos);
    double during = 0.0;
    const double rings = tail(tone, during);
    // inside the volume but out of every probe's reach: no reverb from them
    Listener corner;
    corner.position = {-3.5f, 0, -3.5f};
    engine.setListener(&g_owner, corner);
    CHECK(waitUntilGone("baked "));
    engine.setListener(&g_owner, Listener{});
    // the sound in the other room, through the door
    engine.setGeometry(&g_owner, twoRooms());
    engine.setProbes(&g_owner, {});
    CHECK(waitForStatus("7 boxes") && waitUntilGone(" probes"));
    runFrames(40);
    const double occluded = hear(dry, {8, 0, -2});
    engine.setProbes(&g_owner, {data});
    CHECK(waitForStatus(", pathing"));
    const double pathed = hear(dry, {8, 0, -2});
    std::printf("  probes by hand: tail %.6f; behind the wall %.3f, through the door %.3f\n", rings, occluded, pathed);
    CHECK(rings > 1e-3 && pathed > occluded * 2.0 + 1e-3);
    stopWorld();

    // with those on the floors: both
    AcousticBakeInput both = twoRoomsInput();
    both.settings.pathing = false;
    both.settings.rays = 256;
    AcousticProbeInfo floors;
    CHECK(readAcousticProbeInfo(*bakeOrFail(both), floors));
    both.probes = input.probes;
    CHECK(readAcousticProbeInfo(*bakeOrFail(both), info) && info.probes == floors.probes + 3);
}

// Plays a loop at `position` until its reflections were simulated: are they the baked ones? (`none`: it gets none at all.)
bool usesBaked(AssetId noise, Vec3 position, bool* none = nullptr) {
    AudioEngine& engine = AudioEngine::instance();
    AudioEventDesc loop;
    loop.simpleInstrument().sounds = {{noise, 1.0f}};
    loop.simpleInstrument().loop = true;
    loop.reverb = false;
    loop.reflections = 1.0f;
    PlayParams p;
    p.owner = &g_owner;
    p.positioned = true;
    p.position = position;
    const InstanceId id = engine.play(0x5162, std::make_shared<AudioEventDesc>(loop), p);
    CHECK(id != 0);
    bool own = false, baked = false;
    bool answered = false;
    for (int i = 0; i < (own ? 1000 : 200) && !answered; ++i) {
        runFrames(1);
        own = own || engine.stats().acoustics.find("own reflections") != std::string::npos;
        baked = engine.stats().acoustics.find("baked)") != std::string::npos;
        answered = own && engine.stats().acoustics.find(" waiting") == std::string::npos;
    }
    engine.stop(id, true);
    if (none) *none = !own;
    runFrames(40);  // it rings out
    return baked;
}

void testBakedReflections(const fs::path& root, AssetId noise) {
    AudioEngine& engine = AudioEngine::instance();
    const Vec3 radio{2, 0, -2}, lamp{9, 0, 1};
    AcousticBakeInput input = twoRoomsInput();
    input.settings.reverb = input.settings.pathing = false;
    input.settings.rays = 16384;
    input.sounds = {{radio, 30.0f}, {lamp, 30.0f}, {{200, 0, 0}, 30.0f}};  // (the last is not heard from any probe)
    const auto data = bakeOrFail(input);
    AcousticProbeInfo info;
    AcousticProbeDetails details;
    CHECK(readAcousticProbeInfo(*data, info) && info.sounds == 2 && !info.reverb && !info.pathing);
    CHECK(readAcousticProbeDetails(*data, details) && details.sounds.size() == 2 && details.sounds[0].order == 1);

    // traced, then baked (the same geometry around), then baked without any geometry
    double level[3] = {0, 0, 0};
    writeSpatializerSettings(root / "Audio", {{"reflectionsRays", 16384}, {"reverb", false}});
    for (int run = 0; run < 3; ++run) {
        startWorld();
        if (run < 2) engine.setGeometry(&g_owner, twoRooms());
        if (run > 0) engine.setProbes(&g_owner, {data});
        CHECK(run == 0 ? waitForStatus("7 boxes") : waitForStatus(" probes"));
        bool none = false;
        CHECK(usesBaked(noise, radio, &none) == (run > 0) && !none);
        // (its response is there before the first block is mixed, however busy the machine is)
        level[run] = sum(echoes(noise, radio, 1.0f, 16, nullptr, 0), 4, 16);
        if (run == 2) {
            // elsewhere there is nothing to trace: no echoes; a hand's breadth away is the same place
            runFrames(60);
            CHECK(!usesBaked(noise, {1, 0, 1}, &none) && none);
            CHECK(sum(echoes(noise, {1, 0, 1}, 1.0f, 16), 4, 16) < level[2] * 1e-3);
            CHECK(sum(echoes(noise, radio + Vec3{0.05f, 0, 0}, 1.0f, 16, nullptr, 0), 4, 16) > level[2] * 0.3);
            runFrames(60);
            // the probes leave while a sound plays: it falls silent, and nothing hangs
            engine.setProbes(&g_owner, {});
            CHECK(waitUntilGone(" probes"));
            runFrames(60);
            CHECK(sum(echoes(noise, radio, 1.0f, 16), 4, 16) < level[2] * 1e-3);
        }
        stopWorld();
    }
    std::printf("  echoes 0.2..0.8 s: traced %.6f, baked %.6f, without geometry %.6f\n", level[0], level[1], level[2]);
    CHECK(level[0] > 0.0 && level[1] > level[0] * 0.4 && level[1] < level[0] * 2.5);
    CHECK(level[2] > level[1] * 0.6 && level[2] < level[1] * 1.6);

    // a project that plays a higher order than was baked traces them; one with a lower order uses them
    AcousticBakeInput sharp = input;
    sharp.settings.soundOrder = 2;
    const auto second = bakeOrFail(sharp);
    for (const bool enough : {false, true}) {
        writeSpatializerSettings(root / "Audio", {{"reflectionsRays", 4096}, {"reverb", false}, {"reflectionsOrder", enough ? 1 : 2}});
        startWorld();
        engine.setGeometry(&g_owner, twoRooms());
        engine.setProbes(&g_owner, {enough ? second : data});
        CHECK(waitForStatus(" probes"));
        CHECK(usesBaked(noise, radio) == enough);
        const double e = sum(echoes(noise, radio, 1.0f, 16, nullptr, 0), 4, 16);
        CHECK(e > level[0] * 0.3 && e < level[0] * 3.0);
        stopWorld();
    }
    writeSpatializerSettings(root / "Audio", nlohmann::json::object());
}

}  // namespace
