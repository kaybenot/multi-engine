// Part of AudioTests.cpp (included inside its anonymous namespace, after LegacyRender.inl): clips of the audio
// workstation (stage 1): an offset into the sound (trimming the left edge), cutting a clip in two, reversing,
// fade curves, crossfades of overlapping clips, per-track meters, and the files of format 3 (ids, old files).
//
// A clip's first output sample is the sound's sample just before its offset (the renderer interpolates one
// source frame behind, as miniaudio's resampler did; see EventNode::render): output frame start + k plays
// sample offset + k - 1.

constexpr uint32_t kClipRate = 48000;

struct ClipProject {
    fs::path root;
    AssetDatabase assets;
    AssetId ramp = 0, noiseA = 0, noiseB = 0, tone = 0;
    std::vector<float> rampSamples;
};

bool clipProject(ClipProject& p) {
    p.root = fs::temp_directory_path() / "me_audio_clip_tests";
    std::error_code ec;
    fs::remove_all(p.root, ec);
    if (!ensureAudioProject(p.root / "Audio")) return false;
    const fs::path src = p.root / "Audio" / "Sources";
    // a ramp: every sample says where it is (8 steps of 16 bits apart), so a wrong offset shows at once; decoded,
    // a 16-bit sample is v / 32768
    const uint32_t rampFrames = 4000;
    p.rampSamples.resize(rampFrames);
    for (uint32_t i = 0; i < rampFrames; ++i) p.rampSamples[i] = static_cast<float>(i * 8) / 32768.0f;
    writeWav(src / "ramp.wav", kClipRate, rampFrames, 1, [&](uint32_t i, uint16_t) { return static_cast<float>(i * 8) / 32767.0f; });
    uint32_t a = 1, b = 99991;
    writeWav(src / "noiseA.wav", kClipRate, kClipRate, 1, [&](uint32_t, uint16_t) {
        a = a * 1664525u + 1013904223u;
        return 0.4f * (static_cast<float>(a >> 8) / 8388608.0f - 1.0f);
    });
    writeWav(src / "noiseB.wav", kClipRate, kClipRate, 1, [&](uint32_t, uint16_t) {
        b = b * 22695477u + 1u;
        return 0.4f * (static_cast<float>(b >> 8) / 8388608.0f - 1.0f);
    });
    writeWav(src / "tone.wav", kClipRate, kClipRate, 1, [&](uint32_t i, uint16_t) { return 0.5f * std::sin(6.2831853f * 1000.0f * static_cast<float>(i) / kClipRate); });
    // no limiter: these tests look at exact samples
    MixerDesc mixer = MixerDesc::defaults();
    mixer.limiter = false;
    if (!writeJsonFile(p.root / "Audio" / "Mixer.json", mixer.toJson())) return false;
    if (!p.assets.open(p.root)) return false;
    auto idOf = [&](const char* name) {
        const AssetInfo* info = p.assets.findByPath(src / name);
        return info ? info->id : AssetId(0);
    };
    p.ramp = idOf("ramp.wav");
    p.noiseA = idOf("noiseA.wav");
    p.noiseB = idOf("noiseB.wav");
    p.tone = idOf("tone.wav");
    return p.ramp && p.noiseA && p.noiseB && p.tone;
}

// Renders `desc` from the start for `frames` frames; returns the left channel.
std::vector<float> renderClips(std::shared_ptr<AudioEventDesc> desc, uint32_t frames, InstanceId* idOut = nullptr) {
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    options.loading = Loading::Sync;
    options.seed = 7;
    std::vector<float> left;
    if (!engine.start(options)) return left;
    desc->spatial = false;
    desc->fadeOut = 0.0f;
    PlayParams p;
    p.owner = &g_owner;
    const InstanceId id = engine.play(0x8801, desc, p);
    if (idOut) *idOut = id;
    std::vector<float> block(512 * 2);
    for (uint32_t done = 0; done < frames; done += 512) {
        engine.update();
        engine.readFrames(block.data(), 512);
        for (uint32_t k = 0; k < 512 && done + k < frames; ++k) left.push_back(block[k * 2]);
    }
    engine.stopOwner(&g_owner, true);
    engine.shutdown();
    return left;
}

AudioClip clipOf(AssetId sound, float start, float length, float offset = 0.0f) {
    AudioClip c;
    c.sounds = {{sound, 1.0f}};
    c.start = start;
    c.length = length;
    c.offset = offset;
    return c;
}

std::shared_ptr<AudioEventDesc> oneTrack(std::vector<AudioClip> clips) {
    auto d = std::make_shared<AudioEventDesc>();
    d->tracks.push_back(AudioTrack{});
    d->tracks[0].clips = std::move(clips);
    return d;
}

