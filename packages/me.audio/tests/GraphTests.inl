// Part of AudioTests.cpp (included inside its anonymous namespace, after ChainTests.inl): effect chains wired as graphs
// (me/audio/ChainGraph.h), chains of clips (lanes), an instrument and sounds on one track.

EffectElement wired(const char* id, const char* plugin, std::vector<EffectLink> inputs, std::vector<std::pair<std::string, float>> params = {}) {
    EffectElement e = element(id, plugin, std::move(params));
    e.wired = true;
    e.inputs = std::move(inputs);
    return e;
}

float worstDifference(const std::vector<float>& a, const std::vector<float>& b, float gain = 1.0f, size_t shift = 0) {
    float worst = a.size() == b.size() ? 0.0f : 1.0f;
    for (size_t i = shift; i < std::min(a.size(), b.size()); ++i) worst = std::max(worst, std::fabs(a[i] - b[i - shift] * gain));
    return worst;
}

// An instrument that holds a level while a key is down (key / 1000, so that a mix tells them apart).
class TestLevel : public AudioEffect {
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override { level_ = 0.0f; }
    void process(const ProcessContext& c) override {
        uint32_t next = 0;
        for (uint32_t i = 0; i < c.frames; ++i) {
            for (; next < c.noteCount && c.notes[next].offset <= i; ++next) level_ = c.notes[next].velocity ? static_cast<float>(c.notes[next].key) / 1000.0f : 0.0f;
            for (uint32_t ch = 0; ch < c.outChannels; ++ch) c.out[ch][i] = level_;
        }
    }

private:
    float level_ = 0.0f;
};
const PluginInfo kTestLevelInfo{"test.level", "Level", "Test", 1, PluginKind::Instrument, 0, nullptr, 0};

