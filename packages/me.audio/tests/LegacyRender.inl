// Part of AudioTests.cpp (included inside its anonymous namespace): events written in the formats of me.audio
// 0.4 (.audioevent v2, Mixer.json v3) must sound the same after every change of the engine.
//
// A temporary project (24 kHz, so the reference stays small) plays a set of scenes that cover what those
// formats can do: a plain one-shot, a timeline of tracks with fades and pitch, a loop region released halfway,
// automation of volume and pitch against a seeking parameter, a 3D sound panned by the built-in panner while it
// moves, a bus with every effect type and a send, a seeded random playlist with randomized volume and pitch, a
// streamed sound, a start in the middle of the timeline, and a snapshot's low-pass. Each scene is rendered
// without a device in blocks of 256 frames (update() before each block, like a game frame) and compared with two
// references:
//
// - tests/data/legacy-render-0.4.bin, rendered by the engine before the audio workstation work began (commit
//   1e77e7f, me.audio 0.4). Scenes the new event renderer plays exactly as before must match it sample by
//   sample; scenes where 0.4 had a defect (docs/design/audio-workstation.md, "Changes during implementation",
//   stage 1) must match its loudness, block by block, within 0.5 dB outside the blocks the defect touched.
// - tests/data/legacy-render.bin, rendered by the current engine: sample by sample, so any later change of how
//   these events sound is caught. `audio_tests --write-legacy-render` writes it again: only do that when a
//   difference is understood and described in that document.
//
// Sample by sample allows differences at the level of rounding: the references are 16-bit, so up to 3 steps of
// 1/32768 per sample.

#ifndef ME_AUDIO_TEST_DATA
#define ME_AUDIO_TEST_DATA "."
#endif

constexpr uint32_t kLegacyRate = 24000;
constexpr uint32_t kLegacyBlock = 256;
constexpr uint32_t kLegacyBlocks = 60;  // 0.64 s
constexpr uint32_t kLegacyMagic = 0x52474c4d;  // "MLGR"
constexpr int kLegacyTolerance = 3;            // 16-bit steps

// A 16-bit .wav of `channels` channels; `sample(frame, channel)` gives -1..1.
template <class Fn>
void writeWav(const fs::path& file, uint32_t rate, uint32_t frames, uint16_t channels, Fn&& sample) {
    std::vector<int16_t> data(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i)
        for (uint16_t c = 0; c < channels; ++c)
            data[static_cast<size_t>(i) * channels + c] = static_cast<int16_t>(std::clamp(sample(i, c), -1.0f, 1.0f) * 32767.0f);
    std::ofstream out(file, std::ios::binary);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t bytes = static_cast<uint32_t>(data.size() * 2);
    out.write("RIFF", 4);
    u32(36 + bytes);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(channels);
    u32(rate);
    u32(rate * channels * 2);
    u16(static_cast<uint16_t>(channels * 2));
    u16(16);
    out.write("data", 4);
    u32(bytes);
    out.write(reinterpret_cast<const char*>(data.data()), bytes);
}

struct LegacyScene {
    std::string name;
    std::vector<int16_t> samples;  // interleaved stereo, kLegacyBlock * kLegacyBlocks frames
};

struct LegacyIds {
    AssetId tone = 0, saw = 0, noise = 0, stereo = 0, click = 0, eventFile = 0;
};

std::string hexId(AssetId id) { return AssetDatabase::idToString(id); }

// The scenes: each plays into a freshly started engine and may act before a block (`at`).
struct LegacyScript {
    const char* name;
    std::function<void(AudioEngine&, const LegacyIds&, std::vector<InstanceId>&)> start;
    std::function<void(AudioEngine&, const LegacyIds&, std::vector<InstanceId>&, uint32_t block)> at;
};

std::shared_ptr<AudioEventDesc> legacyEvent(const nlohmann::json& j) { return std::make_shared<AudioEventDesc>(AudioEventDesc::fromJson(j)); }

