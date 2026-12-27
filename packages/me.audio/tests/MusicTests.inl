// Part of AudioTests.cpp (included inside its anonymous namespace, after ModTests.inl): music (stage 5): the tempo
// map, the format, a transition quantized to the bar landing on its exact sample (also with game frames of 500 ms
// and the control thread), the music clock (no beat lost or doubled across loop passes), a stinger on the bar,
// layers switching at bar lines.

size_t firstSound(const std::vector<float>& stereo, size_t from = 0, float threshold = 1e-4f) {
    for (size_t i = from; i * 2 < stereo.size(); ++i)
        if (std::fabs(stereo[i * 2]) > threshold) return i;
    return SIZE_MAX;
}

void testMusic() {
    // ---- the tempo map: 120 bpm in 4/4, then from 4 s 90 bpm in 3/4
    {
        AudioMarker change;
        change.time = 4.0f;
        change.tempo = 90.0f;
        change.meterBeats = 3;
        change.meterNote = 4;
        const TempoMap map(120.0f, 4, 4, {change});
        CHECK(near(static_cast<float>(map.beatAt(1.0)), 2.0f) && near(static_cast<float>(map.barAt(2.0)), 1.0f));
        CHECK(near(static_cast<float>(map.nextBar(0.7)), 2.0f) && near(static_cast<float>(map.nextBeat(0.7)), 1.0f));
        CHECK(near(static_cast<float>(map.nextBar(2.0)), 2.0f));  // on a bar line: that one
        CHECK(near(static_cast<float>(map.barAt(4.0)), 2.0f) && near(static_cast<float>(map.tempoAt(5.0)), 90.0f));
        CHECK(near(static_cast<float>(map.timeOfBar(3.0)), 6.0f));  // a bar of 3 beats at 90 bpm: 2 s
        int beats = 0, note = 0;
        map.meterAt(5.0, beats, note);
        CHECK(beats == 3 && note == 4);
        CHECK(TempoMap(0.0f, 4, 4, {}).empty());
    }

    // ---- the format
    {
        AudioEventDesc d;
        d.tracks.resize(2);
        d.tempo = 128.0f;
        d.meterBeats = 6;
        d.meterNote = 8;
        d.markers = {{"Drop", 7.5f, 140.0f, 0, 0}};
        d.sections = {{"Explore", 0.0f, 8.0f, true}, {"Combat", 8.0f, 16.0f, true}};
        AudioTransition t;
        t.to = "Combat";
        t.from = "Explore";
        t.parameter = "State";
        t.label = "Combat";
        t.quantize = Quantize::Beat;
        t.kind = TransitionKind::Cut;
        d.transitions = {t};
        d.tracks[1].layer.parameter = "Intensity";
        d.tracks[1].layer.min = 0.5f;
        d.assignIds();
        const nlohmann::json j = d.toJson();
        const AudioEventDesc back = AudioEventDesc::fromJson(j);
        CHECK(near(back.tempo, 128.0f) && back.meterBeats == 6 && back.meterNote == 8);
        CHECK(back.markers.size() == 1 && back.markers[0].name == "Drop" && near(back.markers[0].tempo, 140.0f));
        CHECK(back.sections.size() == 2 && back.findSection("Combat") && back.sectionAt(9.0f) == &back.sections[1]);
        CHECK(back.transitions.size() == 1 && back.transitions[0].id == "x1" && back.transitions[0].label == "Combat" && back.transitions[0].quantize == Quantize::Beat &&
              back.transitions[0].kind == TransitionKind::Cut);
        CHECK(back.tracks[1].layer.active() && near(back.tracks[1].layer.min, 0.5f) && !back.tracks[0].layer.active());
        CHECK(back.toJson() == j);
        AudioEventDesc plain;
        plain.tracks.resize(1);
        const nlohmann::json pj = plain.toJson();
        CHECK(!pj.contains("tempo") && !pj.contains("sections") && !pj.contains("markers") && !pj.contains("transitions"));
    }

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
    auto rmsAt = [&](const std::vector<float>& out, float from, float to) {
        return rmsOf(out, static_cast<size_t>(from * sr) * 2, static_cast<size_t>(to * sr) * 2);
    };
    // a song at 120 bpm (a bar is 2 s): section A (0..4 s, silent) and B (4..8 s, a tone from its start)
    auto song = [&](TransitionKind kind) {
        auto d = std::make_shared<AudioEventDesc>();
        d->tracks.resize(1);
        AudioClip c = clipOf(p.tone, 4.0f, 4.0f);
        c.loop = true;
        d->tracks[0].clips = {c};
        d->tempo = 120.0f;
        d->sections = {{"A", 0.0f, 4.0f, true}, {"B", 4.0f, 8.0f, true}};
        AudioTransition t;
        t.to = "B";
        t.quantize = Quantize::Bar;
        t.kind = kind;
        t.fade = 0.2f;
        d->transitions = {t};
        d->assignIds();
        return d;
    };

    // ---- a transition asked for at 0.7 s lands on the next bar line, 2 s, to the sample; the clock tells the bar it
    // lands on and the new section
    {
        engine.takeMusicEvents();
        InstanceId played = 0;
        const std::vector<float> out = renderStereo(song(TransitionKind::Cut), static_cast<uint32_t>(sr * 3.0f), &played, [&](uint32_t block, InstanceId id) {
            if (block == static_cast<uint32_t>(0.7f * sr / 512.0f)) CHECK(engine.transitionTo(id, "B"));
        });
        const size_t onset = firstSound(out);
        CHECK(onset != SIZE_MAX && onset >= 96000 && onset <= 96002);
        std::printf("  music: transition on the bar: the target sounds from frame %zu (96000 expected)\n", onset);
        int bars = 0, landed = 0;
        std::string sections;
        for (const MusicEvent& e : engine.takeMusicEvents()) {
            if (e.instance != played) continue;
            if (e.kind == MusicEvent::Kind::Bar) ++bars, landed += e.bar == 2 && std::fabs(e.audioTime - 2.0) < 0.001 ? 1 : 0;
            if (e.kind == MusicEvent::Kind::SectionChanged) sections += e.name + " ";
        }
        CHECK(bars == 2 && landed == 1 && sections == "A B ");
        std::printf("  music: clock over the transition: %d bars (the landing bar told at 2 s: %d), sections %s\n", bars, landed, sections.c_str());
        CHECK(!engine.transitionTo(1234567, "B"));
    }
    // ---- the same by a parameter (a labeled one): the condition starts the transition by itself
    {
        auto d = song(TransitionKind::Cut);
        AudioParameterDesc state;
        state.name = "State";
        state.kind = ParameterKind::Labeled;
        state.labels = {"Explore", "Combat"};
        state.max = 1.0f;
        d->parameters = {state};
        d->transitions[0].parameter = "State";
        d->transitions[0].label = "Combat";
        d->transitions[0].from = "A";
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 4.5f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == static_cast<uint32_t>(2.3f * sr / 512.0f)) engine.setParameterLabel(id, "State", "Combat", true);
        });
        const size_t onset = firstSound(out);
        CHECK(onset != SIZE_MAX && onset >= 192000 && onset <= 192002);  // the bar after 2.3 s: 4 s
        std::printf("  music: transition by a labeled parameter: frame %zu (192000 expected)\n", onset);
    }
    // ---- the music clock: one bar looped (0..2 s) for 5 s: bars at 0, 2, 4 s, ten beats, none lost, none twice
    {
        auto d = std::make_shared<AudioEventDesc>();
        d->tracks.resize(1);
        d->tempo = 120.0f;
        d->sections = {{"Loop", 0.0f, 2.0f, true}};
        d->markers = {{"Half", 1.0f, 0.0f, 0, 0}};
        d->tracks[0].clips = {clipOf(p.tone, 0.0f, 0.1f)};  // an event plays only with a sound: a muted track has one
        d->tracks[0].mute = true;
        d->assignIds();
        engine.takeMusicEvents();
        InstanceId id = 0;
        renderStereo(d, static_cast<uint32_t>(sr * 5.0f), &id);
        const std::vector<MusicEvent> events = engine.takeMusicEvents();
        int bars = 0, beats = 0, markers = 0, sections = 0;
        double lastBeat = -1.0;
        bool increasing = true;
        for (const MusicEvent& e : events) {
            if (e.instance != id) continue;
            if (e.kind == MusicEvent::Kind::Bar) ++bars;
            if (e.kind == MusicEvent::Kind::Marker) ++markers;
            if (e.kind == MusicEvent::Kind::SectionChanged) ++sections;
            if (e.kind == MusicEvent::Kind::Beat) {
                ++beats;
                if (e.audioTime <= lastBeat + 0.4) increasing = false;
                lastBeat = e.audioTime;
            }
        }
        CHECK(bars == 3 && beats == 10 && markers == 2 && sections == 1 && increasing);  // markers at 1 and 3 s
        std::printf("  music: clock over 5 s of a looped bar: %d bars, %d beats, %d markers, %d section change\n", bars, beats, markers, sections);
        MusicPosition pos;
        CHECK(!engine.musicPosition(id, pos));  // it has stopped
    }
    // ---- the same with a pause of 80 blocks: the clock waits with the music, and tells no beat twice
    {
        auto d = std::make_shared<AudioEventDesc>();
        d->tracks.resize(1);
        d->tempo = 120.0f;
        d->sections = {{"Loop", 0.0f, 2.0f, true}};
        d->tracks[0].clips = {clipOf(p.tone, 0.0f, 0.1f)};
        d->tracks[0].mute = true;
        d->assignIds();
        engine.takeMusicEvents();
        InstanceId id = 0;
        const uint32_t pausedFrom = static_cast<uint32_t>(1.3f * sr / 512.0f), pausedTo = pausedFrom + 80;
        renderStereo(d, static_cast<uint32_t>(sr * 4.2f) + 80 * 512, &id, [&](uint32_t block, InstanceId i) {
            if (block == pausedFrom || block == pausedTo) engine.pause(i, block == pausedFrom);
        });
        int beats = 0;
        double lastBeat = -1.0;
        bool increasing = true;
        for (const MusicEvent& e : engine.takeMusicEvents()) {
            if (e.instance != id || e.kind != MusicEvent::Kind::Beat) continue;
            ++beats;
            if (e.audioTime <= lastBeat + 0.4) increasing = false;
            lastBeat = e.audioTime;
        }
        std::printf("  music: clock over a pause: %d beats in 4.2 s of music (9 expected), %s\n", beats, increasing ? "in order" : "some twice");
        CHECK(beats == 9 && increasing);
    }
    // ---- a transition that waits for its bar when the music is paused still lands on that bar
    {
        const uint32_t pausedFrom = static_cast<uint32_t>(1.2f * sr / 512.0f), pausedTo = pausedFrom + 100;
        const std::vector<float> out = renderStereo(song(TransitionKind::Cut), static_cast<uint32_t>(sr * 4.0f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == static_cast<uint32_t>(0.7f * sr / 512.0f)) CHECK(engine.transitionTo(id, "B"));
            if (block == pausedFrom || block == pausedTo) engine.pause(id, block == pausedFrom);
        });
        const size_t onset = firstSound(out), expected = 96000 + 100 * 512;
        std::printf("  music: transition over a pause: frame %zu (%zu expected)\n", onset, expected);
        CHECK(onset != SIZE_MAX && onset >= expected && onset <= expected + 2);
    }
    // ---- seeking past a section that loops: it plays there
    {
        const std::vector<float> out = renderStereo(song(TransitionKind::Cut), static_cast<uint32_t>(sr * 1.0f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == 20) engine.seek(id, 5.0f);
        });
        CHECK(firstSound(out) != SIZE_MAX && firstSound(out) < 24 * 512);
    }
    // ---- a stinger asked for at 0.7 s starts on the next bar of the music: 2 s
    {
        auto music = std::make_shared<AudioEventDesc>();
        music->tracks.resize(1);
        music->tempo = 120.0f;
        music->sections = {{"Loop", 0.0f, 8.0f, true}};
        music->tracks[0].clips = {clipOf(p.tone, 0.0f, 0.1f)};
        music->tracks[0].mute = true;
        music->assignIds();
        auto stinger = oneTrack({clipOf(p.tone, 0.0f, 0.5f)});
        stinger->spatial = false;
        InstanceId stung = 0;
        const std::vector<float> out = renderStereo(music, static_cast<uint32_t>(sr * 2.5f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == static_cast<uint32_t>(0.7f * sr / 512.0f)) {
                PlayParams pp;
                pp.owner = &g_owner;
                stung = engine.playStinger(id, 0x8c01, stinger, Quantize::Bar, pp);
                MusicPosition pos;
                CHECK(engine.musicPosition(id, pos) && pos.bar == 0 && near(static_cast<float>(pos.tempo), 120.0f) && pos.section == "Loop");
            }
        });
        CHECK(stung != 0);
        const size_t onset = firstSound(out);
        CHECK(onset != SIZE_MAX && onset >= 96000 && onset <= 96002);
        std::printf("  music: stinger on the bar: frame %zu (96000 expected)\n", onset);
    }
    // ---- the metronome with a count-in: started 1 s late (two beats at 120 bpm), clicks on every beat from now on
    {
        auto d = std::make_shared<AudioEventDesc>();
        d->tracks.resize(1);
        d->tracks[0].clips = {clipOf(p.tone, 0.0f, 0.1f)};
        d->tracks[0].mute = true;
        d->tempo = 120.0f;
        d->sections = {{"Loop", 0.0f, 2.0f, true}};
        d->spatial = false;
        d->fadeOut = 0.0f;
        d->assignIds();
        PlayParams pp;
        pp.owner = &g_owner;
        pp.startDelay = 1.0f;
        const InstanceId id = engine.play(0x8e01, d, pp);
        engine.setMetronome(id, true);
        std::vector<float> out, block(512 * 2);
        for (uint32_t done = 0; done < static_cast<uint32_t>(sr * 2.2f); done += 512) {
            engine.update();
            engine.readFrames(block.data(), 512);
            out.insert(out.end(), block.begin(), block.end());
        }
        engine.stop(id, true);
        bool clicks = true;
        for (int b = 0; b < 4; ++b) {  // 0 and 0.5 s: the count-in; 1.0 and 1.5 s: beats 1 and 2 of the bar
            const size_t at = static_cast<size_t>(b) * 24000;
            clicks = clicks && firstSound(out, at, 1e-3f) <= at + 2 && rmsOf(out, (at + 4000) * 2, (at + 20000) * 2) < 1e-4f;
        }
        CHECK(clicks);
        std::printf("  music: metronome with a count-in: %s\n", clicks ? "clicks at 0, 0.5, 1.0, 1.5 s" : "clicks missing or late");
    }
    // ---- a layer (track 2 while Intensity >= 0.5) comes in at the bar line after the parameter rose
    {
        auto d = std::make_shared<AudioEventDesc>();
        d->tracks.resize(2);
        AudioClip c = clipOf(p.tone, 0.0f, 6.0f);
        c.loop = true;
        d->tracks[1].clips = {c};
        d->tracks[1].layer.parameter = "Intensity";
        d->tracks[1].layer.min = 0.5f;
        d->tracks[1].layer.max = 1.0f;
        d->tracks[1].layer.fade = 0.05f;
        AudioParameterDesc intensity;
        intensity.name = "Intensity";
        d->parameters = {intensity};
        d->tempo = 120.0f;
        d->assignIds();
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 3.0f), nullptr, [&](uint32_t block, InstanceId id) {
            if (block == static_cast<uint32_t>(0.5f * sr / 512.0f)) engine.setParameter(id, "Intensity", 1.0f, true);
        });
        const float before = rmsOf(out, static_cast<size_t>(1.0f * sr) * 2, static_cast<size_t>(1.9f * sr) * 2);
        const float after = rmsOf(out, static_cast<size_t>(2.2f * sr) * 2, static_cast<size_t>(2.9f * sr) * 2);
        CHECK(before < 1e-3f && after > 0.2f);
        const size_t onset = firstSound(out, static_cast<size_t>(1.0f * sr));
        CHECK(onset != SIZE_MAX && onset >= 96000 - 480 && onset <= 96000 + 480);  // the bar line, within a tick
        std::printf("  music: layer in at the bar line: from frame %zu (rms %.4f -> %.3f)\n", onset, before, after);
    }
    // ---- time stretching: the 1 s tone (1 kHz) twice as long, the same pitch; fitted to the tempo the same way
    for (int fit = 0; fit < 2; ++fit) {
        auto d = oneTrack({clipOf(p.tone, 0.0f, 0.0f)});
        if (fit) {
            d->tempo = 60.0f;
            d->tracks[0].clips[0].sourceTempo = 120.0f;  // recorded at 120: at 60 it lasts twice as long
        } else {
            d->tracks[0].clips[0].stretch = 2.0f;
        }
        d->assignIds();
        CHECK(near(d->clipStretch(d->tracks[0].clips[0]), 2.0f));
        const std::vector<float> out = renderStereo(d, static_cast<uint32_t>(sr * 2.5f));
        const float mid = rmsAt(out, 0.5f, 1.5f), late = rmsAt(out, 1.6f, 1.9f), after = rmsAt(out, 2.2f, 2.4f);
        int crossings = 0;
        for (size_t i = static_cast<size_t>(0.5f * sr); i < static_cast<size_t>(1.5f * sr); ++i)
            if ((out[i * 2] >= 0.0f) != (out[(i + 1) * 2] >= 0.0f)) ++crossings;
        CHECK(mid > 0.25f && late > 0.2f && after < 0.01f);
        CHECK(crossings >= 1990 && crossings <= 2010);  // 1 kHz: 2000 zero crossings a second
        std::printf("  music: %s: rms %.3f at 1.6..1.9 s, %d zero crossings a second (2000 = 1 kHz)\n", fit ? "fitted to the tempo" : "stretched x2", late, crossings);
    }
    engine.shutdown();
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}