void testGraphs() {
    // ---- the plan of a chain: order, links, what is left out
    {
        std::vector<EffectElement> chain{element("a", "x"), element("b", "x")};
        ChainPlan p = planChain(chain);
        CHECK(p.linear && p.order == (std::vector<int>{0, 1}) && p.inputs[1][0].from == 0);
        wireChain(chain);
        CHECK(chain.size() == 4 && chain.front().plugin == kChainInPlugin && chain.back().plugin == kChainOutPlugin && chainWired(chain));
        CHECK(planChain(chain).linear);
        CHECK(chain[2].x > chain[1].x && chain[3].x > chain[2].x);
        const size_t before = chain.size();
        wireChain(chain);
        CHECK(chain.size() == before);
        // what closes a loop is refused, what is there already too
        CHECK(!linkChain(chain, "b", "a") && !linkChain(chain, "a", "b") && linkChain(chain, "in", "b") && chain[2].inputs.size() == 2);
        CHECK(!planChain(chain).linear);
        // taking an element out joins its neighbours
        removeFromChain(chain, "a");
        CHECK(chain.size() == 3 && chain[1].inputs.size() == 1 && chain[1].inputs[0].from == "in");
        removeFromChain(chain, "b");
        CHECK(chainPlain(chain) && chain.back().inputs[0].from == "in");
        CHECK(addToChain(chain, "me.lowpass") == 2 && chain[2].id == "fx1" && chain[2].wired && chain[2].inputs.empty());
        // a hand-written loop does not hang and keeps the rest
        std::vector<EffectElement> loop{wired("a", "x", {{"b"}, {"in"}}), wired("b", "x", {{"a"}})};
        p = planChain(loop);
        CHECK(p.order.size() == 2 && p.inputs[0].size() == 1 && p.inputs[1].size() == 1);
        // without an output element: what nothing takes
        std::vector<EffectElement> open{wired("a", "x", {{"in"}}), wired("b", "x", {{"in"}})};
        CHECK(planChain(open).output.size() == 2);
        // JSON
        EffectElement e = wired("a", "me.lowpass", {{"in", 0.0f}, {"b", -6.0f}});
        e.x = 10.0f;
        e.y = 20.0f;
        const EffectElement back = EffectElement::fromJson(e.toJson());
        CHECK(back.wired && back.inputs.size() == 2 && back.inputs[1].gainDb == -6.0f && back.x == 10.0f && back.toJson() == e.toJson());
        CHECK(!element("a", "x").toJson().contains("in") && !element("a", "x").toJson().contains("pos"));
        CHECK(wired("a", "x", {}).toJson()["in"].is_array());
    }

    ClipProject p;
    const bool ok = clipProject(p);
    CHECK(ok);
    if (!ok) return;
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    AudioEngine& engine = AudioEngine::instance();
    CHECK(registerPlugin({&kTestGainInfo, [] { return std::unique_ptr<AudioEffect>(new TestGain); }}));
    CHECK(registerPlugin({&kTestLevelInfo, [] { return std::unique_ptr<AudioEffect>(new TestLevel); }}));
    CHECK(startClean());
    auto toneEvent = [&](float length = 0.5f) { return oneTrack({clipOf(p.tone, 0.0f, length)}); };
    const std::vector<float> plain = renderStereo(toneEvent(), 9600);
    const EffectElement in = wired("in", kChainInPlugin, {});

    // ---- a wired chain that is one after another sounds as the plain one, bit for bit
    {
        auto a = toneEvent();
        a->chain = {element("fx1", "me.lowpass", {{"frequency", 700.0f}}), element("fx2", "me.limiter", {{"threshold", -20.0f}})};
        auto b = std::make_shared<AudioEventDesc>(*a);
        wireChain(b->chain);
        CHECK(renderStereo(a, 9600) == renderStereo(b, 9600));
    }
    // ---- branches that mix: 0.5 x + 0.25 x at -6 dB, on the event and on a clip
    const float expected = 0.5f + 0.25f * dbToGain(-6.0f);
    const std::vector<EffectElement> split{in, wired("fx1", "test.gain", {{"in"}}, {{"gain", 0.5f}}), wired("fx2", "test.gain", {{"in"}}, {{"gain", 0.25f}}),
                                           wired("out", kChainOutPlugin, {{"fx1"}, {"fx2", -6.0f}})};
    {
        auto d = toneEvent();
        d->chain = split;
        CHECK(worstDifference(renderStereo(d, 9600), plain, expected) < 1e-5f);
        auto c = toneEvent();
        c->tracks[0].clips[0].chain = split;
        CHECK(worstDifference(renderStereo(c, 9600), plain, expected) < 1e-5f);
        auto t = toneEvent();
        t->tracks[0].chain = split;
        CHECK(worstDifference(renderStereo(t, 9600), plain, expected) < 1e-5f);
        // an output with nothing on it is silence
        auto s = toneEvent();
        s->chain = {in, wired("out", kChainOutPlugin, {})};
        CHECK(rmsOf(renderStereo(s, 9600), 0, 9600) == 0.0f);
    }
    // ---- branches line up: a look-ahead limiter that has nothing to do next to the dry sound is the sound twice, late
    {
        auto d = toneEvent();
        d->chain = {in, wired("fx1", "me.lookaheadLimiter", {{"in"}}, {{"threshold", 0.0f}}), wired("out", kChainOutPlugin, {{"in"}, {"fx1"}})};
        std::unique_ptr<AudioEffect> limiter = findPlugin("me.lookaheadLimiter")->create();
        limiter->prepare(kClipRate, 512, 2);
        const size_t late = static_cast<size_t>(limiter->latencyFrames()) * 2;
        CHECK(late > 0);
        CHECK(worstDifference(renderStereo(d, 9600), plain, 2.0f, late) < 1e-4f);
        // the same on one of two clips: the other clip of the track waits for it
        auto two = oneTrack({clipOf(p.tone, 0.0f, 0.5f), clipOf(p.tone, 0.0f, 0.5f)});
        two->tracks[0].crossfade = false;
        two->tracks[0].clips[1].chain = {element("fx1", "me.lookaheadLimiter", {{"threshold", 0.0f}})};
        CHECK(worstDifference(renderStereo(two, 9600), plain, 2.0f, late) < 1e-4f);
    }
    // ---- a clip's effects work on that clip only, before the track's volume; the modulation of its parameter reaches it
    {
        auto d = oneTrack({clipOf(p.tone, 0.0f, 0.1f), clipOf(p.tone, 0.1f, 0.1f)});
        const std::vector<float> dry = renderStereo(d, 9600);
        d->tracks[0].clips[0].id = "c1";
        d->tracks[0].clips[1].id = "c2";
        d->tracks[0].clips[1].chain = {element("fx1", "test.gain", {{"gain", 0.5f}})};
        d->tracks[0].volumeDb = -6.0f;
        CHECK(d->lanes().size() == 1 && d->stripOf(0, 0) == 0 && d->stripOf(0, 1) == 1);
        const std::vector<float> out = renderStereo(d, 9600);
        const float g = dbToGain(-6.0f);
        float first = 0.0f, second = 0.0f;
        for (size_t i = 0; i < 9600; ++i) first = std::max(first, std::fabs(out[i] - dry[i] * g));
        for (size_t i = 9600; i < 19200; ++i) second = std::max(second, std::fabs(out[i] - dry[i] * g * 0.5f));
        CHECK(first < 1e-5f && second < 1e-5f);
        CHECK(resolveModTarget(*d, "c2.fx1.gain").kind == ModTargetKind::Param && resolveModTarget(*d, "c2.fx1.gain").track == 1);
        CHECK(resolveModTarget(*d, "c1.fx1.gain").kind == ModTargetKind::None);
        AudioParameterDesc level;
        level.name = "Level";
        level.max = 1.0f;
        level.defaultValue = 1.0f;
        d->parameters = {level};
        Modulation m;
        m.id = "m1";
        m.target = "c2.fx1.gain";
        m.source = ModSource::Parameter;
        m.parameter = "Level";
        m.curve = Curve::lines({{0.0f, 0.0f}, {1.0f, 0.5f}});
        d->modulations = {m};
        const std::vector<float> moved = renderStereo(d, 9600);
        const float unit = resolveModTarget(*d, m.target).unit == ModUnit::Range ? 0.5f * 4.0f : 0.5f;
        const float at = rmsOf(moved, 12000, 18000) / rmsOf(dry, 12000, 18000) / g;
        std::printf("  a clip's modulated gain: %.3f (0.5 + %.1f)\n", at, unit);
        CHECK(at > 0.9f);
        const AudioEventDesc back = AudioEventDesc::fromJson(d->toJson());
        CHECK(back.tracks[0].clips[1].chain.size() == 1 && back.tracks[0].clips[0].chain.empty() && !back.isSimple());
    }
    // ---- an echo of a clip rings on after the clip ended, muted with its track
    {
        auto d = oneTrack({clipOf(p.tone, 0.0f, 0.05f)});
        d->tracks[0].clips[0].chain = {element("fx1", "me.delay", {{"time", 0.1f}, {"feedback", 0.0f}, {"mix", 1.0f}})};
        const std::vector<float> out = renderStereo(d, 9600);
        CHECK(rmsOf(out, 2 * 5300, 2 * 6700) > 0.05f && rmsOf(out, 2 * 2600, 2 * 4500) < 0.05f);
        d->tracks[0].mute = true;
        CHECK(rmsOf(renderStereo(d, 9600), 0, 19200) == 0.0f);
    }
    // ---- an instrument and a sound on one track are heard together; a note clip with effects plays its own copy
    {
        auto d = toneEvent();
        d->tracks[0].instrument = element("inst", "test.level");
        d->patterns = {AudioPattern{"p1", "", 4.0f, {PatternNote{100, 0.0f, 0.1f, 100}}}, AudioPattern{"p2", "", 4.0f, {PatternNote{50, 0.0f, 0.1f, 100}}}};
        AudioClip notes, more;
        notes.length = more.length = 0.5f;
        notes.pattern = "p1";
        more.pattern = "p2";
        more.chain = {element("fx1", "test.gain", {{"gain", 2.0f}})};
        d->tracks[0].clips.push_back(notes);
        d->tracks[0].clips.push_back(more);
        d->assignIds();
        const std::vector<float> out = renderStereo(d, 9600);
        float worst = 0.0f;
        for (size_t i = 200; i < 4000; ++i) worst = std::max(worst, std::fabs(out[i] - plain[i] - 0.2f));  // 0.1 + 2 x 0.05
        CHECK(worst < 1e-4f);
    }
    // ---- live changes: a new wire crossfades, a chain on a clip makes the instance again, a link's level just moves
    {
        auto d = toneEvent(2.0f);
        const std::vector<float> out = renderStereo(d, 48000, nullptr, [&](uint32_t block, InstanceId id) {
            auto next = std::make_shared<AudioEventDesc>(*d);
            if (block == 20) next->chain = split;
            else if (block == 40) next->chain = split, next->chain.back().inputs[1].gainDb = 0.0f;
            else if (block == 60) next->tracks[0].clips[0].chain = split;
            else return;
            engine.updateEvent(id, next);
        });
        auto levelAt = [&](uint32_t block) { return rmsOf(out, block * 1024, (block + 8) * 1024) / rmsOf(out, 8 * 1024, 16 * 1024); };
        CHECK(near(levelAt(28), expected, 0.01f) && near(levelAt(48), 0.75f, 0.01f) && near(levelAt(70), expected, 0.01f));
        float jump = 0.0f;
        for (size_t i = 24 * 1024; i < 59 * 1024; i += 2) jump = std::max(jump, std::fabs(out[i] - out[i - 2]));
        CHECK(jump < 0.2f);
    }
    // ---- keys pressed by hand (the editor's keyboard): they sound over an empty pattern, stay down over an edit, and let go
    {
        auto d = std::make_shared<AudioEventDesc>();
        d->spatial = false;
        AudioTrack t;
        t.id = "t1";
        t.instrument = element("inst", "test.level");
        AudioClip c;
        c.id = "keys";
        c.pattern = "p1";
        c.length = 3600.0f;
        t.clips = {c};
        d->tracks = {t};
        d->patterns = {AudioPattern{"p1", "", 4.0f, {}}};
        const std::vector<float> out = renderStereo(d, 48000, nullptr, [&](uint32_t block, InstanceId id) {
            if (block == 10) engine.note(id, 0, 60, 100);
            else if (block == 20) {
                auto next = std::make_shared<AudioEventDesc>(*d);  // a chain on the clip: another strip, the same clip
                next->tracks[0].volumeDb = -6.0206f;
                engine.updateEvent(id, next);
            } else if (block == 30) engine.note(id, 0, 60, 0);
        });
        const size_t half = 1024;  // (samples of 512 stereo frames)
        CHECK(std::fabs(out[8 * half]) < 1e-6f && near(out[16 * half], 0.060f, 1e-3f));
        CHECK(near(out[27 * half], 0.030f, 1e-3f) && std::fabs(out[36 * half]) < 1e-6f);
    }
    // ---- a clip's effects are rendered into the bake, and moving a node on the canvas does not render it again
    {
        AudioEventDesc d = *toneEvent();
        d.assignIds();
        CHECK(!trackLiveReason(d, 0).empty());
        d.tracks[0].clips[0].chain = split;
        CHECK(trackLiveReason(d, 0).empty());
        const uint64_t h = stemHash(d, {0}, {});
        d.tracks[0].clips[0].chain[1].x = 400.0f;
        CHECK(stemHash(d, {0}, {}) == h);
        d.tracks[0].clips[0].chain[3].inputs[1].gainDb = -3.0f;
        CHECK(stemHash(d, {0}, {}) != h);
    }
    // ---- how long a sound graph is: what it says, or until it is silent (a clip on the timeline is that long)
    {
        CHECK(chainEffects(split) == 2 && chainEffects({in}) == 0);
        const fs::path src = p.root / "Audio" / "Sources";
        SoundGraphDesc g = SoundGraphDesc::fromJson(nlohmann::json::parse(R"({"length": 0.75, "nodes": [
            {"id": "tone", "type": "osc"}, {"id": "env", "type": "env", "params": {"attack": 0.001, "decay": 0.2}},
            {"id": "level", "type": "multiply", "in": {"a": "tone", "b": "env"}}, {"id": "out", "type": "output", "in": {"in": "level"}}]})"));
        CHECK(writeSoundGraph(src / "fixed.soundgraph", g));
        g.length = 0.0f;
        CHECK(writeSoundGraph(src / "open.soundgraph", g));
        p.assets.refresh();
        const AssetInfo* fixed = p.assets.findByPath(src / "fixed.soundgraph");
        const AssetInfo* open = p.assets.findByPath(src / "open.soundgraph");
        CHECK(fixed && open);
        if (fixed && open) {
            CHECK(std::fabs(engine.soundLength(fixed->id) - 0.75f) < 0.001f);
            const float seconds = engine.soundLength(open->id);
            CHECK(seconds > 0.1f && seconds < 2.0f);
        }
    }
    engine.shutdown();
    unregisterPlugin("test.gain");
    unregisterPlugin("test.level");
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}