std::vector<LegacyScript> legacyScripts() {
    using json = nlohmann::json;
    std::vector<LegacyScript> s;
    auto play2d = [](AudioEngine& e, AssetId key, const json& j, std::vector<InstanceId>& ids, float startTime = 0.0f) {
        PlayParams p;
        p.owner = &g_owner;
        p.startTime = startTime;
        ids.push_back(e.play(key, legacyEvent(j), p));
    };
    s.push_back({"one-shot",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     play2d(e, 0x7001, json{{"version", 2}, {"spatial", false}, {"volumeDb", -3.0}, {"fadeOut", 0.05},
                                            {"tracks", json::array({{{"name", "Audio 1"}, {"instruments", json::array({{{"sounds", {hexId(id.tone)}}}})}}})}},
                            ids);
                 },
                 nullptr});
    s.push_back({"timeline",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     json tracks = json::array();
                     tracks.push_back({{"name", "A"},
                                       {"volumeDb", -6.0},
                                       {"instruments", json::array({{{"start", 0.1}, {"length", 0.3}, {"fadeIn", 0.05}, {"fadeOut", 0.1}, {"sounds", {hexId(id.tone)}}},
                                                                    {{"start", 0.45}, {"length", 0.12}, {"volumeDb", -2.0}, {"sounds", {hexId(id.click)}}}})}});
                     tracks.push_back({{"name", "B"},
                                       {"instruments", json::array({{{"start", 0.25}, {"length", 0.35}, {"pitchSemitones", 7.0}, {"fadeOut", 0.05}, {"sounds", {hexId(id.saw)}}}})}});
                     play2d(e, 0x7002, json{{"version", 2}, {"spatial", false}, {"tracks", tracks}}, ids);
                 },
                 nullptr});
    s.push_back({"loop-region",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     json tracks = json::array();
                     tracks.push_back({{"name", "Loop"},
                                       {"instruments", json::array({{{"start", 0.0}, {"length", 0.5}, {"sounds", {hexId(id.saw)}}},
                                                                    {{"start", 0.12}, {"length", 0.06}, {"sounds", {hexId(id.click)}}}})}});
                     play2d(e, 0x7003, json{{"version", 2}, {"spatial", false}, {"loopRegion", {{"start", 0.1}, {"end", 0.22}}}, {"tracks", tracks}}, ids);
                 },
                 [](AudioEngine& e, const LegacyIds&, std::vector<InstanceId>& ids, uint32_t block) {
                     if (block == 40) e.release(ids[0]);
                 }});
    s.push_back({"automation",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     json tracks = json::array();
                     tracks.push_back({{"name", "Engine"},
                                       {"instruments", json::array({{{"loop", true}, {"sounds", {hexId(id.saw)}}}})},
                                       {"automation", json::array({{{"target", "volume"}, {"parameter", "Speed"}, {"points", json::array({{0, -18}, {1, 0}})}},
                                                                   {{"target", "pitch"}, {"parameter", "Speed"}, {"points", json::array({{0, -5}, {0.5, 0}, {1, 7}})}}})}});
                     play2d(e, 0x7004,
                            json{{"version", 2},
                                 {"spatial", false},
                                 {"parameters", json::array({{{"name", "Speed"}, {"min", 0}, {"max", 1}, {"default", 0}, {"seekSpeed", 2.0}}})},
                                 {"tracks", tracks}},
                            ids);
                 },
                 [](AudioEngine& e, const LegacyIds&, std::vector<InstanceId>& ids, uint32_t block) {
                     if (block == 5) e.setParameter(ids[0], "Speed", 1.0f);
                     if (block == 45) e.stop(ids[0]);
                 }});
    s.push_back({"panner-3d",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     PlayParams p;
                     p.owner = &g_owner;
                     p.positioned = true;
                     p.position = {-2.0f, 0.0f, -1.0f};
                     ids.push_back(e.play(0x7005,
                                          legacyEvent(json{{"version", 2}, {"spatial", true}, {"rolloff", "inverse"}, {"minDistance", 1.0}, {"maxDistance", 20.0},
                                                           {"tracks", json::array({{{"name", "Audio 1"}, {"instruments", json::array({{{"loop", true}, {"sounds", {hexId(id.noise)}}}})}}})}}),
                                          p));
                 },
                 [](AudioEngine& e, const LegacyIds&, std::vector<InstanceId>& ids, uint32_t block) {
                     if (block >= 20 && block < 50) {
                         const float a = static_cast<float>(block - 20) / 30.0f * 3.14159f;
                         e.setPosition(ids[0], {-2.0f * std::cos(a), 0.0f, -1.0f - 2.0f * std::sin(a)}, {0, 0, -1});
                     }
                 }});
    s.push_back({"bus-effects",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     json tracks = json::array();
                     tracks.push_back({{"name", "Hits"},
                                       {"instruments", json::array({{{"start", 0.0}, {"sounds", {hexId(id.click)}}},
                                                                    {{"start", 0.2}, {"sounds", {hexId(id.stereo)}}, {"length", 0.15}, {"fadeOut", 0.05}}})}});
                     play2d(e, 0x7006, json{{"version", 2}, {"spatial", false}, {"bus", "FX"}, {"tracks", tracks}}, ids);
                 },
                 nullptr});
    s.push_back({"random-playlist",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     const json ev{{"version", 2},
                                   {"spatial", false},
                                   {"volumeRandomDb", 6.0},
                                   {"pitchRandomSemitones", 3.0},
                                   {"tracks", json::array({{{"name", "Steps"},
                                                            {"instruments", json::array({{{"length", 0.15},
                                                                                          {"fadeOut", 0.03},
                                                                                          {"playlist", "random"},
                                                                                          {"volumeRandomDb", 3.0},
                                                                                          {"pitchRandomSemitones", 2.0},
                                                                                          {"sounds", {hexId(id.tone), hexId(id.saw), hexId(id.click)}}}})}}})}};
                     play2d(e, 0x7007, ev, ids);
                 },
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids, uint32_t block) {
                     if (block == 18 || block == 36) {
                         const json ev{{"version", 2},
                                       {"spatial", false},
                                       {"volumeRandomDb", 6.0},
                                       {"pitchRandomSemitones", 3.0},
                                       {"tracks", json::array({{{"name", "Steps"},
                                                                {"instruments", json::array({{{"length", 0.15},
                                                                                              {"fadeOut", 0.03},
                                                                                              {"playlist", "random"},
                                                                                              {"volumeRandomDb", 3.0},
                                                                                              {"pitchRandomSemitones", 2.0},
                                                                                              {"sounds", {hexId(id.tone), hexId(id.saw), hexId(id.click)}}}})}}})}};
                         PlayParams p;
                         p.owner = &g_owner;
                         ids.push_back(e.play(0x7007, legacyEvent(ev), p));
                     }
                 }});
    s.push_back({"stream",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     play2d(e, 0x7008,
                            json{{"version", 2}, {"spatial", false}, {"stream", true},
                                 {"tracks", json::array({{{"name", "Music"}, {"instruments", json::array({{{"start", 0.05}, {"sounds", {hexId(id.stereo)}}}})}}})}},
                            ids);
                 },
                 nullptr});
    s.push_back({"start-time",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     json tracks = json::array();
                     tracks.push_back({{"name", "A"},
                                       {"instruments", json::array({{{"start", 0.0}, {"length", 0.6}, {"fadeIn", 0.4}, {"sounds", {hexId(id.saw)}}},
                                                                    {{"start", 0.5}, {"sounds", {hexId(id.click)}}}})}});
                     play2d(e, 0x7009, json{{"version", 2}, {"spatial", false}, {"tracks", tracks}}, ids, 0.3f);
                 },
                 nullptr});
    s.push_back({"snapshot",
                 [=](AudioEngine& e, const LegacyIds& id, std::vector<InstanceId>& ids) {
                     // through the file, as the game plays it
                     PlayParams p;
                     p.owner = &g_owner;
                     ids.push_back(e.play(id.eventFile, p));
                 },
                 [](AudioEngine& e, const LegacyIds&, std::vector<InstanceId>&, uint32_t block) {
                     if (block == 20) e.startSnapshot("Muffle");
                     if (block == 45) e.stopSnapshot("Muffle");
                 }});
    return s;
}