// The transition with the engine's control thread and a real-time "device", while the game does not call update()
// for three frames of 500 ms: it still lands on its bar to the sample. False: the machine was too busy to tell.
bool musicTiming() {
    ClipProject p;
    if (!clipProject(p)) return true;
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    AudioEngine& engine = AudioEngine::instance();
    engine.shutdown();
    StartOptions options;
    options.noDevice = true;
    options.controlThread = true;
    options.loading = Loading::Sync;
    CHECK(engine.start(options));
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
    auto d = std::make_shared<AudioEventDesc>();
    d->tracks.resize(1);
    AudioClip c = clipOf(p.tone, 1.0f, 1.0f);
    d->tracks[0].clips = {c};
    d->tempo = 240.0f;  // a bar is 1 s
    d->sections = {{"A", 0.0f, 1.0f, true}, {"B", 1.0f, 2.0f, true}};
    d->spatial = false;
    d->assignIds();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    PlayParams pp;
    pp.owner = &g_owner;
    const InstanceId id = engine.play(0x8d01, d, pp);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    MusicPosition pos;
    CHECK(engine.musicPosition(id, pos));
    const long long base = std::llround((pos.audioTime - pos.timeline) * 48000.0);  // the engine frame of timeline 0
    CHECK(engine.transitionTo(id, "B", static_cast<int>(Quantize::Bar)));
    for (int frame = 0; frame < 3; ++frame) std::this_thread::sleep_for(std::chrono::milliseconds(500));  // three game frames of 500 ms
    engine.stop(id, true);
    quit.store(true);
    device.join();
    const float controlPause = engine.stats().controlPauseMs;
    engine.shutdown();
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
    // The timeline is scheduled 100 ms ahead. Sound that is asked for in one go after a pause of the "device" counts against that as much
    // as a pause of the control thread does.
    const float stall = 1000.0f * static_cast<float>(longestStall);
    if (stall + controlPause > 90.0f) {
        std::printf("  music timing: the machine was too busy (the mixing thread stood still for %.0f ms, the control thread for %.0f ms)\n", static_cast<double>(stall),
                    static_cast<double>(controlPause));
        return false;
    }
    // the tone must come a whole number of bars (seconds) after the instance's timeline 0, to the sample
    const size_t onset = firstSound(recorded);
    CHECK(onset != SIZE_MAX);
    if (onset == SIZE_MAX) return true;
    const long long sinceStart = static_cast<long long>(onset) - base;
    const long long offGrid = sinceStart % 48000;
    CHECK(sinceStart >= 48000 && offGrid <= 3);  // the sine's first samples are near zero
    std::printf("  music timing: with 500 ms game frames the target sounded %lld frames after timeline 0 (%lld off the bar)\n", sinceStart, offGrid);
    return true;
}