float rmsOf(const std::vector<float>& s, size_t from, size_t to) {
    double e = 0.0;
    for (size_t i = from; i < to && i < s.size(); ++i) e += static_cast<double>(s[i]) * s[i];
    return static_cast<float>(std::sqrt(e / static_cast<double>(std::max<size_t>(1, to - from))));
}

void testClips() {
    ClipProject p;
    const bool ok = clipProject(p);
    CHECK(ok);
    if (!ok) return;
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    const float sr = static_cast<float>(kClipRate);

    // ---- trimmed on the left: the clip plays the sound from its offset (at 1000 frames: sample 1000 + k - 1)
    {
        const uint32_t start = 960, offset = 1000;  // 20 ms in, 1000 frames into the sound
        const std::vector<float> out = renderClips(oneTrack({clipOf(p.ramp, start / sr, 0.0f, offset / sr)}), 4800);
        float worst = 0.0f;
        for (uint32_t k = 1; k < 2000; ++k) worst = std::max(worst, std::fabs(out[start + k] - p.rampSamples[offset + k - 1]));
        CHECK(worst < 1e-5f);
        CHECK(std::fabs(out[start - 1]) < 1e-9f);  // nothing before the clip
        // it ends where the sound does: 4000 - 1000 frames after its start (+ the frame it runs behind)
        CHECK(std::fabs(out[start + 3001]) < 1e-9f && std::fabs(out[start + 2999]) > 0.0f);
        if (worst >= 1e-5f) std::printf("  clip offset: worst %.6f\n", worst);
    }

    // ---- cut in two anywhere (on a frame, as the editor cuts): the two halves are the clip
    {
        const float start = 0.01f, length = 0.06f;
        const std::vector<float> whole = renderClips(oneTrack({clipOf(p.ramp, start, length, 0.002f)}), 4800);
        for (float cut : {590.0f / sr, 1781.0f / sr, 2400.0f / sr}) {
            // where the cut falls on the timeline, and how far into the sound the second half begins
            const float first = cut - start;
            const std::vector<float> halves = renderClips(oneTrack({clipOf(p.ramp, start, first, 0.002f), clipOf(p.ramp, cut, length - first, 0.002f + first)}), 4800);
            float worst = 0.0f;
            for (size_t k = 0; k < whole.size(); ++k) worst = std::max(worst, std::fabs(whole[k] - halves[k]));
            CHECK(worst < 1e-6f);
            if (worst >= 1e-6f) std::printf("  cut at %.4f s: differs by %.6f\n", cut, worst);
        }
    }

    // ---- reversed: the sound backwards (offset 0 = its last sample)
    {
        AudioClip c = clipOf(p.ramp, 0.0f, 0.0f);
        c.reverse = true;
        const std::vector<float> out = renderClips(oneTrack({c}), 4800);
        float worst = 0.0f;
        for (uint32_t k = 1; k < 3999; ++k) worst = std::max(worst, std::fabs(out[k] - p.rampSamples[4000 - k]));
        CHECK(worst < 1e-5f);
    }

    // ---- fade curves: half way through a fade-in, the gain each curve promises
    {
        const uint32_t fade = 4800;
        for (FadeCurve curve : {FadeCurve::Linear, FadeCurve::EqualPower, FadeCurve::Exponential, FadeCurve::SCurve}) {
            AudioClip c = clipOf(p.tone, 0.0f, 0.5f);
            c.fadeIn = fade / sr;
            c.fadeInCurve = curve;
            const std::vector<float> faded = renderClips(oneTrack({c}), 9600);
            const std::vector<float> plain = renderClips(oneTrack({clipOf(p.tone, 0.0f, 0.5f)}), 9600);
            // the RMS over a window around the middle of the fade against the unfaded tone
            const float ratio = rmsOf(faded, fade / 2 - 240, fade / 2 + 240) / std::max(1e-9f, rmsOf(plain, fade / 2 - 240, fade / 2 + 240));
            const float expected = curve == FadeCurve::Linear ? 0.5f : curve == FadeCurve::EqualPower ? 0.7071f : curve == FadeCurve::Exponential ? 0.125f : 0.5f;
            CHECK(std::fabs(ratio - expected) < 0.01f);
            if (std::fabs(ratio - expected) >= 0.01f) std::printf("  fade curve %s: %.3f, expected %.3f\n", fadeCurveName(curve), ratio, expected);
        }
    }

    // ---- crossfade: two uncorrelated sounds overlapping on a track keep the level (equal power)
    {
        const std::vector<float> out = renderClips(oneTrack({clipOf(p.noiseA, 0.0f, 0.3f), clipOf(p.noiseB, 0.2f, 0.3f)}), static_cast<uint32_t>(0.5f * sr));
        const float before = rmsOf(out, static_cast<size_t>(0.1f * sr), static_cast<size_t>(0.19f * sr));
        float low = 1e9f, high = 0.0f;
        for (float t = 0.2f; t < 0.3f; t += 0.01f) {
            const float r = rmsOf(out, static_cast<size_t>(t * sr), static_cast<size_t>((t + 0.01f) * sr));
            low = std::min(low, r);
            high = std::max(high, r);
        }
        CHECK(low > before * 0.85f && high < before * 1.15f);  // within about 1.4 dB
        std::printf("  crossfade: level %.3f, during the overlap %.3f .. %.3f\n", before, low, high);
        // a track that does not crossfade (files of version 2) adds them up
        auto plain = oneTrack({clipOf(p.noiseA, 0.0f, 0.3f), clipOf(p.noiseB, 0.2f, 0.3f)});
        plain->tracks[0].crossfade = false;
        const std::vector<float> summed = renderClips(plain, static_cast<uint32_t>(0.5f * sr));
        CHECK(rmsOf(summed, static_cast<size_t>(0.22f * sr), static_cast<size_t>(0.28f * sr)) > before * 1.3f);
    }

    // ---- per-track meters of the preview
    {
        AudioEngine& engine = AudioEngine::instance();
        StartOptions options;
        options.noDevice = true;
        options.loading = Loading::Sync;
        CHECK(engine.start(options));
        auto d = std::make_shared<AudioEventDesc>();
        d->spatial = false;
        d->tracks.resize(2);
        d->tracks[0].clips = {clipOf(p.tone, 0.0f, 0.5f)};
        d->tracks[1].clips = {clipOf(p.tone, 0.0f, 0.5f)};
        d->tracks[1].volumeDb = -6.0206f;
        PlayParams pp;
        pp.owner = &g_owner;
        const InstanceId id = engine.play(0x8802, d, pp);
        engine.setTrackMetering(id, true);
        std::vector<float> block(512 * 2);
        for (int i = 0; i < 10; ++i) {
            engine.update();
            engine.readFrames(block.data(), 512);
        }
        const auto peaks = engine.takeTrackPeaks(id);
        CHECK(peaks.size() == 2);
        if (peaks.size() == 2) CHECK(near(peaks[0][0], 0.5f, 0.01f) && near(peaks[1][0], 0.25f, 0.01f) && near(peaks[0][1], peaks[0][0], 1e-6f));
        engine.stopOwner(&g_owner, true);
        engine.shutdown();
    }

    // ---- format 3: ids, the new clip fields; format 2 is read as it sounded
    {
        AudioEventDesc d;
        d.tracks.resize(2);
        d.tracks[0].clips = {clipOf(p.ramp, 0.0f, 0.2f, 0.05f), clipOf(p.ramp, 0.1f, 0.2f)};
        d.tracks[0].clips[0].reverse = true;
        d.tracks[0].clips[0].fadeOutCurve = FadeCurve::SCurve;
        d.tracks[1].clips = {clipOf(p.tone, 0.0f, 0.0f)};
        d.tracks[1].id = "t1";  // taken: the first track gets another id
        d.assignIds();
        CHECK(d.tracks[1].id == "t1" && !d.tracks[0].id.empty() && d.tracks[0].id != "t1");
        CHECK(d.tracks[0].clips[0].id != d.tracks[0].clips[1].id && !d.tracks[1].clips[0].id.empty());
        const nlohmann::json j = d.toJson();
        CHECK(j["version"] == 3 && j["tracks"][0].contains("clips") && !j["tracks"][0].contains("instruments"));
        const AudioEventDesc r = AudioEventDesc::fromJson(j);
        CHECK(r.tracks.size() == 2 && r.tracks[0].clips.size() == 2 && r.tracks[0].crossfade);
        CHECK(near(r.tracks[0].clips[0].offset, 0.05f) && r.tracks[0].clips[0].reverse && r.tracks[0].clips[0].fadeOutCurve == FadeCurve::SCurve);
        CHECK(r.tracks[0].clips[0].id == d.tracks[0].clips[0].id && r.tracks[1].id == "t1");
        // version 2: "instruments", no ids (made when read), no crossfade
        const AudioEventDesc old = AudioEventDesc::fromJson(nlohmann::json{
            {"version", 2}, {"tracks", nlohmann::json::array({{{"name", "A"}, {"instruments", nlohmann::json::array({{{"start", 0.5}, {"sounds", {"00000000000000ff"}}}})}}})}});
        CHECK(old.tracks.size() == 1 && old.tracks[0].clips.size() == 1 && !old.tracks[0].crossfade);
        CHECK(old.tracks[0].id == "t1" && old.tracks[0].clips[0].id == "c1" && near(old.tracks[0].clips[0].start, 0.5f));
    }

    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}