// Makes the temporary project of the scenes; false if it could not be opened.
bool legacyProject(const fs::path& root, AssetDatabase& assets, LegacyIds& ids) {
    std::error_code ec;
    fs::remove_all(root, ec);
    if (!ensureAudioProject(root / "Audio")) return false;
    const fs::path src = root / "Audio" / "Sources";
    const float r = static_cast<float>(kLegacyRate);
    writeWav(src / "tone.wav", kLegacyRate, kLegacyRate, 1, [&](uint32_t i, uint16_t) { return 0.5f * std::sin(6.2831853f * 440.0f * static_cast<float>(i) / r); });
    writeWav(src / "saw.wav", kLegacyRate, kLegacyRate, 1, [&](uint32_t i, uint16_t) {
        const float ph = std::fmod(110.0f * static_cast<float>(i) / r, 1.0f);
        return 0.4f * (2.0f * ph - 1.0f);
    });
    uint32_t state = 12345;
    writeWav(src / "noise.wav", kLegacyRate, kLegacyRate / 2, 1, [&](uint32_t, uint16_t) {
        state = state * 1664525u + 1013904223u;
        return 0.3f * (static_cast<float>(state >> 8) / 8388608.0f - 1.0f);
    });
    writeWav(src / "stereo.wav", kLegacyRate, kLegacyRate, 2, [&](uint32_t i, uint16_t c) {
        return 0.35f * std::sin(6.2831853f * (c ? 330.0f : 262.0f) * static_cast<float>(i) / r);
    });
    writeWav(src / "click.wav", kLegacyRate, kLegacyRate / 20, 1, [&](uint32_t i, uint16_t) {
        return 0.9f * std::exp(-static_cast<float>(i) / 120.0f) * std::sin(6.2831853f * 1800.0f * static_cast<float>(i) / r);
    });
    // a mixer as 0.4 wrote it: a bus with every effect type and a send, a snapshot with a low-pass
    const nlohmann::json mixer = nlohmann::json::parse(R"({
        "version": 3, "masterVolumeDb": 0.0, "limiter": true, "limiterCeilingDb": -0.3,
        "buses": [
            {"name": "SFX", "volumeDb": 0.0},
            {"name": "Verb", "volumeDb": -4.0, "effects": [{"type": "reverb", "decay": 1.2, "damping": 0.4, "mix": 1.0}]},
            {"name": "FX", "volumeDb": -1.0, "sends": [{"bus": "Verb", "levelDb": -6.0}],
             "effects": [
                {"type": "highpass", "frequency": 120.0, "q": 0.707},
                {"type": "peak", "frequency": 1800.0, "q": 1.2, "gainDb": 5.0},
                {"type": "lowShelf", "frequency": 200.0, "q": 0.707, "gainDb": -3.0},
                {"type": "highShelf", "frequency": 6000.0, "q": 0.707, "gainDb": 2.0},
                {"type": "compressor", "thresholdDb": -20.0, "ratio": 4.0, "attack": 0.005, "release": 0.1, "makeupDb": 3.0},
                {"type": "delay", "time": 0.09, "feedback": 0.4, "mix": 0.3},
                {"type": "lowpass", "frequency": 9000.0, "q": 0.707},
                {"type": "limiter", "thresholdDb": -3.0, "release": 0.05}
             ]}
        ],
        "snapshots": [{"name": "Muffle", "fadeIn": 0.05, "fadeOut": 0.1, "buses": [{"bus": "Master", "volumeDb": -3.0, "lowpassHz": 700.0}]}]
    })");
    nlohmann::json mixerFile = mixer;
    if (std::getenv("ME_AUDIO_LEGACY_NOLIMIT")) mixerFile["limiter"] = false;  // looking at a difference: the sum before the limiter
    if (!writeJsonFile(root / "Audio" / "Mixer.json", mixerFile)) return false;
    nlohmann::json project = AudioProjectSettings{}.toJson();
    project["sampleRate"] = kLegacyRate;
    project["frameSize"] = kLegacyBlock;
    if (!writeJsonFile(root / "Audio" / "audio.project.json", project)) return false;
    if (!assets.open(root)) return false;
    auto idOf = [&](const char* name) {
        const AssetInfo* info = assets.findByPath(src / name);
        return info ? info->id : AssetId(0);
    };
    ids.tone = idOf("tone.wav");
    ids.saw = idOf("saw.wav");
    ids.noise = idOf("noise.wav");
    ids.stereo = idOf("stereo.wav");
    ids.click = idOf("click.wav");
    if (!ids.tone || !ids.saw || !ids.noise || !ids.stereo || !ids.click) return false;
    // an event file of format 2, as the editor of 0.4 wrote it
    const nlohmann::json file{{"version", 2},
                              {"spatial", false},
                              {"bus", "SFX"},
                              {"fadeIn", 0.02},
                              {"tracks", nlohmann::json::array({{{"name", "Pad"}, {"instruments", nlohmann::json::array({{{"loop", true}, {"sounds", {hexId(ids.stereo)}}}})}},
                                                                {{"name", "Hat"},
                                                                 {"volumeDb", -4.0},
                                                                 {"instruments", nlohmann::json::array({{{"start", 0.08}, {"sounds", {hexId(ids.noise)}}, {"length", 0.1}, {"fadeOut", 0.08}},
                                                                                                        {{"start", 0.33}, {"sounds", {hexId(ids.noise)}}, {"length", 0.1}, {"fadeOut", 0.08}}})}}})}};
    if (!writeJsonFile(root / "Audio" / "Events" / "Legacy.audioevent", file)) return false;
    assets.refresh();
    const AssetInfo* ev = assets.findByPath(root / "Audio" / "Events" / "Legacy.audioevent");
    if (!ev) return false;
    ids.eventFile = ev->id;
    return true;
}

