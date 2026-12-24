// Sound graphs (me/audio/SoundGraph.h): the file, the order and the loops of nodes, what the nodes compute, the
// presets, a graph as a sound of an event, as an instrument, and in a build.

SoundGraphDesc graphOf(const char* text) { return SoundGraphDesc::fromJson(nlohmann::json::parse(text)); }

void testSoundGraphs() {
    std::vector<SoundGraphIssue> issues;
    auto render = [&](const char* text) {
        issues.clear();
        return renderSoundGraph(graphOf(text), 48000, nullptr, &issues);
    };
    // ---- a tone is the tone it says, as long as it says, as loud as it says
    {
        const auto s = render(R"({"length": 0.5, "nodes": [{"id": "o", "type": "osc", "params": {"freq": 330}}, {"id": "out", "type": "output", "in": {"in": "o"}}]})");
        CHECK(s && issues.empty() && s->frames == 24000 && s->channels == 1);
        const SoundAnalysis a = analyzeSound(*s);
        CHECK(near(a.pitch, 330.0f, 1.0f) && near(a.peakDb, -1.0f, 0.1f) && a.noisiness < 0.05f && near(a.rmsDb, -4.0f, 0.2f));
        CHECK(near(a.centroid, 330.0f, 15.0f) && a.width == 0.0f);
        const auto n = render(R"({"length": 0.5, "channels": 2, "nodes": [{"id": "n", "type": "noise", "params": {"stereo": true}}, {"id": "out", "type": "output", "in": {"in": "n"}}]})");
        const SoundAnalysis b = analyzeSound(*n);
        CHECK(b.noisiness > 0.7f && b.pitch == 0.0f && b.width > 0.4f && b.centroid > 6000.0f);
    }
    // ---- the file: read back the same, choices by name, unknown parts named as issues, links healed
    {
        for (const SoundGraphPreset& p : soundGraphPresets()) {
            const SoundGraphDesc d = graphOf(p.json);
            const nlohmann::json once = d.toJson();
            CHECK(SoundGraphDesc::fromJson(once).toJson() == once);
        }
        CHECK(graphOf(R"({"nodes": [{"type": "osc", "params": {"shape": "Saw"}}]})").nodes[0].param("shape", 0) == 2.0f);
        CHECK(graphOf(R"({"nodes": [{"type": "osc", "params": {"shape": "Saw"}}]})").toJson()["nodes"][0]["params"]["shape"] == "Saw");
        render(R"({"nodes": [{"id": "a", "type": "nothing"}, {"id": "f", "type": "formula", "formula": "sin("}, {"id": "o", "type": "osc", "params": {"fre": 3}},
                             {"id": "out", "type": "output", "in": {"in": ["f", "o", "gone"]}}]})");
        auto about = [&](const char* node) { return std::count_if(issues.begin(), issues.end(), [&](const SoundGraphIssue& i) { return i.node == node; }); };
        CHECK(about("a") == 1 && about("f") == 1 && about("o") == 1 && about("out") == 1);
        CHECK(render(R"({"nodes": [{"id": "o", "type": "osc"}]})") == nullptr && !issues.empty());
        SoundGraphDesc d = SoundGraphDesc::starter();
        CHECK(!d.link("output", "osc1", "pm") && !d.link("multiply1", "osc1", "pm") && d.link("env1", "osc1", "pitch") && !d.link("env1", "osc1", "shape"));
        d.remove("env1");
        CHECK(!d.find("osc1")->links("pitch") && d.find("multiply1")->links("a") && !d.find("multiply1")->links("b"));
    }
    // ---- values: math between nodes, a formula, a parameter wired (its value replaced), a gain on a link
    {
        auto levelOf = [&](const char* nodes) {
            const std::string text = std::string(R"({"length": 0.1, "normalize": false, "fadeOut": 0, "oversample": 1, "nodes": [)") + nodes + "]}";
            const auto s = render(text.c_str());
            for (const SoundGraphIssue& i : issues) std::printf("issue %s: %s\n", i.node.c_str(), i.text.c_str());
            return s ? s->samples[s->samples.size() / 2] : -1.0f;
        };
        CHECK(near(levelOf(R"({"id":"a","type":"value","params":{"value":0.5}},{"id":"b","type":"value","params":{"value":0.25}},{"id":"m","type":"math","in":{"a":"a","b":"b"}},{"id":"out","type":"output","in":{"in":"m"}})"), 0.25f));
        CHECK(near(levelOf(R"({"id":"a","type":"value","params":{"value":0.5}},{"id":"f","type":"formula","formula":"a * 2 - pow(2, -1) + 0 * b","in":{"a":"a"}},{"id":"out","type":"output","in":{"in":"f"}})"), 0.5f));
        CHECK(near(levelOf(R"({"id":"a","type":"value","params":{"value":0.5}},{"id":"g","type":"value","params":{"value":9},"in":{"value":[{"from":"a","gain":0.5}]}},{"id":"out","type":"output","in":{"in":["g","a"]}})"), 0.75f));
        // a loop through a delay node runs, one without is cut and named
        levelOf(R"({"id":"a","type":"value","params":{"value":0.1}},{"id":"s","type":"add","in":{"a":"a","b":{"from":"d","gain":0.5}}},{"id":"d","type":"delay","params":{"time":0.002,"feedback":0,"damp":0},"in":{"in":"s"}},{"id":"out","type":"output","in":{"in":"s"}})");
        CHECK(issues.empty());
        const auto echo = render(R"({"length": 0.1, "normalize": false, "fadeOut": 0, "oversample": 1, "nodes": [{"id":"a","type":"value","params":{"value":0.1}},{"id":"s","type":"add","in":{"a":"a","b":{"from":"d","gain":0.5}}},
            {"id":"d","type":"delay","params":{"time":0.002,"feedback":0,"damp":0},"in":{"in":"s"}},{"id":"out","type":"output","in":{"in":"s"}}]})");
        CHECK(near(echo->samples[50], 0.1f) && near(echo->samples[150], 0.15f) && near(echo->samples[4000], 0.2f));  // 0.1 + 0.05 + 0.025 ...
        render(R"({"length": 0.1, "nodes": [{"id":"s","type":"add","in":{"a":"g"}},{"id":"g","type":"gain","in":{"in":"s"}},{"id":"out","type":"output","in":{"in":"s"}}]})");
        CHECK(issues.size() == 1);
    }
    // ---- another seed: another noise, the same sound; the same seed: the same samples
    {
        SoundGraphDesc d = graphOf(R"({"length": 0.2, "nodes": [{"id": "n", "type": "noise"}, {"id": "out", "type": "output", "in": {"in": "n"}}]})");
        const auto a = renderSoundGraph(d, 48000), b = renderSoundGraph(d, 48000);
        d.seed = 2;
        CHECK(a->samples == b->samples && renderSoundGraph(d, 48000)->samples != a->samples);
    }
    // ---- an envelope goes to its release when the key is let go; a length of 0 ends when it is silent
    {
        const auto s = render(R"({"length": 0, "hold": 0.3, "nodes": [{"id": "o", "type": "osc"}, {"id": "e", "type": "env", "params": {"attack": 0.01, "decay": 0.1, "sustain": 1, "release": 0.1}},
            {"id": "m", "type": "multiply", "in": {"a": "o", "b": "e"}}, {"id": "out", "type": "output", "in": {"in": "m"}}]})");
        const float seconds = static_cast<float>(s->frames) / 48000.0f;
        CHECK(seconds > 0.33f && seconds < 0.7f && analyzeSound(*s).envelopeDb[4] > -6.0f);
    }
    // ---- every preset: no issues, heard, no broken samples; loops without a step at the seam
    {
        const auto before = std::chrono::steady_clock::now();
        for (const SoundGraphPreset& p : soundGraphPresets()) {
            const SoundGraphDesc d = graphOf(p.json);
            const auto s = render(p.json);
            const SoundAnalysis a = s ? analyzeSound(*s) : SoundAnalysis{};
            bool good = s && issues.empty() && a.rmsDb > -40.0f && near(a.peakDb, -1.0f, 0.1f);
            if (good) good = std::all_of(s->samples.begin(), s->samples.end(), [](float v) { return std::isfinite(v); });
            if (good && d.length > 0.0f) good = near(a.seconds, d.length, 0.01f);
            // (the step over the seam against the steps inside)
            if (good && d.loop) {
                float inside = 0.0f;
                for (size_t i = s->channels; i < s->samples.size(); ++i) inside = std::max(inside, std::fabs(s->samples[i] - s->samples[i - s->channels]));
                good = a.loopSeam <= inside * 1.01f;
            }
            std::printf("  %-20s %5.2f s  peak %5.1f  rms %6.1f  pitch %6.0f  bright %6.0f  noise %.2f  decay %.2f\n", p.name, a.seconds, a.peakDb, a.rmsDb, a.pitch, a.centroid, a.noisiness, a.decay20);
            for (const SoundGraphIssue& i : issues) std::printf("    %s: %s\n", i.node.c_str(), i.text.c_str());
            CHECK(good);
        }
        std::printf("  presets rendered in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count());
    }
    // ---- every node type runs with nothing wired and nothing set, and describes itself
    for (const SoundNodeInfo& n : soundNodeTypes()) {
        if (std::string_view(n.type) == "output") continue;
        SoundGraphDesc d;
        d.length = 0.05f;
        d.channels = 2;
        const std::string id = d.add(n.type).id, out = d.add("output").id;
        CHECK(d.link(id, out, "in"));
        CHECK(renderSoundGraph(d, 44100) != nullptr);
        CHECK(n.description && *n.description);
    }
    // ---- a project: a graph is a sound of an event, a recording inside another graph, an instrument, a file of a build
    ClipProject p;
    const bool ok = clipProject(p);
    CHECK(ok);
    if (!ok) return;
    SoundGraphDesc tone = graphOf(R"({"length": 0.5, "nodes": [{"id": "o", "type": "osc", "params": {"freq": 440}}, {"id": "out", "type": "output", "in": {"in": "o"}}]})");
    const fs::path sources = p.root / "Audio" / "Sources";
    CHECK(writeSoundGraph(sources / "tone.soundgraph", tone) && writeSoundGraph(sources / "key.soundgraph", tone));
    p.assets.refresh();
    const AssetId toneId = p.assets.ensure(sources / "tone.soundgraph"), keyId = p.assets.ensure(sources / "key.soundgraph");
    CHECK(p.assets.find(toneId)->type == AssetType::Audio);
    SoundGraphDesc again = graphOf(R"({"length": 0.4, "nodes": [{"id": "s", "type": "sample", "params": {"speed": 2}}, {"id": "out", "type": "output", "in": {"in": "s"}}]})");
    again.nodes[0].sound = toneId;
    CHECK(writeSoundGraph(sources / "again.soundgraph", again));
    const AssetId againId = p.assets.ensure(sources / "again.soundgraph");
    AssetDatabase* previous = activeAssets();
    setActiveAssets(&p.assets);
    auto pitchOf = [&](const AudioEventDesc& d) {
        RenderResult r;
        RenderOptions o;
        CHECK(renderEvent(d, o, r));
        SoundData s;
        s.samples = r.samples, s.channels = 2, s.sampleRate = r.sampleRate, s.frames = r.samples.size() / 2;
        return analyzeSound(s).pitch;
    };
    AudioEventDesc event;
    event.spatial = false;
    AudioTrack& track = event.tracks.emplace_back();
    track.clips.emplace_back().sounds.push_back({againId, 1.0f});
    CHECK(near(pitchOf(event), 880.0f, 3.0f));
    SoundFileInfo info;
    CHECK(readSoundFileInfo(sources / "tone.soundgraph", info) && info.frames == 24000 && info.channels == 1);
    AudioEventDesc played;
    played.spatial = false;
    AudioTrack& keys = played.tracks.emplace_back();
    keys.instrument.plugin = "me.soundgraph";
    keys.instrument.state = {{"graph", AssetDatabase::idToString(keyId)}};
    played.patterns = {AudioPattern{"p1", "", 4.0f, {PatternNote{81, 0.0f, 1.0f, 100}}}};
    AudioClip notes;
    notes.length = 1.0f;
    notes.pattern = "p1";
    keys.clips.push_back(notes);
    played.assignIds();
    CHECK(near(pitchOf(played), 880.0f, 3.0f));  // an octave above the graph's key
    // the build: graphs of clips are sounds under their ids, the instrument's stays a graph
    CHECK(writeAudioEvent(p.root / "Audio" / "Events" / "a.audioevent", event) && writeAudioEvent(p.root / "Audio" / "Events" / "b.audioevent", played));
    p.assets.refresh();
    const fs::path built = p.root / "Build" / "Audio";
    AudioBuildReport report;
    CHECK(buildAudioFolder(p.root / "Audio", built, true, report) && report.rendered == 2);
    CHECK(fs::exists(built / "Sources" / "again.soundgraph.wav") && fs::exists(built / "Sources" / "again.soundgraph.wav.meta") && fs::exists(built / "Sources" / "key.soundgraph") &&
          !fs::exists(built / "Sources" / "again.soundgraph") && !fs::exists(built / "Sources" / "again.soundgraph.meta"));
    const auto shipped = decodeSoundFile(built / "Sources" / "again.soundgraph.wav", 48000);
    CHECK(shipped && near(analyzeSound(*shipped).pitch, 880.0f, 3.0f));
    setActiveAssets(previous);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}
