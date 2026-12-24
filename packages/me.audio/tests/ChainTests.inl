// Part of AudioTests.cpp (included inside its anonymous namespace, after ClipTests.inl): effect chains and plugins
// (stage 2): the registry, chains on an event and its tracks, bypass, order, tails, missing plugins, a faulty
// plugin, sends from tracks, chains of buses and Mixer.json version 4, snapshot parameters, live changes of a
// playing event, and the audio thread allocating nothing.

#if defined(_WIN32) && defined(_DEBUG)
std::atomic<int> g_mixAllocations{0};
int __cdecl countMixAllocations(int type, void*, size_t, int, long, const unsigned char*, int) {
    if ((type == _HOOK_ALLOC || type == _HOOK_REALLOC) && me::audio::detail::mixing()) g_mixAllocations.fetch_add(1);
    return 1;  // the allocation goes ahead
}
#endif

// A plugin that puts out NaN: the chain must take it out and let the sound past.
class NanEffect : public AudioEffect {
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {}
    void process(const ProcessContext& c) override {
        for (uint32_t ch = 0; ch < c.outChannels; ++ch)
            for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = std::nanf("");
    }
};
const PluginInfo kNanInfo{"test.nan", "NaN", "Utility", 1, PluginKind::Effect, 0, nullptr, 0};

// A gain plugin as a project package would write it (the example of Plugin.h).
class TestGain : public AudioEffect {
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {}
    void process(const ProcessContext& c) override {
        for (uint32_t ch = 0; ch < c.channels; ++ch)
            for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = c.in[ch][i] * c.param(0, i);
    }
};
const ParamInfo kTestGainParams[] = {{"gain", "Gain", "x", 0.0f, 4.0f, 1.0f}};
const PluginInfo kTestGainInfo{"test.gain", "Gain", "Utility", 1, PluginKind::Effect, 0, kTestGainParams, 1};

EffectElement element(const char* id, const char* plugin, std::vector<std::pair<std::string, float>> params = {}, bool bypass = false) {
    EffectElement e;
    e.id = id;
    e.plugin = plugin;
    e.params = std::move(params);
    e.bypass = bypass;
    return e;
}

// Renders `desc` (2D) for `frames` frames, both channels, through the engine that is started.
std::vector<float> renderStereo(std::shared_ptr<AudioEventDesc> desc, uint32_t frames, InstanceId* idOut = nullptr,
                                const std::function<void(uint32_t block, InstanceId id)>& each = nullptr, bool keepPlaying = false) {
    AudioEngine& engine = AudioEngine::instance();
    desc->spatial = false;
    desc->fadeOut = 0.0f;
    PlayParams p;
    p.owner = &g_owner;
    const InstanceId id = engine.play(0x8901, desc, p);
    if (idOut) *idOut = id;
    std::vector<float> out;
    std::vector<float> block(512 * 2);
    for (uint32_t done = 0, b = 0; done < frames; done += 512, ++b) {
        if (each) each(b, id);
        engine.update();
        engine.readFrames(block.data(), 512);
        out.insert(out.end(), block.begin(), block.begin() + 2 * std::min<uint32_t>(512, frames - done));
    }
    if (!keepPlaying) engine.stopOwner(&g_owner, true);
    return out;
}

bool startClean() {
    StartOptions options;
    options.noDevice = true;
    options.loading = Loading::Sync;
    options.seed = 3;
    return AudioEngine::instance().start(options);
}