std::vector<LegacyScene> renderLegacyScenes(const LegacyIds& ids) {
    std::vector<LegacyScene> out;
    AudioEngine& engine = AudioEngine::instance();
    std::vector<float> block(kLegacyBlock * 2);
    for (const LegacyScript& script : legacyScripts()) {
        StartOptions options;
        options.noDevice = true;
        options.loading = Loading::Sync;
        options.seed = 0x5eed;
        if (!engine.start(options)) break;
        engine.setListener(&g_owner, Listener{});
        std::vector<InstanceId> playing;
        script.start(engine, ids, playing);
        LegacyScene scene;
        scene.name = script.name;
        scene.samples.reserve(kLegacyBlock * kLegacyBlocks * 2);
        for (uint32_t b = 0; b < kLegacyBlocks; ++b) {
            if (script.at) script.at(engine, ids, playing, b);
            engine.update();
            // a streamed sound is read by a thread, for a device that plays in real time: give it that time
            if (kThreads && scene.name == "stream") std::this_thread::sleep_for(std::chrono::microseconds(kLegacyBlock * 1000000ull / 48000));
            engine.readFrames(block.data(), kLegacyBlock);
            for (float v : block) scene.samples.push_back(static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)));
        }
        engine.stopOwner(&g_owner, true);
        engine.shutdown();
        out.push_back(std::move(scene));
    }
    return out;
}

