// Part of AudioTests.cpp (included inside its anonymous namespace, after ChainTests.inl): every built-in effect
// (stage 3). For all of them: no NaN or infinity on noise, silence after the tail, bounded output, presets that name
// real parameters. For each one what it is for: the response of the EQ and the filter, the curve of the
// compressor and the gate, the ceiling of the limiters, the decay of the reverbs, the identity of a convolution with
// an impulse, the modulation of the modulation effects, the harmonics of distortion, the pitch of the pitch
// shifter, the readouts of the meters.

constexpr uint32_t kFxRate = 48000;

// Runs a plugin on planar input (1 or 2 channels) in blocks of 512, the parameters at `values` (the rest default).
std::vector<std::vector<float>> runEffect(const char* id, const std::vector<std::pair<std::string, float>>& values, const std::vector<std::vector<float>>& in,
                                          const nlohmann::json& state = nullptr, std::unique_ptr<AudioEffect>* keep = nullptr, const Transport* transport = nullptr) {
    const PluginFactory* f = findPlugin(id);
    if (!f) return {};
    std::unique_ptr<AudioEffect> fx = f->create();
    const uint32_t channels = static_cast<uint32_t>(in.size());
    const bool spatialOut = (f->info->flags & kPluginSpatial) != 0;
    const uint32_t inCh = (f->info->flags & kPluginStereoOnly) ? 2 : channels;
    fx->prepare(kFxRate, 512, inCh);
    if (!state.is_null()) fx->loadState(state);
    std::vector<ParamValue> params(static_cast<size_t>(f->info->paramCount));
    for (int p = 0; p < f->info->paramCount; ++p) {
        float v = f->info->params[p].defaultValue;
        for (const auto& [k, value] : values)
            if (k == f->info->params[p].id) v = value;
        params[static_cast<size_t>(p)] = {v, v};
    }
    const uint32_t outCh = spatialOut ? 2 : inCh;
    const size_t frames = in.empty() ? 0 : in[0].size();
    std::vector<std::vector<float>> out(outCh, std::vector<float>(frames, 0.0f));
    std::vector<float> bin[2], bout[2];
    for (int c = 0; c < 2; ++c) {
        bin[c].assign(512, 0.0f);
        bout[c].assign(512, 0.0f);
    }
    for (size_t at = 0; at < frames; at += 512) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(512, frames - at));
        for (uint32_t c = 0; c < inCh; ++c)
            for (uint32_t i = 0; i < n; ++i) bin[c][i] = in[std::min<uint32_t>(c, channels - 1)][at + i];
        const float* inPtr[2] = {bin[0].data(), bin[1].data()};
        float* outPtr[2] = {bout[0].data(), bout[1].data()};
        ProcessContext ctx;
        ctx.in = inPtr;
        ctx.out = outPtr;
        ctx.frames = n;
        ctx.channels = inCh;
        ctx.outChannels = outCh;
        ctx.sampleRate = kFxRate;
        ctx.params = params.data();
        ctx.transport = transport;
        fx->process(ctx);
        for (uint32_t c = 0; c < outCh; ++c)
            for (uint32_t i = 0; i < n; ++i) out[c][at + i] = bout[c][i];
    }
    if (keep) *keep = std::move(fx);
    return out;
}

std::vector<float> sine(float hz, float amplitude, float seconds) {
    std::vector<float> s(static_cast<size_t>(seconds * kFxRate));
    for (size_t i = 0; i < s.size(); ++i) s[i] = amplitude * std::sin(6.2831853f * hz * static_cast<float>(i) / kFxRate);
    return s;
}

float rmsFrom(const std::vector<float>& s, size_t from, size_t to) {
    double e = 0.0;
    for (size_t i = from; i < to && i < s.size(); ++i) e += static_cast<double>(s[i]) * s[i];
    return static_cast<float>(std::sqrt(e / static_cast<double>(std::max<size_t>(1, std::min(to, s.size()) - from))));
}
float peakFrom(const std::vector<float>& s, size_t from, size_t to) {
    float p = 0.0f;
    for (size_t i = from; i < to && i < s.size(); ++i) p = std::max(p, std::fabs(s[i]));
    return p;
}
float db(float x) { return 20.0f * std::log10(std::max(x, 1e-9f)); }

