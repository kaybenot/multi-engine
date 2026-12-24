// Part of AudioTests.cpp (included inside its anonymous namespace): the engine's voices (the budget, virtual
// voices, priorities), sounds decoded in the background, pause and seek, the mixer (bus tree, effects, sends,
// sidechain, limiter, meters, mute / solo) and timing that does not depend on the caller's frames.

// Waits (really: the loader thread is real) until `done` says so, ticking the engine; false after 5 s.
template <class Fn>
bool waitFor(Fn&& done) {
    for (int i = 0; i < 1000; ++i) {
        AudioEngine::instance().update();
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

const InstanceInfo* infoOf(const std::vector<InstanceInfo>& infos, InstanceId id) {
    for (const InstanceInfo& i : infos)
        if (i.id == id) return &i;
    return nullptr;
}

// The highest sample of `seconds` mixed in blocks of 10 ms.
float peakOf(float seconds) {
    std::vector<float> buffer(480 * 2);
    float peak = 0.0f;
    const int blocks = static_cast<int>(seconds * 100.0f + 0.5f);
    for (int i = 0; i < blocks; ++i) {
        AudioEngine::instance().update();
        AudioEngine::instance().readFrames(buffer.data(), 480);
        for (float v : buffer) peak = std::max(peak, std::fabs(v));
    }
    return peak;
}

std::shared_ptr<AudioEventDesc> loopEvent(AssetId sound, const char* bus = "") {
    auto d = timelineEvent();
    d->bus = bus;
    d->tracks[0].clips.push_back(instrument(sound, 0.0f, 0.0f));
    d->tracks[0].clips.back().loop = true;
    return d;
}

std::shared_ptr<AudioEventDesc> spatialOneShot(AssetId sound) {
    auto d = timelineEvent();
    d->spatial = true;
    d->rolloff = Rolloff::Linear;
    d->minDistance = 1.0f;
    d->maxDistance = 40.0f;
    d->tracks[0].clips.push_back(instrument(sound, 0.0f, 0.0f));
    return d;
}

void testLoading(const fs::path& root, AssetId shortId, AssetId highId, AssetId eventId) {
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    options.loading = Loading::Async;
    CHECK(engine.start(options));
    PlayParams p;
    p.owner = &g_owner;

    // the first play: nothing is decoded by the caller, the voice waits for the loader thread
    auto d = timelineEvent();
    d->tracks[0].clips.push_back(instrument(shortId, 0.0f, 0.0f));
    const InstanceId a = engine.play(0x9001, d, p);
    CHECK(a != 0 && engine.stats().decodedByCaller == 0);
    CHECK(waitFor([&] { return engine.stats().voices == 1; }));
    AudioStats st = engine.stats();
    CHECK(st.decodedByCaller == 0 && st.decoded >= 1 && st.cachedSounds >= 1 && st.cacheBytes > 0 && st.waiting == 0);
    // the second play: the sound is in the cache, the voice is there at once
    const InstanceId b = engine.play(0x9001, d, p);
    CHECK(b != 0 && engine.stats().voices == 2);
    engine.stopOwner(&g_owner, true);

    // preload: decoded before anything plays
    CHECK(!engine.loaded(eventId) || engine.stats().cachedSounds >= 1);
    engine.preload(eventId);
    CHECK(waitFor([&] { return engine.loaded(eventId); }));
    const InstanceId c = engine.play(eventId, p);
    CHECK(c != 0 && engine.stats().voices == 1 && engine.stats().decodedByCaller == 0);
    engine.stop(c, true);
    engine.unload(eventId);

    // an event marked "preload" is decoded when the engine starts
    AudioEventDesc pre;
    pre.simpleInstrument().sounds = {{highId, 1.0f}};
    pre.load = LoadPolicy::Preload;
    CHECK(writeAudioEvent(root / "Audio" / "Events" / "Preloaded.audioevent", pre));
    activeAssets()->refresh();
    const AssetInfo* info = activeAssets()->findByPath(root / "Audio" / "Events" / "Preloaded.audioevent");
    CHECK(info != nullptr);
    if (info) {
        const AssetId preId = info->id;
        CHECK(engine.start(options));
        CHECK(waitFor([&] { return engine.loaded(preId); }));
        CHECK(engine.stats().decodedByCaller == 0 && engine.stats().cachedSounds == 1);
    }

    std::error_code ec;
    fs::remove(root / "Audio" / "Events" / "Preloaded.audioevent", ec);
    fs::remove(root / "Audio" / "Events" / "Preloaded.audioevent.meta", ec);
    activeAssets()->refresh();

    // a small budget: sounds that nothing plays are dropped, their length stays known
    AudioProjectSettings settings;
    settings.cacheMb = 8;  // the smallest
    CHECK(writeJsonFile(root / "Audio" / "audio.project.json", settings.toJson()));
    CHECK(engine.start(options));
    CHECK(engine.stats().cacheBudget == 8u * 1024u * 1024u);

    // a sound that alone is larger than the budget plays all the same, decoded once
    const fs::path longFile = root / "Audio" / "Sources" / "long.wav";
    std::vector<float> samples(48000 * 50);  // 50 s: 9 MB decoded
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = 0.3f * std::sin(static_cast<float>(i % 48000) * 0.05f);
    CHECK(writeWavFile(longFile, samples.data(), samples.size(), 1, 48000, 16));
    activeAssets()->refresh();
    if (const AssetInfo* longSound = activeAssets()->findByPath(longFile)) {
        auto big = timelineEvent();
        big->tracks[0].clips.push_back(instrument(longSound->id, 0.0f, 0.0f));
        const InstanceId played = engine.play(0x9002, big, p);
        CHECK(played != 0 && waitFor([&] { return engine.stats().voices == 1; }));
        CHECK(engine.stats().decoded == 1);
        engine.stop(played, true);
    } else {
        CHECK(false);
    }
    fs::remove(longFile, ec);
    fs::remove(root / "Audio" / "Sources" / "long.wav.meta", ec);
    activeAssets()->refresh();
}

void testVoices(const fs::path& root, AssetId toneId, AssetId shortId) {
    AudioEngine& engine = AudioEngine::instance();
    AudioProjectSettings settings;
    settings.maxVoices = 16;
    settings.maxSpatialVoices = 4;
    CHECK(writeJsonFile(root / "Audio" / "audio.project.json", settings.toJson()));
    StartOptions options;
    options.noDevice = true;
    options.loading = Loading::Async;
    CHECK(engine.start(options));
    const int world = 0;
    engine.addWorld(&world);
    engine.setListener(&world, Listener{});
    PlayParams p;
    p.owner = &world;
    p.positioned = true;

    // ---- out of range
    auto shot = spatialOneShot(shortId);
    p.position = {0, 0, -100};
    CHECK(engine.play(0xA001, shot, p) == 0);  // a one-shot nobody hears does not start
    auto loop = spatialOneShot(toneId);
    loop->tracks[0].clips[0].loop = true;
    const InstanceId far = engine.play(0xA002, loop, p);
    CHECK(far != 0);  // a loop waits as a virtual voice
    engine.update();
    {
        const auto infos = engine.instanceInfos();
        const InstanceInfo* i = infoOf(infos, far);
        CHECK(i && i->virtualized && i->voices == 0 && near(i->distance, 100.0f, 0.01f));
    }
    CHECK(engine.stats().voices == 0 && engine.stats().virtualInstances == 1);
    run(0.3f);
    CHECK(engine.playing(far) && engine.stats().decoded == 0);  // nothing was even decoded for it
    engine.setPosition(far, {0, 0, -2}, {0, 0, -1});  // it comes into range: real
    CHECK(waitFor([&] { return engine.stats().voices == 1; }));
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    engine.setPosition(far, {0, 0, -100}, {0, 0, -1});
    run(0.05f);
    CHECK(engine.stats().voices == 0 && engine.playing(far));
    engine.stop(far, true);

    // ---- 500 one-shots a second: nothing decoded by the caller, the budget is never exceeded, and what is
    // mixed is what is heard loudest
    p.position = {0, 0, -1};
    const InstanceId warm = engine.play(0xA001, shot, p);  // the first play decodes it (in the background)
    CHECK(warm != 0);
    CHECK(waitFor([&] { return engine.stats().voices == 1; }));
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> distance(1.0f, 39.0f);
    int started = 0, mostVoices = 0;
    bool loudestPlay = true;
    for (int block = 0; block < 100; ++block) {  // 100 x 10 ms
        for (int k = 0; k < 5; ++k) {
            p.position = {0, 0, -distance(rng)};
            started += engine.play(0xA001, shot, p) ? 1 : 0;
            mostVoices = std::max(mostVoices, engine.stats().voices);
        }
        double l = 0, r = 0;
        engine.update();
        mix(480, l, r);
        const AudioStats st = engine.stats();
        mostVoices = std::max(mostVoices, st.voices);
        float quietestReal = 1e9f, loudestVirtual = 0.0f;
        for (const InstanceInfo& i : engine.instanceInfos()) {
            if (i.virtualized) loudestVirtual = std::max(loudestVirtual, i.audibility);
            else quietestReal = std::min(quietestReal, i.audibility);
        }
        // what plays keeps its voice against a newcomer up to 25% louder
        if (loudestVirtual > quietestReal * 1.26f) loudestPlay = false;
    }
    const AudioStats after = engine.stats();
    std::printf("  500 one-shots in 1 s: %d started, at most %d voices of %d, %llu files decoded (%llu by the caller)\n", started, mostVoices,
                after.maxVoices, static_cast<unsigned long long>(after.decoded), static_cast<unsigned long long>(after.decodedByCaller));
    CHECK(mostVoices <= 16 && mostVoices >= 12);
    CHECK(after.decodedByCaller == 0 && after.decoded == 2);  // tone.wav and short.wav, once each
    CHECK(started >= 16 && started < 500);  // the quiet ones never started
    CHECK(loudestPlay);
    CHECK(after.spatialVoices == 0);  // no spatializer: the panner
    engine.stopOwner(&world, true);
    run(0.02f);
    CHECK(engine.stats().voices == 0);

    // ---- a voice that goes virtual keeps its time: a 1 s sound made silent for 0.3 s still ends after 1 s
    PlayParams flat;
    flat.owner = &world;
    auto second = timelineEvent();
    second->tracks[0].clips.push_back(instrument(shortId, 0.0f, 0.0f));
    const InstanceId v = engine.play(0xA003, second, flat);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    engine.setVolume(v, 0.0f);
    run(0.3f);
    CHECK(engine.stats().voices == 0 && engine.playing(v) && near(engine.timelinePosition(v), 0.5f, 0.02f));
    engine.setVolume(v, 1.0f);
    const auto tail = run(0.8f);  // 0.5 s .. 1.3 s of the event
    CHECK(energyAt(tail, 0.05f, 0.4f) > 0.1);
    CHECK(energyAt(tail, 0.6f, 0.8f) < 1e-6);
    CHECK(!engine.playing(v));

    // ---- priority: with the budget full of equally loud loops, the important one is among those mixed
    auto filler = loopEvent(toneId);
    std::vector<InstanceId> fillers;
    for (int i = 0; i < 16; ++i) fillers.push_back(engine.play(0xA100 + i, filler, flat));
    run(0.05f);
    CHECK(engine.stats().voices == 16);
    auto quiet = loopEvent(toneId);
    quiet->volumeDb = -6.0f;
    const InstanceId extra = engine.play(0xA200, quiet, flat);  // quieter and no more important: virtual
    run(0.05f);
    {
        const auto infos = engine.instanceInfos();
        const InstanceInfo* i = infoOf(infos, extra);
        CHECK(i && i->virtualized);
    }
    auto important = loopEvent(toneId);
    important->volumeDb = -6.0f;
    important->priority = 90;
    const InstanceId vip = engine.play(0xA201, important, flat);
    run(0.05f);
    {
        const auto infos = engine.instanceInfos();
        const InstanceInfo* i = infoOf(infos, vip);
        CHECK(i && !i->virtualized && i->priority == 90);
        int virtualFillers = 0;
        for (InstanceId id : fillers) {
            const InstanceInfo* f = infoOf(infos, id);
            virtualFillers += f && f->virtualized ? 1 : 0;
        }
        CHECK(virtualFillers == 1 && engine.stats().voices == 16);
    }
    engine.stopOwner(&world, true);

    // ---- a world that goes away takes its cooldowns and playlists with it
    auto cooled = timelineEvent();
    cooled->cooldown = 10.0f;
    cooled->tracks[0].clips.push_back(instrument(shortId, 0.0f, 0.0f));
    CHECK(engine.play(0xA300, cooled, flat) != 0);
    CHECK(engine.play(0xA300, cooled, flat) == 0);
    engine.removeWorld(&world);
    CHECK(engine.stats().instances == 0);
    engine.addWorld(&world);  // a new world at the same address
    CHECK(engine.play(0xA300, cooled, flat) != 0);
    engine.removeWorld(&world);
}

void testPauseAndSeek(AssetId toneId, AssetId shortId) {
    AudioEngine& engine = AudioEngine::instance();
    PlayParams p;
    p.owner = &g_owner;

    // ---- pause: time stands still, nothing is heard, and it goes on from the same place
    auto d = loopEvent(toneId, "SFX");
    const InstanceId id = engine.play(0xB001, d, p);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    engine.pause(id, true);
    run(0.02f);
    const float at = engine.timelinePosition(id);
    CHECK(engine.paused(id) && near(at, 0.21f, 0.02f));
    CHECK(energyAt(run(0.3f), 0.0f, 0.3f) < 1e-6);
    CHECK(near(engine.timelinePosition(id), at, 1e-4f) && engine.playing(id) && engine.stats().voices == 0);
    engine.pause(id, false);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    CHECK(near(engine.timelinePosition(id), at + 0.2f, 0.02f) && !engine.paused(id));
    // its owner
    engine.setOwnerPaused(&g_owner, true);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) < 1e-6);
    engine.setOwnerPaused(&g_owner, false);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    // its bus; a sound that starts on a paused bus waits
    engine.setBusPaused("SFX", true);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) < 1e-6);
    const InstanceId late = engine.play(0xB002, d, p);
    CHECK(late != 0 && near(engine.timelinePosition(late), 0.0f, 1e-3f));
    run(0.1f);
    CHECK(near(engine.timelinePosition(late), 0.0f, 1e-3f) && engine.paused(late));
    engine.setBusPaused("SFX", false);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    CHECK(near(engine.timelinePosition(late), 0.2f, 0.02f));
    // everything
    engine.setPaused(true);
    std::vector<float> buffer(960);
    CHECK(engine.paused() && engine.readFrames(buffer.data(), 480) == 0);
    const float frozen = engine.timelinePosition(id);
    run(0.1f);
    CHECK(near(engine.timelinePosition(id), frozen, 1e-4f));
    engine.setPaused(false);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    engine.stopOwner(&g_owner, true);

    // ---- seek: silence up to 0.6 s, then a 1 s sound
    auto gap = timelineEvent();
    gap->tracks[0].clips.push_back(instrument(shortId, 0.6f, 0.0f));
    const InstanceId s = engine.play(0xB003, gap, p);
    CHECK(energyAt(run(0.1f), 0.02f, 0.1f) < 1e-6);  // the first block may still hold what was mixed before the stop
    engine.seek(s, 1.1f);  // inside the sound: half a second of it is left
    CHECK(near(engine.timelinePosition(s), 1.1f, 0.02f));
    const auto e = run(0.8f);
    CHECK(energyAt(e, 0.02f, 0.4f) > 0.1 && energyAt(e, 0.6f, 0.8f) < 1e-6);
    CHECK(!engine.playing(s));
    // back to the start: the silence again, then the whole sound
    const InstanceId again = engine.play(0xB003, gap, p);
    run(0.9f);
    engine.seek(again, 0.3f);
    const auto e2 = run(1.6f);
    CHECK(energyAt(e2, 0.02f, 0.25f) < 1e-9 && energyAt(e2, 0.35f, 1.2f) > 0.1 && energyAt(e2, 1.4f, 1.6f) < 1e-6);
    // starting from a position
    PlayParams from = p;
    from.startTime = 1.2f;
    const InstanceId started = engine.play(0xB003, gap, from);
    CHECK(near(engine.timelinePosition(started), 1.2f, 0.02f));
    const auto e3 = run(0.7f);
    CHECK(energyAt(e3, 0.02f, 0.3f) > 0.1 && energyAt(e3, 0.5f, 0.7f) < 1e-6);
    // paused from the start
    PlayParams held = p;
    held.paused = true;
    const InstanceId h = engine.play(0xB001, d, held);
    CHECK(h != 0 && energyAt(run(0.1f), 0.0f, 0.1f) < 1e-6 && engine.paused(h));
    engine.pause(h, false);
    CHECK(energyAt(run(0.2f), 0.05f, 0.2f) > 0.1);
    engine.stopOwner(&g_owner, true);
    run(0.02f);
}