fs::path legacyReferenceFile() { return fs::path(ME_AUDIO_TEST_DATA) / "legacy-render.bin"; }
fs::path legacy04File() { return fs::path(ME_AUDIO_TEST_DATA) / "legacy-render-0.4.bin"; }

// How each scene compares with the render of me.audio 0.4: sample by sample, or by loudness outside the blocks a
// defect of 0.4 touched (blocks of kLegacyBlock frames, inclusive).
struct Legacy04Rule {
    const char* scene;
    bool exact;
    int skipFrom = -1, skipTo = -1;
    int skipFrom2 = -1, skipTo2 = -1;
};
const Legacy04Rule kLegacy04Rules[] = {
    {"one-shot", true},
    // 0.4: a fade set before a clip's first sample started late by where the clip began inside its block (the
    // fade-in of the clip at 0.1 s first let 96 frames through unfaded: a click), so did a fade-out; the clip
    // pitched +7 semitones ran at a ratio rounded to 1/1000
    {"timeline", false, 9, 13, 51, 56},
    {"loop-region", true},
    // gains ramp over a block instead of stepping; pitch ratios are no longer rounded to 1/1000
    {"automation", false},
    {"panner-3d", true},
    // the fade-out of the clip at 0.2 s started late (as in "timeline"); the delay and the reverb carry it on
    {"bus-effects", false, 28, 59},
    // pitch ratios are no longer rounded to 1/1000
    {"random-playlist", false},
    {"stream", true},
    // 0.4 hard-clipped an instance's mix at full scale once its event fade had run (the sound group's fader
    // clips); now the bus limiter alone limits it
    {"start-time", false, 18, 30},
    // the fade-out of a clip that began inside a block started late (as in "timeline")
    {"snapshot", false},
};

