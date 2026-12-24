// Part of AudioTests.cpp (included inside its anonymous namespace, after EffectTests.inl): modulation (stage 4):
// the file format, addresses, curves, LFOs, envelopes, units, the program's sources (random, follower), and in the
// engine: an LFO and an envelope on the event's volume, a curve in time on a track's volume, a curve against a
// parameter on an effect parameter, the built-in parameters, discrete and labeled parameters.

Modulation modOf(const char* target, ModSource source, float depth = 1.0f) {
    Modulation m;
    m.target = target;
    m.source = source;
    m.depth = depth;
    return m;
}

void testModulation() {
    // ---- the file: modulations and parameter kinds survive a round trip; an event without them writes neither
    {
        AudioEventDesc d;
        d.tracks.push_back(AudioTrack{});
        d.assignIds();
        Modulation lfo = modOf("t1.volume", ModSource::Lfo, 6.0f);
        lfo.lfoShape = LfoShape::Triangle;
        lfo.rate = 0.5f;
        lfo.sync = 5;
        lfo.bipolar = false;
        Modulation curve = modOf("fx1.band1.gain", ModSource::Parameter);
        curve.parameter = "Distance";
        curve.curve = Curve::eased({{0.0f, 0.0f}, {30.0f, -12.0f}});
        Modulation env = modOf("event.volume", ModSource::Envelope, 60.0f);
        env.attack = 0.1f;
        env.sustain = 0.5f;
        Modulation follow = modOf("t1.pitch", ModSource::Follower, -2.0f);
        follow.follow = "bus:Dialogue";
        d.modulations = {lfo, curve, env, follow};
        AudioParameterDesc state;
        state.name = "State";
        state.kind = ParameterKind::Labeled;
        state.labels = {"Explore", "Combat", "Boss"};
        state.max = 2.0f;
        d.parameters.push_back(state);
        d.assignIds();
        const nlohmann::json j = d.toJson();
        const AudioEventDesc back = AudioEventDesc::fromJson(j);
        CHECK(back.modulations.size() == 4);
        CHECK(back.modulations[0].id == "m1" && back.modulations[3].id == "m4");
        CHECK(back.modulations[0].lfoShape == LfoShape::Triangle && back.modulations[0].sync == 5 && !back.modulations[0].bipolar);
        CHECK(back.modulations[1].parameter == "Distance" && back.modulations[1].curve == Curve::eased({{0.0f, 0.0f}, {30.0f, -12.0f}}));
        CHECK(near(back.modulations[2].attack, 0.1f) && near(back.modulations[2].sustain, 0.5f));
        CHECK(back.modulations[3].follow == "bus:Dialogue" && back.modulations[3].source == ModSource::Follower);
        CHECK(back.toJson() == j);
        CHECK(back.parameters.size() == 1 && back.parameters[0].kind == ParameterKind::Labeled && back.parameters[0].labels.size() == 3);
        CHECK(near(back.parameters[0].max, 2.0f) && back.parameters[0].labelIndex("Combat") == 1);
        CHECK(near(back.parameters[0].constrain(1.4f), 1.0f) && near(back.parameters[0].constrain(7.0f), 2.0f));
        AudioEventDesc plain;
        plain.tracks.push_back(AudioTrack{});
        CHECK(!plain.toJson().contains("modulations"));
        CHECK(!AudioParameterDesc{}.toJson().contains("kind"));
    }

    // ---- addresses: the event, a track, an effect of a track (parameter ids with dots), of the event; orphans
    {
        AudioEventDesc d;
        d.tracks.resize(2);
        d.tracks[0].chain = {element("fx1", "me.eq")};
        d.chain = {element("fx2", "me.filter")};
        d.assignIds();
        CHECK(resolveModTarget(d, "event.volume").kind == ModTargetKind::EventVolume);
        CHECK(resolveModTarget(d, "event.pitch").unit == ModUnit::Semitones);
        const ModTarget tv = resolveModTarget(d, "t2.volume");
        CHECK(tv.kind == ModTargetKind::TrackVolume && tv.track == 1 && tv.unit == ModUnit::Decibels);
        const ModTarget eq = resolveModTarget(d, "t1.fx1.band1.gain");
        CHECK(eq.kind == ModTargetKind::Param && eq.track == 0 && eq.element == "fx1" && eq.param == "band1.gain" && eq.unit == ModUnit::Decibels);
        const ModTarget freq = resolveModTarget(d, "t1.fx1.band3.frequency");
        CHECK(freq.unit == ModUnit::Octaves);
        const ModTarget cut = resolveModTarget(d, "fx2.cutoff");
        CHECK(cut.kind == ModTargetKind::Param && cut.track == -1 && cut.unit == ModUnit::Octaves);
        CHECK(resolveModTarget(d, "fx2.resonance").unit == ModUnit::Range);
        CHECK(resolveModTarget(d, "t3.volume").kind == ModTargetKind::None);   // no such track
        CHECK(resolveModTarget(d, "fx9.cutoff").kind == ModTargetKind::None);  // no such effect
        CHECK(resolveModTarget(d, "fx2.nothing").kind == ModTargetKind::None);
    }

    // ---- curves, LFOs, envelopes, units
    {
        // points with one shape for all of them, as files before me::Curve have them; unsorted ones are sorted
        const auto curveOf = [](const char* shape) {
            return Modulation::fromJson({{"source", "parameter"}, {"shape", shape}, {"points", nlohmann::json::array({{1.0, 10.0}, {0.0, 0.0}})}}).curve;
        };
        const Curve line = curveOf("linear"), step = curveOf("step"), smooth = curveOf("smooth");
        CHECK(near(line.evaluate(-1.0f), 0.0f) && near(line.evaluate(0.25f), 2.5f) && near(line.evaluate(2.0f), 10.0f));
        CHECK(near(step.evaluate(0.99f), 0.0f) && near(step.evaluate(1.0f), 10.0f));
        for (float t = 0.0f; t <= 1.0f; t += 0.05f) CHECK(near(smooth.evaluate(t), 10.0f * t * t * (3.0f - 2.0f * t)));
        for (const Curve& c : {line, step, smooth}) {  // and are the same after being saved
            Modulation m;
            m.curve = c;
            CHECK(Modulation::fromJson(m.toJson()).curve == c);
        }
        Modulation loops;  // the ends are kept too: a curve in time that repeats
        loops.source = ModSource::Time;
        loops.curve = Curve::lines({{0.0f, 0.0f}, {2.0f, 1.0f}});
        loops.curve.after = CurveWrap::Loop;
        CHECK(near(Modulation::fromJson(loops.toJson()).curve.evaluate(5.0f), 0.5f));
        CHECK(Modulation::fromJson({{"source", "time"}, {"points", "nonsense"}}).curve.empty());
        CHECK(near(lfoValue(LfoShape::Sine, 0.25, 0.0f), 1.0f) && near(lfoValue(LfoShape::Triangle, 0.75, 0.0f), -1.0f));
        CHECK(near(lfoValue(LfoShape::Square, 0.1, 0.0f), 1.0f) && near(lfoValue(LfoShape::Square, 0.6, 0.0f), -1.0f));
        CHECK(near(lfoValue(LfoShape::SawUp, 1.5, 0.0f), 0.0f) && near(lfoValue(LfoShape::SampleAndHold, 0.3, 0.42f), 0.42f));
        Modulation e;
        e.attack = 0.1f;
        e.hold = 0.1f;
        e.decay = 0.2f;
        e.sustain = 0.5f;
        e.release = 0.4f;
        CHECK(near(envelopeValue(e, 0.05, -1.0, 0.0f), 0.5f));   // half way up
        CHECK(near(envelopeValue(e, 0.15, -1.0, 0.0f), 1.0f));   // held
        CHECK(near(envelopeValue(e, 0.3, -1.0, 0.0f), 0.75f));   // half way down
        CHECK(near(envelopeValue(e, 5.0, -1.0, 0.0f), 0.5f));    // sustained
        CHECK(near(envelopeValue(e, 5.0, 0.2, 0.5f), 0.25f));    // half way released
        CHECK(near(envelopeValue(e, 5.0, 1.0, 0.5f), 0.0f));
        CHECK(near(applyMod(-6.0f, 3.0f, ModUnit::Decibels, -60.0f, 0.0f), -3.0f));
        CHECK(near(applyMod(1000.0f, 1.0f, ModUnit::Octaves, 20.0f, 20000.0f), 2000.0f));
        CHECK(near(applyMod(1000.0f, -20.0f, ModUnit::Octaves, 20.0f, 20000.0f), 20.0f));  // clamped
        CHECK(near(applyMod(0.2f, 0.5f, ModUnit::Range, 0.0f, 2.0f), 1.2f));
    }

    // ---- the program: random values within their depth and the same for the same seed; a follower's level
    {
        AudioEventDesc d;
        d.tracks.resize(2);
        d.assignIds();
        Modulation r = modOf("t1.pitch", ModSource::Random, 2.0f);
        Modulation f = modOf("t2.volume", ModSource::Follower, -20.0f);
        f.follow = "t1";
        f.attack = 0.0f;
        f.release = 0.0f;
        d.modulations = {r, f};
        d.assignIds();
        auto a = ModProgram::build(d, 7, nullptr, nullptr, nullptr);
        auto b = ModProgram::build(d, 7, nullptr, nullptr, nullptr);
        auto c = ModProgram::build(d, 8, nullptr, nullptr, nullptr);
        CHECK(a && a->targets().size() == 2);
        if (a && b && c && a->targets().size() == 2) {
            const float ra = a->targets()[0].random;
            CHECK(std::fabs(ra) <= 2.0f && ra == b->targets()[0].random && ra != c->targets()[0].random);
            CHECK(a->followedTracks().size() == 2 && a->followedTracks()[0] == 1 && a->followedTracks()[1] == 0);
            const float levels[2] = {1.0f, 0.0f};  // track 1 at full scale
            ModProgram::Clock clock;
            clock.blockSeconds = 0.01;
            clock.trackLevels = levels;
            a->run(clock);
            CHECK(near(a->targets()[1].value, -20.0f));
            const float quiet[2] = {0.001f, 0.0f};  // -60 dB: the floor
            clock.trackLevels = quiet;
            a->run(clock);
            CHECK(near(a->targets()[1].value, 0.0f, 0.01f));
        }
    }

    // ---- in the engine
    ClipProject p;
    const bool ok = clipProject(p);
    CHECK(ok);
    if (!ok) return;
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    AudioEngine& engine = AudioEngine::instance();
    engine.shutdown();
    CHECK(startClean());
    const float sr = static_cast<float>(kClipRate);
    auto toneEvent = [&](float length) {
        auto d = oneTrack({clipOf(p.tone, 0.0f, length)});
        d->tracks[0].clips[0].loop = true;
        d->assignIds();
        return d;
    };
    auto rmsAt = [&](const std::vector<float>& out, float from, float to) {
        return rmsOf(out, static_cast<size_t>(from * sr) * 2, static_cast<size_t>(to * sr) * 2);
    };
    auto db = [](float a, float b) { return 20.0f * std::log10(std::max(a, 1e-9f) / std::max(b, 1e-9f)); };

    // an LFO (square, 1 Hz, 6 dB) on the event's volume: +6 dB for half a second, -6 dB for the next
    {
        auto d = toneEvent(2.0f);
        Modulation lfo = modOf("event.volume", ModSource::Lfo, 6.0f);
        lfo.lfoShape = LfoShape::Square;
        lfo.rate = 1.0f;
        d->modulations = {lfo};
        d->assignIds();
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 1.0f));
        const float up = rmsAt(out, 0.1f, 0.4f), down = rmsAt(out, 0.6f, 0.9f);
        CHECK(near(db(up, down), 12.0f, 0.3f));
        std::printf("  modulation: LFO on the event's volume: %.2f dB between its halves\n", db(up, down));
    }
    // an envelope (attack 0.3 s, depth 60 dB) on the event's volume, released at 0.5 s (release 0.2 s)
    {
        auto d = toneEvent(2.0f);
        Modulation env = modOf("event.volume", ModSource::Envelope, 60.0f);
        env.attack = 0.3f;
        env.decay = 0.0f;
        env.sustain = 1.0f;
        env.release = 0.2f;
        d->modulations = {env};
        d->assignIds();
        const uint32_t releaseBlock = static_cast<uint32_t>(0.5f * sr / 512.0f);
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 1.0f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == releaseBlock) engine.release(id);
        });
        const float early = rmsAt(out, 0.0f, 0.05f), full = rmsAt(out, 0.35f, 0.45f), after = rmsAt(out, 0.85f, 0.95f);
        CHECK(db(full, early) > 20.0f);
        CHECK(after < full * 0.01f);
        std::printf("  modulation: envelope: %.1f dB up after the attack, %.1f dB down after the release\n", db(full, early), db(full, after));
    }
    // a curve in time on the track's volume: 0 dB at 0 s down to -40 dB at 1 s
    {
        auto d = toneEvent(2.0f);
        Modulation t = modOf("t1.volume", ModSource::Time);
        t.curve = Curve::lines({{0.0f, 0.0f}, {1.0f, -40.0f}});
        d->modulations = {t};
        d->assignIds();
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 1.2f));
        const float a = rmsAt(out, 0.0f, 0.05f), b = rmsAt(out, 0.5f, 0.55f), c = rmsAt(out, 1.05f, 1.15f);
        CHECK(near(db(a, b), 19.0f, 1.5f));
        CHECK(near(db(a, c), 39.0f, 1.5f));
        std::printf("  modulation: curve in time: %.1f dB at 0.5 s, %.1f dB at 1.05 s\n", -db(a, b), -db(a, c));
    }
    // a curve against a local parameter on an effect's parameter (test.gain, linear 0..4: +0.25 of the range = +1)
    {
        registerPlugin({&kTestGainInfo, [] { return std::unique_ptr<AudioEffect>(new TestGain); }});
        auto d = toneEvent(2.0f);
        d->chain = {element("fx1", "test.gain", {{"gain", 1.0f}})};
        AudioParameterDesc amount;
        amount.name = "Amount";
        d->parameters.push_back(amount);
        Modulation c = modOf("fx1.gain", ModSource::Parameter);
        c.parameter = "Amount";
        c.curve = Curve::lines({{0.0f, 0.0f}, {1.0f, 0.25f}});
        d->modulations = {c};
        d->assignIds();
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 0.6f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == 20) engine.setParameter(id, "Amount", 1.0f, true);
        });
        const float before = rmsAt(out, 0.05f, 0.15f), after = rmsAt(out, 0.4f, 0.55f);
        CHECK(near(after / std::max(before, 1e-9f), 2.0f, 0.02f));
        std::printf("  modulation: curve against a parameter on an effect: x%.3f\n", after / std::max(before, 1e-9f));
        unregisterPlugin("test.gain");
    }
    // built-in parameters of a positioned instance; discrete and labeled parameters
    {
        auto d = toneEvent(1.0f);
        d->spatial = true;
        AudioParameterDesc steps;
        steps.name = "Steps";
        steps.kind = ParameterKind::Discrete;
        steps.max = 4.0f;
        AudioParameterDesc state;
        state.name = "State";
        state.kind = ParameterKind::Labeled;
        state.labels = {"Explore", "Combat"};
        state.max = 1.0f;
        d->parameters = {steps, state};
        Modulation c = modOf("event.volume", ModSource::Parameter);
        c.parameter = "Distance";
        c.curve = Curve::lines({{0.0f, 0.0f}, {100.0f, -10.0f}});
        d->modulations = {c};
        d->assignIds();
        engine.setListener(&g_owner, Listener{});
        PlayParams pp;
        pp.owner = &g_owner;
        pp.positioned = true;
        pp.position = {0, 0, -10};  // 10 m straight ahead
        const InstanceId id = engine.play(0x8b01, d, pp);
        std::vector<float> block(512 * 2);
        for (int i = 0; i < 4; ++i) {
            engine.update();
            engine.readFrames(block.data(), 512);
        }
        CHECK(near(engine.parameter(id, "Distance"), 10.0f, 0.01f));
        CHECK(near(engine.parameter(id, "Direction"), 0.0f, 0.5f) && near(engine.parameter(id, "Elevation"), 0.0f, 0.5f));
        engine.setParameter(id, "Steps", 2.6f, true);
        CHECK(near(engine.parameter(id, "Steps"), 3.0f));
        CHECK(engine.setParameterLabel(id, "State", "Combat", true));
        CHECK(near(engine.parameter(id, "State"), 1.0f));
        CHECK(!engine.setParameterLabel(id, "State", "Boss", true));
        engine.stop(id, true);
        engine.update();
    }

    engine.shutdown();
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}