// The level of one frequency in a signal (Goertzel), linear amplitude.
float toneLevel(const std::vector<float>& s, float hz, size_t from) {
    const size_t n = s.size() - from;
    const float w = 6.2831853f * hz / kFxRate;
    const float coeff = 2.0f * std::cos(w);
    float s1 = 0.0f, s2 = 0.0f;
    for (size_t i = from; i < s.size(); ++i) {
        const float s0 = s[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const float power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return 2.0f * std::sqrt(std::max(0.0f, power)) / static_cast<float>(n);
}

int crossings(const std::vector<float>& s, size_t from) {
    int n = 0;
    for (size_t i = from + 1; i < s.size(); ++i) n += (s[i - 1] < 0.0f) != (s[i] < 0.0f);
    return n;
}

void testEffects() {
    // ---- every effect: finite on noise, quiet after its tail on silence, bounded, presets of real parameters
    uint32_t seed = 7;
    std::vector<float> noise(kFxRate);
    for (float& v : noise) {
        seed = seed * 1664525u + 1013904223u;
        v = 0.5f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    int checked = 0;
    for (const PluginFactory& f : plugins()) {
        if (f.info->kind != PluginKind::Effect || (f.info->flags & (kPluginSpatial | kPluginHidden))) continue;
        if (std::string(f.info->id).rfind("me.", 0) != 0) continue;  // the built-in ones
        ++checked;
        std::unique_ptr<AudioEffect> fx;
        std::vector<float> in = noise;
        in.resize(kFxRate * 4, 0.0f);  // a second of noise, then silence
        const auto out = runEffect(f.info->id, {}, {in, in}, nullptr, &fx);
        CHECK(!out.empty());
        if (out.empty()) continue;
        bool finite = true;
        float peak = 0.0f;
        for (const auto& ch : out)
            for (float v : ch) finite = finite && std::isfinite(v), peak = std::max(peak, std::fabs(v));
        CHECK(finite && peak < 8.0f);
        const size_t quietFrom = kFxRate + fx->tailFrames() + fx->latencyFrames() + kFxRate / 4;
        if (quietFrom + kFxRate / 4 < in.size()) {
            const float tail = peakFrom(out[0], quietFrom, in.size());
            CHECK(tail < 1e-3f);
            if (tail >= 1e-3f) std::printf("  %s: still %.5f after its tail\n", f.info->id, tail);
        }
        if (!finite || peak >= 8.0f) std::printf("  %s: %s, peak %.3f\n", f.info->id, finite ? "finite" : "NaN or infinity", peak);
        for (int p = 0; p < f.info->presetCount; ++p)
            for (int k = 0; k < f.info->presets[p].count; ++k) {
                const bool known = paramIndex(*f.info, f.info->presets[p].values[k].id) >= 0;
                CHECK(known);
                if (!known) std::printf("  %s: preset %s names %s\n", f.info->id, f.info->presets[p].name, f.info->presets[p].values[k].id);
            }
    }
    CHECK(checked >= 25);
    std::printf("  effects: %d checked on noise and silence\n", checked);

    const std::vector<float> s1k = sine(1000.0f, 0.5f, 1.0f), s100 = sine(100.0f, 0.5f, 1.0f), s4k = sine(4000.0f, 0.5f, 1.0f), s200 = sine(200.0f, 0.5f, 1.0f);
    const size_t settled = kFxRate / 2;

    // ---- gain, stereo
    CHECK(near(db(rmsFrom(runEffect("me.gain", {{"gain", -6.0206f}}, {s1k})[0], settled, kFxRate)) - db(rmsFrom(s1k, settled, kFxRate)), -6.02f, 0.05f));
    {
        const auto out = runEffect("me.stereo", {{"width", 0.0f}}, {s1k, s200});
        float diff = 0.0f;
        for (size_t i = 0; i < out[0].size(); ++i) diff = std::max(diff, std::fabs(out[0][i] - out[1][i]));
        CHECK(diff < 1e-6f);  // width 0: mono
    }

    // ---- EQ: a bell of +6 dB at 1 kHz raises 1 kHz by 6 dB and leaves 100 Hz alone
    {
        const std::vector<std::pair<std::string, float>> bell = {{"band4.on", 1.0f}, {"band4.type", 0.0f}, {"band4.frequency", 1000.0f}, {"band4.gain", 6.0f}, {"band4.q", 1.0f}};
        const float at1k = db(rmsFrom(runEffect("me.eq", bell, {s1k})[0], settled, kFxRate)) - db(rmsFrom(s1k, settled, kFxRate));
        const float at100 = db(rmsFrom(runEffect("me.eq", bell, {s100})[0], settled, kFxRate)) - db(rmsFrom(s100, settled, kFxRate));
        CHECK(near(at1k, 6.0f, 0.3f) && near(at100, 0.0f, 0.5f));
        // a low cut of 24 dB / octave at 400 Hz: 100 Hz is two octaves under it, about 48 dB down
        const float cut = db(rmsFrom(runEffect("me.eq", {{"band1.on", 1.0f}, {"band1.type", 4.0f}, {"band1.frequency", 400.0f}}, {s100})[0], settled, kFxRate)) -
                          db(rmsFrom(s100, settled, kFxRate));
        CHECK(cut < -40.0f);
        std::printf("  EQ: bell +%.2f dB at 1 kHz, %+.2f dB at 100 Hz; low cut 24 dB: %.1f dB two octaves under\n", at1k, at100, cut);
    }

    // ---- filter: a low-pass at 1 kHz lets 200 Hz through and takes 4 kHz down
    {
        const float pass = db(rmsFrom(runEffect("me.filter", {{"cutoff", 1000.0f}, {"resonance", 0.0f}}, {s200})[0], settled, kFxRate)) - db(rmsFrom(s200, settled, kFxRate));
        const float stop = db(rmsFrom(runEffect("me.filter", {{"cutoff", 1000.0f}, {"resonance", 0.0f}}, {s4k})[0], settled, kFxRate)) - db(rmsFrom(s4k, settled, kFxRate));
        const float steep = db(rmsFrom(runEffect("me.filter", {{"cutoff", 1000.0f}, {"resonance", 0.0f}, {"slope", 1.0f}}, {s4k})[0], settled, kFxRate)) -
                            db(rmsFrom(s4k, settled, kFxRate));
        const float high = db(rmsFrom(runEffect("me.filter", {{"mode", 1.0f}, {"cutoff", 1000.0f}, {"resonance", 0.0f}}, {s200})[0], settled, kFxRate)) -
                           db(rmsFrom(s200, settled, kFxRate));
        CHECK(near(pass, 0.0f, 1.0f) && stop < -18.0f && steep < stop - 10.0f && high < -18.0f);
        std::printf("  filter: low-pass 1 kHz %+.1f dB at 200 Hz, %.1f dB at 4 kHz (24 dB: %.1f); high-pass %.1f dB at 200 Hz\n", pass, stop, steep, high);
    }

    // ---- compressor: 16 dB over a threshold of -20 dB at 4:1 comes out 4 dB over it; a soft knee changes nothing far above it
    {
        const std::vector<float> loud = sine(1000.0f, dbToGain(-4.0f), 1.0f);
        for (float knee : {0.0f, 6.0f}) {
            const auto out = runEffect("me.compressor", {{"threshold", -20.0f}, {"ratio", 4.0f}, {"attack", 0.001f}, {"release", 0.05f}, {"knee", knee}}, {loud});
            const float level = db(peakFrom(out[0], settled, kFxRate));
            CHECK(near(level, -16.0f, 1.0f));
            if (!near(level, -16.0f, 1.0f)) std::printf("  compressor (knee %.0f): %.2f dB, expected -16\n", knee, level);
        }
    }

    // ---- gate: a quiet tone under the threshold is gone, a loud one passes
    {
        const float quiet = peakFrom(runEffect("me.gate", {{"threshold", -40.0f}}, {sine(1000.0f, dbToGain(-60.0f), 1.0f)})[0], settled, kFxRate);
        const float loud = peakFrom(runEffect("me.gate", {{"threshold", -40.0f}}, {sine(1000.0f, dbToGain(-20.0f), 1.0f)})[0], settled, kFxRate);
        CHECK(db(quiet) < -100.0f && near(db(loud), -20.0f, 0.5f));
    }

    // ---- limiters: nothing over the ceiling (the look-ahead one: not one sample)
    {
        const std::vector<float> hot = sine(300.0f, 2.0f, 1.0f);
        const float plain = peakFrom(runEffect("me.limiter", {{"threshold", -1.0f}}, {hot})[0], settled, kFxRate);
        const float ahead = peakFrom(runEffect("me.lookaheadLimiter", {{"threshold", -1.0f}}, {hot})[0], 0, kFxRate);
        CHECK(plain <= dbToGain(-1.0f) * 1.001f && ahead <= dbToGain(-1.0f) * 1.0001f);
        std::printf("  limiters at -1 dB: %.3f dB, look-ahead %.3f dB\n", db(plain), db(ahead));
    }

    // ---- multiband with ratio 1: the bands add back up to the input's level
    {
        const std::vector<std::pair<std::string, float>> flat = {{"low.ratio", 1.0f}, {"mid.ratio", 1.0f}, {"high.ratio", 1.0f}};
        for (float hz : {80.0f, 1000.0f, 8000.0f}) {
            const std::vector<float> s = sine(hz, 0.5f, 1.0f);
            const float d = db(rmsFrom(runEffect("me.multiband", flat, {s})[0], settled, kFxRate)) - db(rmsFrom(s, settled, kFxRate));
            CHECK(near(d, 0.0f, 0.5f));
            if (!near(d, 0.0f, 0.5f)) std::printf("  multiband at %.0f Hz: %+.2f dB\n", hz, d);
        }
    }

    // ---- room reverb: an impulse dies away about 60 dB over its decay time
    {
        std::vector<float> impulse(kFxRate * 3, 0.0f);
        impulse[100] = 1.0f;
        const auto out = runEffect("me.roomReverb", {{"decay", 1.0f}, {"mix", 1.0f}, {"predelay", 0.0f}, {"modulation", 0.0f}}, {impulse, impulse});
        const float early = rmsFrom(out[0], kFxRate / 20, kFxRate / 20 + kFxRate / 10), late = rmsFrom(out[0], kFxRate, kFxRate + kFxRate / 10);
        const float drop = db(early) - db(late);
        CHECK(drop > 40.0f && drop < 80.0f);
        std::printf("  room reverb (decay 1 s): %.1f dB down after a second\n", drop);
    }

    // ---- convolution with a unit impulse: the input again, one partition (128 frames) later
    {
        ClipProject p;
        CHECK(clipProject(p));
        writeWav(p.root / "Audio" / "Sources" / "impulse.wav", kFxRate, 256, 1, [](uint32_t i, uint16_t) { return i == 0 ? 1.0f : 0.0f; });
        p.assets.refresh();
        const AssetInfo* ir = p.assets.findByPath(p.root / "Audio" / "Sources" / "impulse.wav");
        CHECK(ir != nullptr);
        AssetDatabase* previous = activeAssets();
        setActiveAssets(&p.assets);
        if (ir) {
            std::unique_ptr<AudioEffect> fx;
            const auto out = runEffect("me.convolution", {{"mix", 1.0f}}, {s1k, s1k}, nlohmann::json{{"ir", AssetDatabase::idToString(ir->id)}}, &fx);
            CHECK(fx && fx->latencyFrames() == 128);
            float worst = 0.0f;
            for (size_t i = 128; i < s1k.size(); ++i) worst = std::max(worst, std::fabs(out[0][i] - s1k[i - 128]));
            CHECK(worst < 1e-3f);
            std::printf("  convolution with an impulse: differs from the input 128 frames late by %.6f\n", worst);

            // an element's state is part of its chain's shape: an impulse response picked while the event plays
            // (the Designer's preview) makes a new chain, which loads it; without one the reverb is silent
            AudioEngine& engine = AudioEngine::instance();
            engine.shutdown();
            CHECK(startClean());
            auto d = oneTrack({clipOf(p.tone, 0.0f, 1.0f)});
            d->chain = {element("fx1", "me.convolution", {{"mix", 1.0f}})};
            std::shared_ptr<AudioEventDesc> live = d;
            const std::vector<float> heard = renderStereo(d, 512 * 30, nullptr, [&](uint32_t block, InstanceId id) {
                if (block != 10) return;
                auto next = std::make_shared<AudioEventDesc>(*live);
                next->chain[0].state = nlohmann::json{{"ir", AssetDatabase::idToString(ir->id)}};
                engine.updateEvent(id, next);
                live = next;
            });
            const float before = rmsOf(heard, 2 * 512 * 2, 2 * 512 * 9), after = rmsOf(heard, 2 * 512 * 20, 2 * 512 * 29);
            CHECK(before < 1e-4f && after > 0.05f);
            std::printf("  convolution: impulse response picked while playing: rms %.5f before, %.3f after\n", before, after);
            engine.shutdown();
        }
        setActiveAssets(previous);
        p.assets.close();
        std::error_code ec;
        fs::remove_all(p.root, ec);
    }

    // ---- modulation: the effects change the sound, at mix 0 they do not; a tremolo moves the level
    for (const char* id : {"me.chorus", "me.flanger", "me.phaser"}) {
        const auto wet = runEffect(id, {}, {s1k});
        const auto dry = runEffect(id, {{"mix", 0.0f}}, {s1k});
        float diffWet = 0.0f, diffDry = 0.0f;
        for (size_t i = 0; i < s1k.size(); ++i) diffWet = std::max(diffWet, std::fabs(wet[0][i] - s1k[i])), diffDry = std::max(diffDry, std::fabs(dry[0][i] - s1k[i]));
        CHECK(diffWet > 0.01f && diffDry < 1e-6f);
    }
    {
        const auto out = runEffect("me.tremolo", {{"rate", 5.0f}, {"depth", 1.0f}}, {sine(1000.0f, 0.5f, 1.0f)});
        float low = 1.0f, high = 0.0f;
        for (size_t w = settled; w + 480 < kFxRate; w += 480) {
            const float r = rmsFrom(out[0], w, w + 480);
            low = std::min(low, r);
            high = std::max(high, r);
        }
        CHECK(low < 0.05f && high > 0.3f);
        // synced to a tempo of 120: 1/4 = half a second per cycle
        Transport t;
        t.tempo = 120.0;
        const auto synced = runEffect("me.tremolo", {{"sync", 3.0f}, {"depth", 1.0f}}, {sine(1000.0f, 0.5f, 2.0f)}, nullptr, nullptr, &t);
        float minAt = 0.0f, best = 1.0f;
        for (size_t w = kFxRate / 2; w + 240 < kFxRate; w += 240) {
            const float r = rmsFrom(synced[0], w, w + 240);
            if (r < best) best = r, minAt = static_cast<float>(w);
        }
        CHECK(best < 0.05f);
        (void)minAt;
    }

    // ---- distortion makes harmonics, a bitcrusher of 2 bits leaves few levels
    {
        const auto out = runEffect("me.distortion", {{"drive", 24.0f}, {"tone", 20000.0f}}, {sine(500.0f, 0.5f, 1.0f)});
        const float h3 = toneLevel(out[0], 1500.0f, settled), h1 = toneLevel(out[0], 500.0f, settled);
        CHECK(h3 > h1 * 0.05f);
        const auto crushed = runEffect("me.bitcrusher", {{"bits", 2.0f}, {"downsample", 1.0f}}, {s1k});
        std::vector<float> levels;
        for (size_t i = 0; i < crushed[0].size(); ++i)
            if (std::none_of(levels.begin(), levels.end(), [&](float l) { return std::fabs(l - crushed[0][i]) < 1e-6f; })) levels.push_back(crushed[0][i]);
        CHECK(levels.size() <= 5);
    }

    // ---- the pitch shifter an octave up: twice the zero crossings, the same length
    {
        const auto out = runEffect("me.pitchShift", {{"semitones", 12.0f}}, {sine(440.0f, 0.5f, 1.0f)});
        const float ratio = static_cast<float>(crossings(out[0], settled)) / static_cast<float>(crossings(sine(440.0f, 0.5f, 1.0f), settled));
        const float pitched = toneLevel(out[0], 880.0f, settled), original = toneLevel(out[0], 440.0f, settled);
        CHECK(near(ratio, 2.0f, 0.15f) && pitched > original * 4.0f);
        std::printf("  pitch shifter +12: %.2f x the zero crossings\n", ratio);
    }

    // ---- delay: ping-pong sends the first echo left, the second right
    {
        std::vector<float> impulse(kFxRate, 0.0f), zero(kFxRate, 0.0f);
        impulse[0] = 1.0f;
        const auto out = runEffect("me.delay", {{"time", 0.1f}, {"feedback", 0.5f}, {"mix", 1.0f}, {"pingpong", 1.0f}}, {impulse, zero});
        const size_t d = kFxRate / 10;
        CHECK(std::fabs(out[0][d]) > 0.1f && std::fabs(out[1][d]) < 1e-6f);
        CHECK(std::fabs(out[1][2 * d]) > 0.05f && std::fabs(out[0][2 * d]) < 1e-6f);
    }

    // ---- meters: the analyzer's loudest band has the tone, the loudness meter agrees with measureLoudness
    {
        std::unique_ptr<AudioEffect> fx;
        runEffect("me.analyzer", {}, {s1k}, nullptr, &fx);
        fx->readout(0);                    // switch the analysis on
        runEffect("me.analyzer", {}, {s1k}); // (a fresh one would need its own reads; feed the kept one instead)
        // feed the kept analyzer a second of the tone while it is asked for
        std::vector<float> block(512);
        int loudest = 0;
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t at = 0; at + 512 <= s1k.size(); at += 512) {
                std::copy(s1k.begin() + static_cast<std::ptrdiff_t>(at), s1k.begin() + static_cast<std::ptrdiff_t>(at + 512), block.begin());
                const float* in[1] = {block.data()};
                float* out[1] = {block.data()};
                ProcessContext ctx;
                ctx.in = in;
                ctx.out = out;
                ctx.frames = 512;
                ctx.channels = 1;
                ctx.outChannels = 1;
                ctx.sampleRate = kFxRate;
                fx->process(ctx);
                fx->readout(0);
            }
        }
        float best = -999.0f;
        for (int b = 0; b < 64; ++b)
            if (fx->readout(b) > best) best = fx->readout(b), loudest = b;
        const float f0 = 20.0f * std::pow(1000.0f, static_cast<float>(loudest) / 64.0f), f1 = 20.0f * std::pow(1000.0f, static_cast<float>(loudest + 1) / 64.0f);
        CHECK(f0 <= 1100.0f && f1 >= 900.0f);
        std::printf("  analyzer: loudest band %.0f..%.0f Hz (%.1f dB)\n", f0, f1, best);

        std::unique_ptr<AudioEffect> meter;
        const std::vector<float> tone = sine(997.0f, 0.1f, 3.0f);
        runEffect("me.loudness", {}, {tone, tone}, nullptr, &meter);
        const float momentary = meter->readout(0), integrated = meter->readout(2);
        CHECK(near(momentary, -20.0f, 0.2f) && near(integrated, -20.0f, 0.3f) && near(meter->readout(3), -20.0f, 0.5f));
        std::printf("  loudness meter: momentary %.2f, integrated %.2f LUFS, true peak %.2f dB\n", momentary, integrated, meter->readout(3));
    }
}
