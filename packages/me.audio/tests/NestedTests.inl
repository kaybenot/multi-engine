// Nested events (AudioClip::event): a clip that plays another .audioevent as an instance of its own. Included by
// AudioTests.cpp (inside its anonymous namespace, after testTimeline's helpers).

// Writes an event under Audio/Events and returns its id.
AssetId writeEventAsset(AssetDatabase& assets, const fs::path& root, const char* name, const AudioEventDesc& d) {
    const fs::path file = root / "Audio" / "Events" / (std::string(name) + ".audioevent");
    CHECK(writeAudioEvent(file, d));
    assets.refresh();
    const AssetInfo* info = assets.findByPath(file);
    CHECK(info != nullptr);
    return info ? info->id : 0;
}

void testNested(AssetDatabase& assets, const fs::path& root, AssetId toneId, AssetId shortId) {
    AudioEngine& engine = AudioEngine::instance();
    PlayParams p;
    p.owner = &g_owner;

    // the nested event: 0.3 s of the tone, as loud as its parameter "Level" says (0: silent, 1: full)
    AudioEventDesc child = *timelineEvent();
    child.tracks[0].clips.push_back(instrument(shortId, 0.0f, 0.3f));
    child.parameters.push_back({"Level", 0.0f, 1.0f, 1.0f, 0.0f});
    child.tracks[0].automation.push_back({AutomationTarget::Volume, "Level", Curve::lines({{0.0f, -80.0f}, {1.0f, 0.0f}})});
    const AssetId childId = writeEventAsset(assets, root, "NestedChild", child);
    // a looping one
    AudioEventDesc loopChild = *timelineEvent();
    AudioClip loopClip = instrument(toneId, 0.0f, 0.0f);
    loopClip.loop = true;
    loopChild.tracks[0].clips.push_back(loopClip);
    const AssetId loopId = writeEventAsset(assets, root, "NestedLoop", loopChild);
    // an event that nests itself
    AudioEventDesc self = *timelineEvent();
    AudioClip selfClip;
    selfClip.start = 0.0f;
    self.tracks[0].clips.push_back(selfClip);
    const AssetId selfId = writeEventAsset(assets, root, "NestedSelf", self);
    {
        AudioEventDesc fixed = self;
        fixed.tracks[0].clips[0].event = selfId;
        writeEventAsset(assets, root, "NestedSelf", fixed);
    }

    // the file keeps the nested event; nestedEvents() lists it once
    {
        AudioEventDesc d = *timelineEvent();
        AudioClip a, b;
        a.event = childId;
        b.event = childId;
        b.start = 1.0f;
        d.tracks[0].clips = {a, b};
        const AudioEventDesc back = AudioEventDesc::fromJson(d.toJson());
        CHECK(back.tracks[0].clips[0].event == childId && back.nestedEvents().size() == 1 && back.allSounds().empty());
    }

    // a parent whose only clip (at 0.5 s) nests the child: silence, the child's 0.3 s, silence; then over
    {
        auto d = timelineEvent();
        d->parameters.push_back({"Level", 0.0f, 1.0f, 1.0f, 0.0f});
        AudioClip nested;
        nested.start = 0.5f;
        nested.event = childId;
        d->tracks[0].clips.push_back(nested);
        const InstanceId id = engine.play(0x5101, d, p);
        CHECK(id != 0);
        const auto e = run(1.2f);
        const double loud = energyAt(e, 0.55f, 0.75f);
        std::printf("  nested event: before %.6f, nested %.1f, after %.6f\n", energyAt(e, 0.0f, 0.45f), loud, energyAt(e, 0.9f, 1.2f));
        CHECK(loud > 1.0);
        CHECK(energyAt(e, 0.0f, 0.45f) < loud * 1e-4);
        CHECK(energyAt(e, 0.9f, 1.2f) < loud * 1e-4);
        CHECK(!engine.playing(id));  // the parent lived as long as its child
        CHECK(engine.stats().instances == 0);

        // the parent's parameter of the same name reaches the child: Level 0 = silent
        PlayParams quiet = p;
        quiet.parameters = {{"Level", 0.0f}};
        engine.play(0x5102, d, quiet);
        const auto q = run(1.0f);
        CHECK(energyAt(q, 0.55f, 0.75f) < loud * 1e-3);
        // the parent's volume too
        PlayParams half = p;
        half.volume = 0.5f;
        engine.play(0x5103, d, half);
        const auto h = run(1.0f);
        const double ratio = energyAt(h, 0.55f, 0.75f) / loud;
        CHECK(ratio > 0.2 && ratio < 0.3);  // 0.5 in amplitude = 0.25 in energy
    }

    // the clip's length ends a looping nested event; the clip's offset starts it later in its timeline
    {
        auto d = timelineEvent();
        AudioClip nested;
        nested.start = 0.0f;
        nested.length = 0.4f;
        nested.event = loopId;
        d->tracks[0].clips.push_back(nested);
        const InstanceId id = engine.play(0x5104, d, p);
        const auto e = run(1.0f);
        const double loud = energyAt(e, 0.05f, 0.3f);
        CHECK(loud > 1.0);
        CHECK(energyAt(e, 0.5f, 1.0f) < loud * 1e-4);
        CHECK(!engine.playing(id) && engine.stats().instances == 0);
    }

    // stopping the parent stops what it nests (a loop that would play forever)
    {
        auto d = timelineEvent();
        AudioClip nested;
        nested.event = loopId;
        d->tracks[0].clips.push_back(nested);
        const InstanceId id = engine.play(0x5105, d, p);
        const auto e = run(0.3f);
        CHECK(energyAt(e, 0.05f, 0.3f) > 1.0 && engine.stats().instances == 2);
        engine.stop(id, true);
        const auto after = run(0.2f);
        CHECK(energyAt(after, 0.05f, 0.2f) < 1e-6 && engine.stats().instances == 0);
        // with its fade-out: the child fades with it
        d->fadeOut = 0.1f;
        const InstanceId faded = engine.play(0x5106, d, p);
        run(0.2f);
        engine.stop(faded);
        const auto tail = run(0.4f);
        CHECK(energyAt(tail, 0.25f, 0.4f) < 1e-6 && engine.stats().instances == 0);
        // released: a looping child ends its round like a looping clip would (the tone is 2 s)
        const InstanceId released = engine.play(0x5107, d, p);
        run(0.2f);
        engine.release(released);
        run(2.0f);
        CHECK(!engine.playing(released) && engine.stats().instances == 0);
    }

    // an event that nests itself plays nothing more than once, and nothing hangs
    {
        const InstanceId id = engine.play(selfId, p);
        run(0.3f);
        CHECK(!engine.playing(id) && engine.stats().instances == 0);
    }

    // preloading an event preloads what it nests
    {
        AudioEventDesc d = *timelineEvent();
        AudioClip nested;
        nested.event = childId;
        d.tracks[0].clips.push_back(nested);
        const AssetId parentId = writeEventAsset(assets, root, "NestedParent", d);
        engine.preload(parentId);
        for (int i = 0; i < 100 && !engine.loaded(parentId); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(engine.loaded(parentId) && engine.loaded(childId));
        engine.unload(parentId);
    }
}

// Sound banks (me/audio/SoundBanks.h): what each map plays, its own sounds split off, loading a map's bank.
void testSoundBanks(AssetDatabase& assets, const fs::path& root, AssetId toneId, AssetId shortId, AssetId highId) {
    // ---- computed: map A plays its event (the tone, nesting the shared event) and its baked acoustics; map B
    // plays its own event (the high tone) and the shared one (the short tone)
    auto eventOf = [](std::vector<AssetId> sounds, AssetId nested) {
        auto d = timelineEvent();
        for (AssetId s : sounds) d->tracks[0].clips.push_back(instrument(s, 0.0f, 0.2f));
        if (nested) {
            AudioClip c;
            c.event = nested;
            d->tracks[0].clips.push_back(c);
        }
        return std::shared_ptr<const AudioEventDesc>(d);
    };
    const AssetId eA = 0xA1, eB = 0xB1, eShared = 0x51, fileA = 0xF1;
    const std::map<AssetId, std::shared_ptr<const AudioEventDesc>> events{
        {eA, eventOf({toneId}, eShared)}, {eB, eventOf({highId}, 0)}, {eShared, eventOf({shortId}, eA)}};  // (a cycle)
    auto read = [&](AssetId id) -> std::shared_ptr<const AudioEventDesc> {
        auto it = events.find(id);
        return it == events.end() ? nullptr : it->second;
    };
    std::map<std::string, std::vector<AssetId>> exclusive;
    const SoundBanks banks = computeSoundBanks({{"Forest/A", {eA, fileA}}, {"B", {eB, eShared, eB}}}, read, &exclusive);
    CHECK(banks.banks.size() == 2);
    const SoundBank* a = banks.find("Forest/A");
    const SoundBank* b = banks.find("B");
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(a->events.size() == 2 && a->sounds.size() == 2 && a->files == std::vector<AssetId>{fileA});
    CHECK(b->events.size() == 3 && b->sounds.size() == 3);  // eB, the shared event and the A event it nests
    // the shared sounds (tone and short: both maps reach them through the shared event) stay: A keeps its file
    CHECK(exclusive["Forest/A"] == std::vector<AssetId>{fileA} && exclusive["B"] == std::vector<AssetId>{highId});
    CHECK(a->pack == "Audio.Forest_A.mepak" && b->pack == "Audio.B.mepak");
    const SoundBanks back = SoundBanks::fromJson(banks.toJson());
    CHECK(back.banks.size() == 2 && back.find("B") && back.find("B")->sounds == b->sounds && back.find("Forest/A")->files == a->files);
    CHECK(SoundBanks::fromJson(nlohmann::json()).banks.empty());

    // ---- loaded: a bank of the build's Audio/Banks.json preloads its events
    AudioEngine& engine = AudioEngine::instance();
    AudioEventDesc one = *timelineEvent();
    one.tracks[0].clips.push_back(instrument(highId, 0.0f, 0.2f));
    const AssetId bankEvent = writeEventAsset(assets, root, "BankEvent", one);
    SoundBanks file;
    file.banks.push_back({"Forest", {bankEvent}, {highId}, {}, ""});
    CHECK(writeJsonFile(root / "Audio" / kSoundBanksFile, file.toJson()));
    engine.reloadProject();
    CHECK(!engine.loadBank("Nowhere"));
    CHECK(engine.loadBank("Forest") && engine.loadBank("Forest"));  // two clients in the same map
    for (int i = 0; i < 100 && !engine.bankLoaded("Forest"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(engine.bankLoaded("Forest") && engine.loaded(bankEvent));
    CHECK(engine.loadedBanks() == std::vector<std::string>{"Forest"});
    engine.unloadBank("Forest");
    CHECK(engine.loadedBanks().size() == 1);  // one client is still there
    engine.unloadBank("Forest");
    CHECK(engine.loadedBanks().empty() && !engine.bankLoaded("Forest"));
    std::error_code ec;
    fs::remove(root / "Audio" / kSoundBanksFile, ec);
    engine.reloadProject();
}