void testMusicTiming() {
    if (!kThreads) return;  // the web build has no control thread
    for (int attempt = 0; attempt < 5; ++attempt)
        if (musicTiming()) return;
    std::printf("  music timing: skipped\n");
}

// MIDI: a hand-made type 1 file (a tempo track, a note track with running status) and a pattern written and read.
void testMidi() {
    const std::vector<uint8_t> file = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 2, 0, 96,  // type 1, two tracks, 96 ticks a beat
        'M', 'T', 'r', 'k', 0, 0, 0, 19,                      // the tempo track: 100 bpm (600000 us), 3/4
        0, 0xFF, 0x51, 3, 0x09, 0x27, 0xC0, 0, 0xFF, 0x58, 4, 3, 2, 24, 8, 0, 0xFF, 0x2F, 0,
        'M', 'T', 'r', 'k', 0, 0, 0, 26,                      // notes: C4 at beat 0 for a beat, E4 at 1 for half
        0, 0xFF, 0x03, 4, 'B', 'a', 's', 's', 0, 0x90, 60, 100, 96, 60, 0,  // (running status, velocity 0 = off)
        0, 64, 80, 48, 0x80, 64, 0, 0, 0xFF, 0x2F, 0};
    MidiSong song;
    std::string error;
    CHECK(readMidi(file, song, &error));
    CHECK(near(song.tempo, 100.0f, 0.01f) && song.meterBeats == 3 && song.meterNote == 4);
    CHECK(song.tracks.size() == 1 && song.tracks[0].name == "Bass" && song.tracks[0].notes.size() == 2);
    if (song.tracks.size() == 1 && song.tracks[0].notes.size() == 2) {
        const auto& n = song.tracks[0].notes;
        CHECK(n[0].key == 60 && near(n[0].start, 0.0f) && near(n[0].length, 1.0f) && n[0].velocity == 100);
        CHECK(n[1].key == 64 && near(n[1].start, 1.0f) && near(n[1].length, 0.5f) && n[1].velocity == 80);
    }
    CHECK(near(song.length, 1.5f));
    MidiSong bad;
    CHECK(!readMidi(std::vector<uint8_t>{'R', 'I', 'F', 'F'}, bad, &error) && !error.empty());
    // a pattern out and back
    AudioPattern p;
    p.name = "Lead";
    p.length = 4.0f;
    p.notes = {{72, 0.0f, 0.25f, 90}, {74, 0.5f, 0.5f, 127}, {72, 0.5f, 0.25f, 64}};
    MidiSong back;
    CHECK(readMidi(midiBytes(p, 140.0f, 6, 8), back, &error));
    CHECK(near(back.tempo, 140.0f, 0.05f) && back.meterBeats == 6 && back.meterNote == 8 && back.tracks.size() == 1);
    if (back.tracks.size() == 1) {
        CHECK(back.tracks[0].name == "Lead" && back.tracks[0].notes.size() == 3);
        bool same = back.tracks[0].notes.size() == 3;
        for (size_t i = 0; same && i < 3; ++i) {
            const PatternNote& a = p.notes[i];
            bool found = false;
            for (const PatternNote& b : back.tracks[0].notes)
                found = found || (a.key == b.key && near(a.start, b.start, 0.002f) && near(a.length, b.length, 0.002f) && a.velocity == b.velocity);
            same = found;
        }
        CHECK(same);
    }
    std::printf("  midi: a type 1 file read (tempo %.0f, %d/%d, %zu notes), a pattern written and read back\n", song.tempo, song.meterBeats, song.meterNote,
                song.tracks.empty() ? size_t(0) : song.tracks[0].notes.size());
}