// The largest difference, in dB, of the RMS level of blocks louder than -50 dBFS, outside the skipped blocks.
float worstBlockLevelDifference(const LegacyScene& a, const LegacyScene& b, const Legacy04Rule& rule, int* worstBlock) {
    float worst = 0.0f;
    *worstBlock = -1;
    for (int k = 0; k < static_cast<int>(kLegacyBlocks); ++k) {
        if ((k >= rule.skipFrom && k <= rule.skipTo) || (k >= rule.skipFrom2 && k <= rule.skipTo2)) continue;
        double ea = 0.0, eb = 0.0;
        for (uint32_t i = 0; i < kLegacyBlock * 2; ++i) {
            const size_t at = static_cast<size_t>(k) * kLegacyBlock * 2 + i;
            ea += static_cast<double>(a.samples[at]) * a.samples[at];
            eb += static_cast<double>(b.samples[at]) * b.samples[at];
        }
        const double n = kLegacyBlock * 2.0 * 32768.0 * 32768.0;
        const double ra = std::sqrt(ea / n), rb = std::sqrt(eb / n);
        if (std::max(ra, rb) < 0.00316) continue;  // -50 dBFS
        const float d = static_cast<float>(std::fabs(20.0 * std::log10(std::max(ra, 1e-9) / std::max(rb, 1e-9))));
        if (d > worst) {
            worst = d;
            *worstBlock = k;
        }
    }
    return worst;
}

// The largest difference of two scenes sample by sample, in 16-bit steps, and where.
int worstSampleDifference(const LegacyScene& a, const LegacyScene& b, size_t* at) {
    int worst = 0;
    *at = 0;
    for (size_t k = 0; k < std::min(a.samples.size(), b.samples.size()); ++k) {
        const int d = std::abs(static_cast<int>(a.samples[k]) - static_cast<int>(b.samples[k]));
        if (d > worst) {
            worst = d;
            *at = k;
        }
    }
    return worst;
}

bool writeLegacyReference(const std::vector<LegacyScene>& scenes, const fs::path& file) {
    std::ofstream out(file, std::ios::binary);
    if (!out) return false;
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    u32(kLegacyMagic);
    u32(static_cast<uint32_t>(scenes.size()));
    u32(kLegacyBlock * kLegacyBlocks);
    for (const LegacyScene& s : scenes) {
        u32(static_cast<uint32_t>(s.name.size()));
        out.write(s.name.data(), static_cast<std::streamsize>(s.name.size()));
        out.write(reinterpret_cast<const char*>(s.samples.data()), static_cast<std::streamsize>(s.samples.size() * 2));
    }
    return static_cast<bool>(out);
}