void testChains() {
    ClipProject p;
    const bool ok = clipProject(p);
    CHECK(ok);
    if (!ok) return;
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    AudioEngine& engine = AudioEngine::instance();
    const float sr = static_cast<float>(kClipRate);
    auto toneEvent = [&](float length = 0.5f) { return oneTrack({clipOf(p.tone, 0.0f, length)}); };

    // ---- the registry: built-ins are there, a wrong ABI and a taken id are refused
    CHECK(findPlugin("me.compressor") && findPlugin("me.panner") && findPlugin("me.fader") && !findPlugin("nothing.here"));
    CHECK(!registerPlugin({&kTestGainInfo, [] { return std::unique_ptr<AudioEffect>(new TestGain); }}, kAudioPluginAbi + 1));
    CHECK(registerPlugin({&kTestGainInfo, [] { return std::unique_ptr<AudioEffect>(new TestGain); }}));
    CHECK(!registerPlugin({&kTestGainInfo, [] { return std::unique_ptr<AudioEffect>(new TestGain); }}));
    CHECK(registerPlugin({&kNanInfo, [] { return std::unique_ptr<AudioEffect>(new NanEffect); }}));
    CHECK(paramIndex(*findPlugin("me.lowpass")->info, "q") == 1);

    CHECK(startClean());
    const std::vector<float> plain = renderStereo(toneEvent(), 9600);

    // ---- a plugin of a project package on the event's chain: gain 0.5 halves the sound, exactly
    {
        auto d = toneEvent();
        d->chain = {element("fx1", "test.gain", {{"gain", 0.5f}})};
        const std::vector<float> half = renderStereo(d, 9600);
        float worst = 0.0f;
        for (size_t i = 0; i < plain.size(); ++i) worst = std::max(worst, std::fabs(half[i] - plain[i] * 0.5f));
        CHECK(worst < 1e-6f);
        // on a track's chain too
        auto t = toneEvent();
        t->tracks[0].chain = {element("fx1", "test.gain", {{"gain", 0.25f}})};
        const std::vector<float> quarter = renderStereo(t, 9600);
        worst = 0.0f;
        for (size_t i = 0; i < plain.size(); ++i) worst = std::max(worst, std::fabs(quarter[i] - plain[i] * 0.25f));
        CHECK(worst < 1e-6f);
    }

    // ---- bypass: the sound as it is; an empty chain: no chain at all (the same samples)
    {
        auto d = toneEvent();
        d->chain = {element("fx1", "me.lowpass", {{"frequency", 200.0f}}, true)};
        const std::vector<float> bypassed = renderStereo(d, 9600);
        CHECK(bypassed == plain);
        auto e = toneEvent();
        e->chain.clear();
        CHECK(renderStereo(e, 9600) == plain);
        // not bypassed, a 200 Hz low-pass takes most of a 1 kHz tone away
        d->chain[0].bypass = false;
        const std::vector<float> filtered = renderStereo(d, 9600);
        CHECK(rmsOf(filtered, 4800, 9600) < rmsOf(plain, 4800, 9600) * 0.1f);
    }

    // ---- order: a low-pass into a limiter is not a limiter into a low-pass (the limiter is not linear)
    {
        auto a = toneEvent();
        a->chain = {element("lp", "me.lowpass", {{"frequency", 300.0f}}), element("l", "me.limiter", {{"threshold", -20.0f}})};
        auto b = toneEvent();
        b->chain = {element("l", "me.limiter", {{"threshold", -20.0f}}), element("lp", "me.lowpass", {{"frequency", 300.0f}})};
        const float ab = rmsOf(renderStereo(a, 9600), 2 * 4800, 2 * 9600), ba = rmsOf(renderStereo(b, 9600), 2 * 4800, 2 * 9600);
        // filtered first, the tone is under the ceiling already; limited first, it is held to 0.1 and filtered after
        CHECK(ab > ba * 2.0f);
        std::printf("  order: low-pass, limiter %.4f; limiter, low-pass %.4f\n", ab, ba);
    }

    // ---- a tail: a reverb keeps the instance alive after its sound ended, then it ends by itself
    {
        auto d = oneTrack({clipOf(p.tone, 0.0f, 0.05f)});
        d->chain = {element("verb", "me.reverb", {{"decay", 0.8f}, {"mix", 1.0f}})};
        InstanceId id = 0;
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(0.4f * sr), &id, nullptr, true);
        CHECK(engine.playing(id));                                   // 0.35 s after its sound ended
        CHECK(rmsOf(out, static_cast<size_t>(0.3f * sr) * 2, static_cast<size_t>(0.4f * sr) * 2) > 1e-4f);  // and still sounds
        std::vector<float> block(512 * 2);
        for (int i = 0; i < 400 && engine.playing(id); ++i) {
            engine.update();
            engine.readFrames(block.data(), 512);
        }
        CHECK(!engine.playing(id));  // within its tail and a little
        engine.stopOwner(&g_owner, true);
    }

    // ---- a missing plugin passes the sound through and keeps what the file said
    {
        const nlohmann::json j = nlohmann::json::parse(R"({"id": "fx9", "plugin": "com.studio.gone",
            "params": {"drive": 0.75, "tone": 1200.0}, "state": {"ir": "Acoustics/Hall.wav", "length": 2}, "sidechain": "t2"})");
        const EffectElement e = EffectElement::fromJson(j);
        CHECK(e.toJson() == j);
        auto d = toneEvent();
        d->chain = {e};
        const AudioEventDesc back = AudioEventDesc::fromJson(d->toJson());
        CHECK(back.chain.size() == 1 && back.chain[0].toJson() == j);
        CHECK(renderStereo(d, 9600) == plain);
    }

    // ---- a faulty plugin: its NaN never reaches the output; the sound goes past it
    {
        auto d = toneEvent();
        d->chain = {element("bad", "test.nan")};
        const std::vector<float> out = renderStereo(d, 9600);
        bool finite = true;
        for (float v : out) finite = finite && std::isfinite(v);
        CHECK(finite);
        CHECK(near(rmsOf(out, 4800, 9600), rmsOf(plain, 4800, 9600), 1e-3f));
    }

    // ---- a send from a track to a bus: the bus hears it, the event's own bus too
    {
        engine.shutdown();
        MixerDesc mixer = MixerDesc::defaults();
        mixer.limiter = false;
        BusDesc verb;
        verb.name = "Verb";
        verb.chain = {element("fx1", "me.reverb", {{"mix", 1.0f}})};
        mixer.buses.push_back(verb);
        CHECK(writeJsonFile(p.root / "Audio" / "Mixer.json", mixer.toJson()));
        CHECK(startClean());
        auto d = toneEvent();
        d->tracks[0].sends = {{"Verb", -6.0f}};
        InstanceId sid = 0;
        const std::vector<float> sent = renderStereo(d, 9600, &sid, nullptr, true);
        std::printf("  send: instance %llu playing %d, rms %.3f, voices %d\n", static_cast<unsigned long long>(sid), engine.playing(sid) ? 1 : 0, rmsOf(sent, 0, sent.size()),
                    engine.stats().voices);
        float verbPeak = 0.0f, masterPeak = 0.0f;
        for (const BusInfo& b : engine.busInfos()) {
            if (b.name == "Verb") verbPeak = b.peak[0];
            if (b.name == "Master") masterPeak = b.peak[0];
        }
        CHECK(verbPeak > 0.01f && masterPeak > 0.4f);
        std::printf("  send: Verb peak %.3f, Master peak %.3f\n", verbPeak, masterPeak);
        engine.stopOwner(&g_owner, true);
    }

    // ---- live changes of a playing event: values in place, a new shape crossfades (no jump in the sound)
    {
        engine.shutdown();  // the reverb bus of the test before rings on
        CHECK(startClean());
        auto d = toneEvent(1.0f);
        d->chain = {element("fx1", "test.gain", {{"gain", 1.0f}})};
        float jump = 0.0f, last = 0.0f;
        bool first = true;
        std::shared_ptr<AudioEventDesc> live = d;
        const std::vector<float> out = renderStereo(d, 24000, nullptr, [&](uint32_t block, InstanceId id) {
            if (block == 10) {  // a value
                auto next = std::make_shared<AudioEventDesc>(*live);
                next->chain[0].setParam("gain", 0.5f);
                engine.updateEvent(id, next);
                live = next;
            }
            if (block == 25) {  // a new shape: a second element
                auto next = std::make_shared<AudioEventDesc>(*live);
                next->chain.push_back(element("fx2", "test.gain", {{"gain", 2.0f}}));
                engine.updateEvent(id, next);
                live = next;
            }
        });
        // the tone's own step between samples is at most 2 pi 1000 / 48000 * 0.5 = 0.065; a click would be far more
        for (size_t i = 0; i < out.size(); i += 2) {
            if (!first) jump = std::max(jump, std::fabs(out[i] - last));
            last = out[i];
            first = false;
        }
        CHECK(jump < 0.1f);
        std::printf("  live: jump %.4f, rms %.4f %.4f %.4f (plain %.4f)\n", jump, rmsOf(out, 2 * 2000, 2 * 4000), rmsOf(out, 2 * 7000, 2 * 9000),
                    rmsOf(out, 2 * 16000, 2 * 20000), rmsOf(plain, 2 * 4800, 2 * 8800));
        CHECK(near(rmsOf(out, 2 * 7000, 2 * 9000), rmsOf(plain, 2 * 7000, 2 * 9000) * 0.5f, 0.01f));    // after the value changed
        CHECK(near(rmsOf(out, 2 * 16000, 2 * 20000), rmsOf(plain, 2 * 4800, 2 * 8800), 0.01f));        // 0.5 x 2 = 1
    }

    // ---- Mixer.json: version 3 effects become chains of the same sound; version 4 writes chains
    {
        const nlohmann::json v3 = nlohmann::json::parse(R"({"version": 3, "buses": [{"name": "Music", "effects": [
            {"type": "compressor", "thresholdDb": -24, "ratio": 6, "sidechain": "Dialogue"}, {"type": "peak", "frequency": 900, "gainDb": 4}]},
            {"name": "Dialogue"}], "masterEffects": [{"type": "lowShelf", "frequency": 120, "gainDb": -2}]})");
        const MixerDesc m = MixerDesc::fromJson(v3);
        const BusDesc* music = m.findBus("Music");
        CHECK(music && music->chain.size() == 2 && music->chain[0].plugin == "me.compressor" && music->chain[0].sidechain == "Dialogue");
        CHECK(music && near(music->chain[0].param("threshold", 0.0f), -24.0f) && near(music->chain[1].param("gain", 0.0f), 4.0f) && music->chain[1].id == "fx2");
        CHECK(m.masterChain.size() == 1 && m.masterChain[0].plugin == "me.lowShelf");
        const nlohmann::json v4 = m.toJson();
        CHECK(v4["version"] == 4 && v4["buses"][0].contains("chain") && !v4["buses"][0].contains("effects"));
        const MixerDesc back = MixerDesc::fromJson(v4);
        CHECK(back.findBus("Music")->chain[0].toJson() == music->chain[0].toJson());
    }

    // ---- a snapshot moves an effect's parameter of a bus
    {
        engine.shutdown();
        MixerDesc mixer = MixerDesc::defaults();
        mixer.limiter = false;
        mixer.buses[1].chain = {element("fx1", "me.lowpass", {{"frequency", 20000.0f}})};  // SFX
        SnapshotDesc dull;
        dull.name = "Dull";
        dull.fadeIn = 0.0f;
        dull.fadeOut = 0.0f;
        SnapshotBus sb;
        sb.bus = "SFX";
        sb.params = {{"fx1.frequency", 150.0f}};
        dull.buses.push_back(sb);
        mixer.snapshots.push_back(dull);
        CHECK(writeJsonFile(p.root / "Audio" / "Mixer.json", mixer.toJson()));
        CHECK(startClean());
        auto d = toneEvent(1.0f);
        d->bus = "SFX";
        const std::vector<float> out = renderStereo(d, 24000, nullptr, [&](uint32_t block, InstanceId) {
            if (block == 20) engine.startSnapshot("Dull");
        });
        CHECK(rmsOf(out, 2 * 4000, 2 * 9000) > 0.3f);     // before: open
        CHECK(rmsOf(out, 2 * 16000, 2 * 22000) < 0.05f);  // the snapshot closed the low-pass
    }

    // ---- the audio thread allocates nothing (Debug builds on Windows count it)