void testMixer(const fs::path& root, AssetId toneId, AssetId highId) {
    AudioEngine& engine = AudioEngine::instance();
    // Music (a compressor keyed by Dialogue), Dialogue, SFX > Footsteps (-20 dB), Muffled (a 300 Hz low-pass),
    // Dry (sends to Echo), Echo (a 0.1 s delay, only the effect)
    MixerDesc m;
    auto bus = [&](const char* name, const char* parent = "", float db = 0.0f) -> BusDesc& {
        BusDesc b;
        b.name = name;
        b.parent = parent;
        b.volumeDb = db;
        m.buses.push_back(std::move(b));
        return m.buses.back();
    };
    {
        EffectDesc duck = EffectDesc::make(EffectType::Compressor);
        duck.thresholdDb = -30.0f;
        duck.ratio = 20.0f;
        duck.attack = 0.005f;
        duck.release = 0.05f;
        duck.sidechain = "Dialogue";
        bus("Music").chain.push_back(effectToElement(duck, 0));
    }
    bus("Dialogue");
    bus("SFX");
    bus("Footsteps", "SFX", -20.0f);
    {
        EffectDesc lowpass = EffectDesc::make(EffectType::Lowpass);
        lowpass.frequency = 300.0f;
        bus("Muffled").chain.push_back(effectToElement(lowpass, 0));
    }
    bus("Dry").sends.push_back({"Echo", 0.0f});
    {
        EffectDesc delay = EffectDesc::make(EffectType::Delay);
        delay.time = 0.1f;
        delay.feedback = 0.0f;
        delay.mix = 1.0f;
        bus("Echo").chain.push_back(effectToElement(delay, 0));
    }
    // what the file cannot hold is dropped: a send to itself, a sidechain loop, a parent that is not there
    m.buses[1].sends.push_back({"Dialogue", 0.0f});
    m.buses[2].parent = "Nowhere";
    {
        const MixerDesc back = MixerDesc::fromJson(m.toJson());
        CHECK(back.buses.size() == 7 && back.limiter && back.findBus("Footsteps")->parent == "SFX");
        CHECK(back.findBus("Dialogue")->sends.empty() && back.findBus("SFX")->parent.empty());
        CHECK(back.findBus("Music")->chain.size() == 1 && back.findBus("Music")->chain[0].sidechain == "Dialogue");
        CHECK(back.findBus("Echo")->chain[0].plugin == "me.delay" && near(back.findBus("Echo")->chain[0].param("time", 0.0f), 0.1f));
        CHECK(back.isUnder("Footsteps", "SFX") && !back.isUnder("SFX", "Footsteps") && back.isUnder("Music", "Master"));
    }
    CHECK(writeJsonFile(root / "Audio" / "Mixer.json", m.toJson()));
    CHECK(writeJsonFile(root / "Audio" / "audio.project.json", AudioProjectSettings{}.toJson()));
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    CHECK(engine.buses().size() == 8);
    PlayParams p;
    p.owner = &g_owner;
    auto level = [&](const char* name) {
        for (const BusInfo& b : engine.busInfos())
            if (b.name == name) return b;
        return BusInfo{};
    };

    // ---- the tree: a bus plays into its parent
    const InstanceId direct = engine.play(0xC001, loopEvent(toneId, "SFX"), p);
    const double full = energyAt(run(0.2f), 0.05f, 0.2f);
    CHECK(full > 0.1);
    // ---- meters: the tone's amplitude (16000 / 32768) on its bus and on Master, nothing on the others
    {
        const BusInfo sfx = level("SFX"), master = level("Master"), music = level("Music");
        CHECK(near(sfx.peak[0], 0.488f, 0.03f) && near(sfx.peak[1], 0.488f, 0.03f) && near(master.peak[0], 0.488f, 0.03f));
        CHECK(sfx.rms[0] > 0.2f && sfx.rms[0] < 0.4f && !sfx.clipped && music.peak[0] < 1e-4f);
        CHECK(sfx.parent == "Master" && master.parent.empty() && level("Footsteps").parent == "SFX");
    }
    engine.stop(direct, true);
    const InstanceId child = engine.play(0xC002, loopEvent(toneId, "Footsteps"), p);
    const double quiet = energyAt(run(0.2f), 0.05f, 0.2f);
    CHECK(quiet > full * 0.005 && quiet < full * 0.02);  // -20 dB
    engine.setBusVolume("SFX", 0.0f);  // the parent's fader is in its way
    CHECK(energyAt(run(0.2f), 0.1f, 0.2f) < 1e-8);
    engine.setBusVolume("SFX", 1.0f);
    // ---- mute and solo
    engine.setBusMute("Footsteps", true);
    CHECK(energyAt(run(0.2f), 0.1f, 0.2f) < 1e-8 && level("Footsteps").mute && !level("Footsteps").audible);
    engine.setBusMute("Footsteps", false);
    engine.setBusSolo("Music", true);  // only Music: Footsteps is silent
    CHECK(energyAt(run(0.2f), 0.1f, 0.2f) < 1e-8 && !level("Footsteps").audible && level("Music").audible);
    engine.setBusSolo("Music", false);
    engine.setBusSolo("SFX", true);  // what plays into a soloed bus is heard
    CHECK(energyAt(run(0.2f), 0.1f, 0.2f) > quiet * 0.8 && level("Footsteps").audible && !level("Music").audible);
    engine.setBusSolo("SFX", false);
    engine.setBusSolo("Footsteps", true);  // a soloed bus is heard through its parent
    CHECK(energyAt(run(0.2f), 0.1f, 0.2f) > quiet * 0.8 && level("SFX").audible);
    engine.setBusSolo("Footsteps", false);
    engine.stop(child, true);

    // ---- an effect: 6 kHz through a 300 Hz low-pass
    const InstanceId bright = engine.play(0xC003, loopEvent(highId, "SFX"), p);
    const double open = energyAt(run(0.2f), 0.05f, 0.2f);
    engine.stop(bright, true);
    const InstanceId dull = engine.play(0xC004, loopEvent(highId, "Muffled"), p);
    const double muffled = energyAt(run(0.2f), 0.1f, 0.2f);
    CHECK(open > 0.1 && muffled < open * 1e-3);
    engine.stop(dull, true);
    run(0.05f);

    // ---- a send: a burst of 50 ms comes back 0.1 s later from the bus it is sent to
    auto burst = timelineEvent();
    burst->bus = "Dry";
    burst->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.05f));
    engine.play(0xC005, burst, p);
    const auto echo = run(0.3f);
    CHECK(energyAt(echo, 0.0f, 0.05f) > 0.1 && energyAt(echo, 0.06f, 0.09f) < 1e-6 && energyAt(echo, 0.11f, 0.14f) > 0.05 &&
          energyAt(echo, 0.2f, 0.3f) < 1e-6);

    // ---- a sidechain: music ducks while there is dialogue
    const InstanceId music = engine.play(0xC006, loopEvent(toneId, "Music"), p);
    run(0.3f);
    const float before = level("Music").peak[0];
    CHECK(near(before, 0.488f, 0.03f) && near(level("Music").gainReductionDb, 0.0f, 0.1f));
    const InstanceId talk = engine.play(0xC007, loopEvent(highId, "Dialogue"), p);
    run(1.5f);  // the meter's peak falls 24 dB a second
    const BusInfo ducked = level("Music");
    CHECK(ducked.peak[0] < before * 0.2f && ducked.gainReductionDb < -12.0f);
    engine.stop(talk, true);
    run(0.6f);
    CHECK(level("Music").peak[0] > before * 0.9f);
    engine.stop(music, true);
    run(0.05f);

    // ---- the limiter on Master: eight tones in phase (amplitude 3.9) stay under its ceiling
    std::vector<InstanceId> loud;
    for (int i = 0; i < 8; ++i) loud.push_back(engine.play(0xC100 + i, loopEvent(toneId, "SFX"), p));
    const float ceiling = dbToGain(-0.3f);
    const float peak = peakOf(0.3f);
    CHECK(peak > ceiling * 0.9f && peak <= ceiling * 1.001f);
    {
        const auto infos = engine.busInfos();  // once: reading a meter clears its clip flag
        bool sfxClipped = false, masterClipped = true;
        float reduction = 0.0f;
        for (const BusInfo& b : infos) {
            if (b.name == "SFX") sfxClipped = b.clipped;
            if (b.name == "Master") masterClipped = b.clipped, reduction = b.gainReductionDb;
        }
        CHECK(reduction < -6.0f && sfxClipped && !masterClipped);
    }
    engine.stopOwner(&g_owner, true);
    run(0.3f);

    // ---- the editor's mixer: values change in place, the graph is rebuilt only when its shape changes
    MixerDesc edited = m;
    edited.sanitize();
    edited.limiter = false;
    edited.findBus("SFX");
    for (BusDesc& b : edited.buses)
        if (b.name == "SFX") b.volumeDb = -20.0f;
    engine.setMixerOverride(&edited);
    const InstanceId o = engine.play(0xC008, loopEvent(toneId, "SFX"), p);
    const double overridden = energyAt(run(0.2f), 0.1f, 0.2f);
    CHECK(overridden > full * 0.005 && overridden < full * 0.02);
    engine.setMixerOverride(nullptr);  // back to the file
    const double restored = energyAt(run(0.2f), 0.1f, 0.2f);
    CHECK(restored > full * 0.8 && engine.playing(o));
    engine.stopOwner(&g_owner, true);
    run(0.02f);
}

