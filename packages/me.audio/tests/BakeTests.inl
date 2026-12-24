// Stage 7 of the workstation: exports are the same every time, frozen and baked tracks sound like the live ones,
// the build's report, costs per event / track / effect.

float diffRms(const std::vector<float>& a, const std::vector<float>& b, size_t n) {
    double e = 0.0;
    for (size_t i = 0; i < n && i < a.size() && i < b.size(); ++i) e += static_cast<double>(a[i] - b[i]) * (a[i] - b[i]);
    return static_cast<float>(std::sqrt(e / static_cast<double>(std::max<size_t>(1, n))));
}

void testBake() {
    ClipProject p;
    const bool ok = clipProject(p);
    CHECK(ok);
    if (!ok) return;
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    const fs::path audio = p.root / "Audio";

    // an event of three tracks: a tone through a delay and a look-ahead limiter (latency), a noise whose volume
    // follows a parameter (it stays live), a tone with a layer; a compressor on the event
    AudioEventDesc d;
    d.spatial = false;
    d.fadeOut = 0.0f;
    AudioParameterDesc level;
    level.name = "Level";
    level.defaultValue = 0.5f;
    d.parameters = {level};
    AudioTrack a;
    a.name = "Tone";
    a.clips = {clipOf(p.tone, 0.0f, 0.5f)};
    a.chain = {element("dl", "me.delay", {{"time", 0.12f}, {"feedback", 0.4f}, {"mix", 0.4f}}), element("lim", "me.lookaheadLimiter")};
    AudioTrack b;
    b.name = "Noise";
    b.clips = {clipOf(p.noiseA, 0.1f, 0.4f)};
    AudioTrack layered;
    layered.name = "Layer";
    layered.clips = {clipOf(p.tone, 0.2f, 0.3f)};
    layered.layer.parameter = "Level";
    layered.layer.min = 0.6f;
    d.tracks = {a, b, layered};
    d.chain = {element("comp", "me.compressor", {{"threshold", -20.0f}, {"ratio", 3.0f}})};
    d.assignIds();
    Modulation follow;
    follow.target = d.tracks[1].id + ".volume";
    follow.source = ModSource::Parameter;
    follow.parameter = "Level";
    follow.curve = Curve::lines({{0.0f, -20.0f}, {1.0f, 0.0f}});
    d.modulations = {follow};
    d.assignIds();

    // ---- which tracks can be baked, and why the others cannot
    CHECK(trackLiveReason(d, 0).empty());
    {
        AudioEventDesc plain = d;
        plain.tracks[0].chain.clear();  // sounds as they are: nothing to save
        CHECK(trackLiveReason(plain, 0).find("nothing to save") != std::string::npos);
    }
    CHECK(trackLiveReason(d, 1).find("Level") != std::string::npos);
    CHECK(trackLiveReason(d, 2).find("layer") != std::string::npos);
    CHECK(tracksToBake(d) == std::vector<int>{0});
    {
        AudioEventDesc r = d;
        r.tracks[0].clips[0].volumeRandomDb = 3.0f;
        CHECK(!trackLiveReason(r, 0).empty());
        r = d;
        r.pitchRandomSemitones = 1.0f;
        CHECK(tracksToBake(r).empty());
        r = d;
        r.bake = BakeMode::Always;
        CHECK((tracksToBake(r) == std::vector<int>{0, 1}));  // the layer stays live
        r.bake = BakeMode::Never;
        CHECK(tracksToBake(r).empty());
        // the hash follows what the render depends on, not the track's sends, mute or name
        AudioEventDesc h = d;
        h.tracks[0].name = "Renamed";
        h.tracks[0].sends = {{"Reverb", -6.0f}};
        CHECK(stemHash(h, {0}) == stemHash(d, {0}));
        h.tracks[0].chain[0].setParam("time", 0.2f);
        CHECK(stemHash(h, {0}) != stemHash(d, {0}));
    }

    // ---- an export is the same every time
    RenderOptions o;
    o.maxSeconds = 2.0f;
    o.parameters = {{"Level", 0.5f}};
    RenderResult r1, r2;
    CHECK(renderEvent(d, o, r1) && renderEvent(d, o, r2));
    CHECK(r1.frames == r2.frames && r1.frames > 0 && std::memcmp(r1.samples.data(), r2.samples.data(), r1.samples.size() * sizeof(float)) == 0);

    // ---- a frozen track sounds like the live one (rendered at 32-bit float: no difference but rounding)
    {
        MixerDesc empty;
        empty.limiter = false;
        RenderOptions so = o;
        so.mixer = &empty;
        so.maxSeconds = 600.0f;
        RenderResult stem;
        CHECK(renderEvent(stemEvent(d, {0}), so, stem));
        CHECK(stem.latencyFrames > 0);  // the look-ahead limiter
        const fs::path file = p.root / "frozen.wav";
        const std::vector<float> trimmed(stem.samples.begin() + 2 * kPlaybackDelayFrames, stem.samples.end());
        CHECK(writeWavFile(file, trimmed.data(), trimmed.size() / 2, 2, stem.sampleRate, 32));
        AudioEventDesc frozen = d;
        frozen.tracks[0].frozen = true;
        const AssetId frozenId = 0xF20F20F2ull;
        freezeTrack(frozen, 0, frozenId, static_cast<float>(trimmed.size() / 2) / static_cast<float>(stem.sampleRate),
                    renderLatency(stem.latencyFrames, stem.sampleRate));
        frozen.files = {{frozenId, file}};
        CHECK(frozen.tracks[0].chain.empty() && frozen.tracks[0].id == d.tracks[0].id && frozen.modulations.size() == 1);
        RenderResult live, ice;
        CHECK(renderEvent(d, o, live) && renderEvent(frozen, o, ice));
        const size_t n = std::min(live.samples.size(), ice.samples.size());
        const float err = diffRms(live.samples, ice.samples, n), level0 = rmsOf(live.samples, 0, n);
        std::printf("  frozen track: %.2e rms difference (of %.3f)\n", err, level0);
        CHECK(level0 > 0.05f && err < 1e-4f);
    }

    // ---- baking in a build: the event is written with the baked track, it sounds like the live one, the report
    {
        CHECK(writeAudioEvent(audio / "Events" / "Music" / "Bake Me.audioevent", d));
        AudioEventDesc never = d;
        never.bake = BakeMode::Never;
        CHECK(writeAudioEvent(audio / "Events" / "Keep.audioevent", never));
        p.assets.refresh();
        const fs::path build = p.root / "Build" / "Audio";
        std::error_code ec;
        fs::create_directories(build, ec);
        fs::copy(audio, build, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        CHECK(!ec);
        BakeOptions bo;
        bo.projectAudio = audio;
        bo.buildAudio = build;
        bo.quality = 0.8f;
        BakeReport report;
        std::string error;
        CHECK(bakeAudioEvents(bo, report, &error));
        CHECK(report.events.size() == 1 && report.warnings.empty());
        if (report.events.size() == 1) {
            const BakeReport::Event& e = report.events[0];
            CHECK(e.name == "Music/Bake Me" && e.baked == std::vector<std::string>{"Tone"} && e.live.size() == 2 && e.bytes > 0);
            const std::vector<std::string> lines = bakeReportLines(report);
            for (const std::string& l : lines) std::printf("  build: %s\n", l.c_str());
            CHECK(!lines.empty() && lines[0].find("baked Music/Bake Me: Tone") == 0);
        }
        AudioEventDesc baked;
        CHECK(readAudioEvent(build / "Events" / "Music" / "Bake Me.audioevent", baked));
        CHECK(baked.tracks.size() == 3 && baked.tracks.back().name == "Baked" && baked.chain.size() == 1 && baked.modulations.size() == 1);
        AudioEventDesc kept;
        CHECK(readAudioEvent(build / "Events" / "Keep.audioevent", kept) && kept.tracks.size() == 3 && kept.tracks[0].name == "Tone");
        fs::path sound;
        for (auto it = fs::directory_iterator(build / "Sources" / "Baked" / "Music", ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            if (it->path().extension() == ".ogg") sound = it->path();
        CHECK(!sound.empty() && fs::exists(fs::path(sound).concat(".meta")));
        if (!sound.empty() && !baked.tracks.empty() && !baked.tracks.back().clips.empty()) {
            baked.files = {{baked.tracks.back().clips[0].sounds[0].source, sound}};
            RenderResult live, fromBake;
            CHECK(renderEvent(d, o, live) && renderEvent(baked, o, fromBake));
            const size_t n = std::min(live.samples.size(), fromBake.samples.size());
            const float err = diffRms(live.samples, fromBake.samples, n), level0 = rmsOf(live.samples, 0, n);
            std::printf("  baked (Vorbis q0.8): %.2e rms difference of %.3f (%.1f dB under)\n", err, level0, 20.0 * std::log10(err / level0));
            CHECK(level0 > 0.05f && err < level0 * 0.05f);  // lossy, but 26 dB under the sound at least
            // the encoder: the same samples make the same file
            const fs::path again = p.root / "again.ogg", again2 = p.root / "again2.ogg";
            CHECK(writeOggVorbis(again, live.samples.data(), live.frames, 2, live.sampleRate, 0.5f) &&
                  writeOggVorbis(again2, live.samples.data(), live.frames, 2, live.sampleRate, 0.5f));
            CHECK(fs::file_size(again, ec) == fs::file_size(again2, ec) && fs::file_size(again, ec) > 0);
            const auto decoded = decodeSoundFile(again, 0);
            CHECK(decoded && decoded->channels == 2 && decoded->frames == live.frames);
        }
    }

    // ---- what events, tracks and effects cost
    {
        CHECK(startClean());
        auto ev = std::make_shared<AudioEventDesc>(d);
        InstanceId id = 0;
        AudioEngine& engine = AudioEngine::instance();
        engine.costs();  // turns the measurement on
        renderStereo(ev, 9600, &id, nullptr, true);
        const std::vector<CostInfo> costs = engine.costs();
        CHECK(costs.size() == 1);
        if (costs.size() == 1) {
            const CostInfo& c = costs[0];
            CHECK(c.id == id && c.ms > 0.0f && c.tracks.size() == 3 && c.chain.size() == 1 && c.chain[0].plugin == "me.compressor");
            CHECK(c.tracks.size() == 3 && c.tracks[0].elements.size() == 2 && c.tracks[0].ms > 0.0f && c.tracks[0].elements[0].ms > 0.0f &&
                  c.tracks[0].ms <= c.ms && c.tracks[0].voices == -1);
            std::printf("  costs: event %.4f ms per block, track Tone %.4f (delay %.4f, limiter %.4f), compressor %.4f\n", c.ms, c.tracks[0].ms,
                        c.tracks[0].elements[0].ms, c.tracks[0].elements[1].ms, c.chain[0].ms);
        }
        engine.stopOwner(&g_owner, true);
        engine.shutdown();
    }
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}
