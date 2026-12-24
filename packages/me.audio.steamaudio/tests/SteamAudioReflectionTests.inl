// Reflections per sound (included by SteamAudioTests.cpp): echoes of where the sound is while the listener stands in the
// open, a short sound that is over before its echoes were traced, the budget of sounds, and taking slots away.

namespace {

// Until every sound that has a slot has its response too.
bool waitForEchoes() {
    AudioEngine& engine = AudioEngine::instance();
    for (int i = 0; i < 1000; ++i) {
        engine.update();
        const std::string status = engine.stats().acoustics;
        if (status.find("own reflections") != std::string::npos && status.find(" waiting") == std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

// Energy per 50 ms block of a 0.1 s sound at `position` with this level of own reflections (no room reverb), in real time
// (the reflections are traced on a thread of their own). `answerBefore`: the block before which its response has to be
// there, however long a busy machine takes to trace it (-1: none is expected).
std::vector<double> echoes(AssetId noise, Vec3 position, float reflections, int blocks = 16, std::string* status = nullptr,
                           int answerBefore = -1) {
    AudioEngine& engine = AudioEngine::instance();
    AudioEventDesc d;
    d.simpleInstrument().sounds = {{noise, 1.0f}};
    d.simpleInstrument().length = 0.1f;
    d.reverb = false;
    d.reflections = reflections;
    PlayParams p;
    p.owner = &g_owner;
    p.positioned = true;
    p.position = position;
    const InstanceId id = engine.play(0x5160, std::make_shared<AudioEventDesc>(d), p);
    CHECK(id != 0);
    std::vector<float> buffer(2400 * 2);
    std::vector<double> out;
    for (int b = 0; b < blocks; ++b) {
        engine.update();
        if (b == answerBefore) CHECK(waitForEchoes());
        engine.readFrames(buffer.data(), 2400);
        double e = 0.0;
        for (float s : buffer) e += s * s;
        out.push_back(e);
        if (b == 3 && status) *status = engine.stats().acoustics;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    engine.stop(id, true);
    return out;
}

double sum(const std::vector<double>& v, size_t from, size_t to) {
    double s = 0.0;
    for (size_t i = from; i < std::min(to, v.size()); ++i) s += v[i];
    return s;
}

void testReflections(const fs::path& root, AssetId noise) {
    AudioEngine& engine = AudioEngine::instance();
    // a hall without a front (towards the listener, 30 m away in the open): the sound rings in it, the listener's place
    // has no reverb to speak of
    std::vector<AcousticBox> hall;
    auto slab = [&](Vec3 c, Vec3 half) {
        AcousticBox b;
        b.center = c;
        b.axes[0] = {half.x, 0, 0};
        b.axes[1] = {0, half.y, 0};
        b.axes[2] = {0, 0, half.z};
        b.material = 2;  // concrete
        hall.push_back(b);
    };
    slab({0, -2, -45}, {10, 0.2f, 15});
    slab({0, 8, -45}, {10, 0.2f, 15});
    slab({-10, 3, -45}, {0.2f, 5, 15});
    slab({10, 3, -45}, {0.2f, 5, 15});
    slab({0, 3, -60}, {10, 5, 0.2f});
    const Vec3 inside{0, 0, -40};

    // few rays from the listener meet the hall so far away: with the default number the level differs a few times from one
    // simulation to the next
    writeSpatializerSettings(root / "Audio", {{"reflectionsMaxSounds", 1}, {"reflectionsRays", 32768}});
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    engine.addWorld(&g_owner);
    engine.setListener(&g_owner, Listener{});
    engine.setGeometry(&g_owner, hall);
    CHECK(waitForStatus("5 boxes"));
    const std::vector<double> dry = echoes(noise, inside, 0.0f);
    echoes(noise, inside, 1.0f, 4, nullptr, 0);  // the first sound that asks starts the simulation
    std::string status;
    const std::vector<double> wet = echoes(noise, inside, 1.0f, 16, &status, 3);  // (it is over by then)
    std::printf("  own reflections: dry %.5f then %.7f; with echoes %.5f, 0.2..0.8 s %.5f (%s)\n", sum(dry, 0, 3), sum(dry, 4, 16), sum(wet, 0, 3),
                sum(wet, 4, 16), status.c_str());
    CHECK(sum(dry, 0, 3) > 1e-4 && sum(dry, 4, 16) < sum(dry, 0, 3) * 1e-4);
    CHECK(sum(wet, 4, 16) > sum(dry, 0, 3) * 1e-3);  // the hall answers after the sound is over
    CHECK(sum(wet, 0, 16) < sum(dry, 0, 3) * 30.0);  // and does not drown it
    CHECK(status.find("1 sound with own reflections") != std::string::npos);
    // the level is the event's
    const std::vector<double> quiet = echoes(noise, inside, 0.25f, 16, nullptr, 3);
    std::printf("  at a quarter of the level: %.6f\n", sum(quiet, 4, 16));
    CHECK(sum(quiet, 4, 16) < sum(wet, 4, 16) * 0.3 && sum(quiet, 4, 16) > 0.0);
    // the ring ends, and its slot is free again
    bool over = false;
    std::vector<float> buffer(2400 * 2);
    for (int i = 0; i < 60 && !over; ++i) {
        engine.update();
        engine.readFrames(buffer.data(), 2400);
        over = engine.stats().acoustics.find("own reflections") == std::string::npos;
    }
    CHECK(over);

    // ---- one slot, two loops: the louder one has it, whichever came first; the other plays on without
    AudioEventDesc loop;
    loop.simpleInstrument().sounds = {{noise, 1.0f}};
    loop.simpleInstrument().loop = true;
    loop.reflections = 1.0f;
    auto loopEvent = std::make_shared<AudioEventDesc>(loop);
    PlayParams distant, nearby;
    distant.owner = nearby.owner = &g_owner;
    distant.positioned = nearby.positioned = true;
    distant.position = {0, 0, -55};
    nearby.position = {0, 0, -5};
    const InstanceId first = engine.play(0x5161, loopEvent, distant), second = engine.play(0x5161, loopEvent, nearby);
    CHECK(first && second);
    double finite = 0.0;
    for (int i = 0; i < 40; ++i) {
        if (i == 20) engine.setPosition(second, {0, 0, -58}, {0, 0, -1});  // now the quieter one: the slot goes back
        engine.update();
        engine.readFrames(buffer.data(), 2400);
        for (float s : buffer) finite += s * s;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(engine.stats().acoustics.find("1 sound with own reflections") != std::string::npos);
    }
    CHECK(std::isfinite(finite) && finite > 0.0);
    // the geometry goes while they play: back to nothing (open air), no echoes
    engine.setGeometry(&g_owner, {});
    CHECK(waitForStatus("no acoustic geometry"));
    for (int i = 0; i < 80; ++i) {
        engine.update();
        engine.readFrames(buffer.data(), 2400);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(engine.stats().acoustics.find("own reflections") == std::string::npos);
    engine.stop(first, true);
    engine.stop(second, true);
    engine.removeWorld(&g_owner);
    engine.shutdown();

    // ---- a slot that still rings goes to a sound whose response is there before its first block is mixed: it is not
    // lost (one response per sound: no later one makes up for it)
    writeSpatializerSettings(root / "Audio", {{"reflectionsMaxSounds", 1}, {"reflectionsRays", 32768}, {"reflectionsInterval", 1000.0}});
    CHECK(engine.start(options));
    engine.addWorld(&g_owner);
    engine.setListener(&g_owner, Listener{});
    engine.setGeometry(&g_owner, hall);
    CHECK(waitForStatus("5 boxes"));
    echoes(noise, inside, 1.0f, 4, nullptr, 0);
    const std::vector<double> late = echoes(noise, inside, 1.0f, 16, nullptr, 0);
    std::printf("  a response before the first block: %.5f, 0.2..0.8 s %.5f\n", sum(late, 0, 3), sum(late, 4, 16));
    CHECK(sum(late, 4, 16) > sum(wet, 4, 16) * 0.4 && sum(late, 4, 16) < sum(wet, 4, 16) * 2.5);
    engine.removeWorld(&g_owner);
    engine.shutdown();

    // ---- switched off in the project: the event asks in vain
    writeSpatializerSettings(root / "Audio", {{"reflections", false}});
    CHECK(engine.start(options));
    engine.addWorld(&g_owner);
    engine.setListener(&g_owner, Listener{});
    engine.setGeometry(&g_owner, hall);
    CHECK(waitForStatus("5 boxes"));
    const std::vector<double> off = echoes(noise, inside, 1.0f);
    CHECK(sum(off, 4, 16) < sum(dry, 0, 3) * 1e-4);
    engine.removeWorld(&g_owner);
    engine.shutdown();
    writeSpatializerSettings(root / "Audio", nlohmann::json::object());
}

}  // namespace