bool readLegacyReference(const fs::path& file, std::vector<LegacyScene>& scenes) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    auto u32 = [&]() {
        uint32_t v = 0;
        in.read(reinterpret_cast<char*>(&v), 4);
        return v;
    };
    if (u32() != kLegacyMagic) return false;
    const uint32_t count = u32(), frames = u32();
    if (frames != kLegacyBlock * kLegacyBlocks || count > 1000) return false;
    for (uint32_t i = 0; i < count && in; ++i) {
        LegacyScene s;
        s.name.resize(u32());
        in.read(s.name.data(), static_cast<std::streamsize>(s.name.size()));
        s.samples.resize(static_cast<size_t>(frames) * 2);
        in.read(reinterpret_cast<char*>(s.samples.data()), static_cast<std::streamsize>(s.samples.size() * 2));
        scenes.push_back(std::move(s));
    }
    return static_cast<bool>(in);
}

// `write`: renders the reference instead of comparing with it.
void testLegacyRender(bool write) {
    const fs::path root = fs::temp_directory_path() / "me_audio_legacy_render";
    AssetDatabase assets;
    LegacyIds ids;
    AssetDatabase* previous = activeAssets();
    const bool ok = legacyProject(root, assets, ids);
    CHECK(ok);
    if (!ok) return;
    setActiveAssets(&assets);
    const std::vector<LegacyScene> now = renderLegacyScenes(ids);
    setActiveAssets(previous);
    assets.close();
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(now.size() == legacyScripts().size());
    for (const LegacyScene& s : now) {  // every scene makes sound: a reference of silence would prove nothing
        int peak = 0;
        for (int16_t v : s.samples) peak = std::max(peak, std::abs(static_cast<int>(v)));
        CHECK(peak > 1000);
        if (peak <= 1000) std::printf("  legacy render: scene '%s' is silent (peak %d)\n", s.name.c_str(), peak);
    }
    if (write) {
        const bool written = writeLegacyReference(now, legacyReferenceFile());
        CHECK(written);
        std::printf("legacy render: wrote %zu scenes to %s\n", now.size(), legacyReferenceFile().string().c_str());
        return;
    }
    if (const char* dump = std::getenv("ME_AUDIO_LEGACY_DUMP")) writeLegacyReference(now, dump);  // for looking at a difference
    std::vector<LegacyScene> reference;
    const bool read = readLegacyReference(legacyReferenceFile(), reference);
    CHECK(read);
    if (!read) {
        std::printf("  legacy render: cannot read %s\n", legacyReferenceFile().string().c_str());
        return;
    }
    CHECK(reference.size() == now.size());
    for (size_t i = 0; i < std::min(reference.size(), now.size()); ++i) {
        const LegacyScene& a = reference[i];
        const LegacyScene& b = now[i];
        CHECK(a.name == b.name && a.samples.size() == b.samples.size());
        size_t at = 0;
        const int worst = worstSampleDifference(a, b, &at);
        CHECK(worst <= kLegacyTolerance);
        if (worst > kLegacyTolerance)
            std::printf("  legacy render: scene '%s' differs by %d steps at frame %zu (channel %zu)\n", b.name.c_str(), worst, at / 2, at % 2);
    }
    // against me.audio 0.4
    std::vector<LegacyScene> old;
    const bool readOld = readLegacyReference(legacy04File(), old);
    CHECK(readOld && old.size() == now.size());
    for (size_t i = 0; i < std::min(old.size(), now.size()); ++i) {
        const Legacy04Rule* rule = nullptr;
        for (const Legacy04Rule& r : kLegacy04Rules)
            if (now[i].name == r.scene) rule = &r;
        CHECK(rule != nullptr && old[i].name == now[i].name);
        if (!rule) continue;
        if (rule->exact) {
            size_t at = 0;
            const int worst = worstSampleDifference(old[i], now[i], &at);
            CHECK(worst <= kLegacyTolerance);
            if (worst > kLegacyTolerance)
                std::printf("  legacy render: scene '%s' differs from 0.4 by %d steps at frame %zu\n", now[i].name.c_str(), worst, at / 2);
        } else {
            int block = -1;
            const float db = worstBlockLevelDifference(old[i], now[i], *rule, &block);
            CHECK(db <= 0.5f);
            if (db > 0.5f) std::printf("  legacy render: scene '%s' is %.2f dB off 0.4 in block %d\n", now[i].name.c_str(), db, block);
        }
    }
}