#if defined(_WIN32) && defined(_DEBUG)
    {
        engine.shutdown();
        CHECK(startClean());
        auto d = oneTrack({clipOf(p.noiseA, 0.0f, 0.0f), clipOf(p.tone, 0.1f, 0.5f)});
        d->tracks[0].chain = {element("eq", "me.peak", {{"gain", 6.0f}}), element("c", "me.compressor")};
        d->chain = {element("dl", "me.delay"), element("rv", "me.reverb")};
        d->tracks[0].clips[0].loop = true;
        d->spatial = true;
        // modulations of every kind that runs on the audio thread
        d->assignIds();
        Modulation lfo, env, time, follow;
        lfo.target = "t1.eq.gain", lfo.source = ModSource::Lfo, lfo.depth = 3.0f, lfo.lfoShape = LfoShape::SampleAndHold, lfo.rate = 20.0f;
        env.target = "event.volume", env.source = ModSource::Envelope, env.depth = 20.0f;
        time.target = "t1.volume", time.source = ModSource::Time, time.curve = Curve::lines({{0.0f, 0.0f}, {1.0f, -6.0f}});
        follow.target = "dl.mix", follow.source = ModSource::Follower, follow.follow = "t1", follow.depth = 0.5f;
        d->modulations = {lfo, env, time, follow};
        d->assignIds();
        PlayParams pp;
        pp.owner = &g_owner;
        pp.positioned = true;
        pp.position = {2, 0, -1};
        const InstanceId a = engine.play(0x8a01, d, pp);
        const InstanceId b = engine.play(0x8a02, toneEvent(), PlayParams{&g_owner});
        std::vector<float> block(512 * 2);
        engine.update();
        engine.readFrames(block.data(), 512);  // the first block may set things up; from here on nothing allocates
        g_mixAllocations = 0;
        _CrtSetAllocHook(&countMixAllocations);
        for (int i = 0; i < 100; ++i) {
            engine.update();
            engine.readFrames(block.data(), 512);
        }
        _CrtSetAllocHook(nullptr);
        CHECK(g_mixAllocations.load() == 0);
        if (g_mixAllocations.load()) std::printf("  the audio thread allocated %d times\n", g_mixAllocations.load());
        engine.stop(a, true);
        engine.stop(b, true);
    }
#endif

    engine.shutdown();
    unregisterPlugin("test.gain");
    unregisterPlugin("test.nan");
    CHECK(!findPlugin("test.gain"));
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}