// The game does not call update() for half a second at a time: the loop keeps its rhythm, to the sample.
void testTiming(AssetId toneId) {
    if (!kThreads) return;  // the web build has no control thread
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    options.controlThread = true;
    CHECK(engine.start(options));
    // the "device": mixes in real time on its own thread, like the audio thread of a sound card
    std::vector<float> recorded;
    std::atomic<bool> quit{false};
    double longestStall = 0.0;
    std::thread device([&] {
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();
        uint64_t mixed = 0;
        std::vector<float> buffer(256 * 2);
        auto last = t0;
        while (!quit.load()) {
            const auto t = clock::now();
            longestStall = std::max(longestStall, std::chrono::duration<double>(t - last).count());
            last = t;
            const uint64_t due = static_cast<uint64_t>(std::chrono::duration<double>(t - t0).count() * 48000.0);
            while (mixed + 256 <= due) {
                engine.readFrames(buffer.data(), 256);
                recorded.insert(recorded.end(), buffer.begin(), buffer.end());
                mixed += 256;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    // a burst of 50 ms every 0.25 s
    auto d = timelineEvent();
    d->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.05f));
    d->loopRegion = true;
    d->loopStart = 0.0f;
    d->loopEnd = 0.25f;
    PlayParams p;
    p.owner = &g_owner;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const InstanceId id = engine.play(0xD001, d, p);
    CHECK(id != 0);
    for (int frame = 0; frame < 3; ++frame) std::this_thread::sleep_for(std::chrono::milliseconds(500));  // three "frames" of 500 ms
    CHECK(engine.playing(id) && engine.timelinePosition(id) >= 0.0f);
    const float controlPause = engine.stats().controlPauseMs;
    engine.stop(id, true);
    quit.store(true);
    device.join();
    engine.shutdown();

    // where the bursts begin in what the device mixed
    std::vector<size_t> onsets;
    const size_t frames = recorded.size() / 2;
    size_t quietFor = 4800;
    for (size_t i = 0; i < frames; ++i) {
        const bool sound = std::fabs(recorded[i * 2]) > 1e-4f;
        if (sound && quietFor >= 2400) onsets.push_back(i);  // after at least 50 ms of silence
        quietFor = sound ? 0 : quietFor + 1;
    }
    std::printf("  timing: %zu bursts in %.2f s without update(), device stalled at most %.0f ms, control thread %.0f ms\n", onsets.size(),
                static_cast<double>(frames) / 48000.0, longestStall * 1000.0, controlPause);
    // a machine too busy to mix or to schedule in time: the engine cannot schedule into the past
    if (longestStall > 0.08 || controlPause > 80.0f) {
        std::printf("  timing: skipped (the mixing thread or the engine's control thread stalled)\n");
        return;
    }
    CHECK(onsets.size() >= 6);
    bool exact = onsets.size() >= 2;
    for (size_t i = 1; i < onsets.size(); ++i) {
        const long long gap = static_cast<long long>(onsets[i]) - static_cast<long long>(onsets[i - 1]);
        if (gap < 12000 - 2 || gap > 12000 + 2) {  // 0.25 s at 48 kHz, give or take the tone's zero crossing
            exact = false;
            std::printf("  timing: burst %zu came %lld frames after the one before (12000 expected)\n", i, gap);
        }
    }
    CHECK(exact);
}

// What a game build does with sounds: ADPCM at the project's rate, the same length, close enough to the original.
void testBuildSounds(const fs::path& root, AssetId toneId) {
    const fs::path tone = root / "Audio" / "Sources" / "tone.wav";
    const auto original = decodeSoundFile(tone, 0);
    CHECK(original && original->channels == 1 && original->sampleRate == 48000 && original->frames == 96000);
    if (!original) return;
    SoundFileInfo info;
    CHECK(readSoundFileInfo(tone, info) && !info.compressed && info.frames == 96000 && info.channels == 1);
    const fs::path packed = root / "packed.wav";
    CHECK(writeAdpcmWav(packed, *original));
    const auto decoded = decodeSoundFile(packed, 0);
    // at most 7 samples longer: the codec stores groups of 8
    CHECK(decoded && decoded->frames >= original->frames && decoded->frames < original->frames + 8 && decoded->channels == 1 && decoded->sampleRate == 48000);
    CHECK(readSoundFileInfo(packed, info) && info.compressed && info.frames >= 96000 && info.frames < 96008);
    std::error_code ec;
    CHECK(fs::file_size(packed, ec) * 3 < fs::file_size(tone, ec));  // a quarter of 16-bit PCM, plus block headers
    if (decoded && decoded->frames >= original->frames) {
        double signal = 0.0, noise = 0.0;
        for (size_t i = 0; i < original->samples.size(); ++i) {
            signal += static_cast<double>(original->samples[i]) * original->samples[i];
            const double d = static_cast<double>(decoded->samples[i]) - original->samples[i];
            noise += d * d;
        }
        const double snr = 10.0 * std::log10(signal / std::max(noise, 1e-12));
        std::printf("  ADPCM: %llu -> %llu bytes, signal to noise %.1f dB\n", static_cast<unsigned long long>(fs::file_size(tone, ec)),
                    static_cast<unsigned long long>(fs::file_size(packed, ec)), snr);
        CHECK(snr > 30.0);
    }
    // stereo, and a length that is no whole number of blocks
    SoundData stereo;
    stereo.channels = 2;
    stereo.sampleRate = 44100;
    stereo.frames = 5000;
    stereo.samples.resize(10000);
    for (size_t f = 0; f < 5000; ++f) {
        stereo.samples[f * 2] = 0.5f * std::sin(0.05f * static_cast<float>(f));
        stereo.samples[f * 2 + 1] = 0.25f * std::sin(0.11f * static_cast<float>(f));
    }
    CHECK(writeAdpcmWav(packed, stereo));
    const auto back = decodeSoundFile(packed, 0);
    CHECK(back && back->channels == 2 && back->frames >= 5000 && back->frames < 5008 && back->sampleRate == 44100);
    if (back && back->frames >= 5000) {
        float worst = 0.0f;
        for (size_t i = 0; i < stereo.samples.size(); ++i) worst = std::max(worst, std::fabs(back->samples[i] - stereo.samples[i]));
        CHECK(worst < 0.05f);
    }
    // peaks for waveforms: 100 frames each
    const std::vector<float> peaks = soundPeaks(stereo, 100);
    CHECK(peaks.size() == 100 && peaks[1] > 0.3f && peaks[0] <= 0.0f);
    fs::remove(packed, ec);

    // the folder: the tone is compressed (the engine plays it as before), a streamed sound and a lossless one are not
    AudioEventDesc music;
    music.simpleInstrument().sounds = {{activeAssets()->findByPath(root / "Audio" / "Sources" / "high.wav")->id, 1.0f}};
    music.stream = true;
    CHECK(writeAudioEvent(root / "Audio" / "Events" / "Music.audioevent", music));
    AudioEventDesc pure;
    pure.simpleInstrument().sounds = {{activeAssets()->findByPath(root / "Audio" / "Sources" / "short.wav")->id, 1.0f}};
    pure.lossless = true;
    CHECK(writeAudioEvent(root / "Audio" / "Events" / "Pure.audioevent", pure));
    const fs::path out = root / "Build" / "Audio";
    AudioBuildReport report;
    std::string error;
    CHECK(buildAudioFolder(root / "Audio", out, true, report, &error));
    CHECK(report.compressed == 1 && report.bytesAfter * 3 < report.bytesBefore && report.files > 6);
    CHECK(fs::file_size(out / "Sources" / "tone.wav", ec) * 3 < fs::file_size(tone, ec));
    CHECK(fs::file_size(out / "Sources" / "high.wav", ec) == fs::file_size(root / "Audio" / "Sources" / "high.wav", ec));
    CHECK(fs::file_size(out / "Sources" / "short.wav", ec) == fs::file_size(root / "Audio" / "Sources" / "short.wav", ec));
    CHECK(fs::exists(out / "Sources" / "tone.wav.meta", ec) && fs::exists(out / "Mixer.json", ec) && fs::exists(out / "Events" / "Tone.audioevent", ec));
    AudioBuildReport plain;
    CHECK(buildAudioFolder(root / "Audio", root / "Build2" / "Audio", false, plain, &error) && plain.compressed == 0 && plain.files == report.files);
    fs::remove_all(root / "Build", ec);
    fs::remove_all(root / "Build2", ec);
    fs::remove(root / "Audio" / "Events" / "Music.audioevent", ec);
    fs::remove(root / "Audio" / "Events" / "Pure.audioevent", ec);
    (void)toneId;
}

void testVoicesAndMixer(const fs::path& root, AssetId toneId, AssetId shortId, AssetId highId, AssetId eventId) {
    AudioEngine& engine = AudioEngine::instance();
    (void)engine.devices();  // may be none on a build machine: it must only not fail
    {
        StartOptions options;  // testAcoustics() shut the engine down
        options.noDevice = true;
        CHECK(engine.start(options));
    }
    testBuildSounds(root, toneId);
    testPauseAndSeek(toneId, shortId);  // with the engine of testEngine()
    testLoading(root, shortId, highId, eventId);
    testVoices(root, toneId, shortId);
    testMixer(root, toneId, highId);
    testTiming(toneId);
    // what the callers of this function expect: the engine running without a device
    CHECK(writeJsonFile(root / "Audio" / "audio.project.json", AudioProjectSettings{}.toJson()));
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
}
