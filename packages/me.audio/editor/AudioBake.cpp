#include "AudioBake.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>

#include <nlohmann/json.hpp>
#include <vorbis/vorbisenc.h>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Bake.h"
#include "me/audio/OfflineRender.h"
#include "me/core/Hash.h"

namespace me::audio {

namespace fs = std::filesystem;

bool writeOggVorbis(const fs::path& file, const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate, float quality,
                    std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (channels < 1 || channels > 2) return fail("Vorbis: 1 or 2 channels");
    std::ofstream out(file, std::ios::binary);
    if (!out) return fail("cannot write " + file.string());
    vorbis_info vi;
    vorbis_info_init(&vi);
    if (vorbis_encode_init_vbr(&vi, static_cast<long>(channels), static_cast<long>(sampleRate), std::clamp(quality, -0.1f, 1.0f)) != 0) {
        vorbis_info_clear(&vi);
        return fail("Vorbis: this rate and channel count cannot be encoded");
    }
    vorbis_comment vc;
    vorbis_comment_init(&vc);
    vorbis_comment_add_tag(&vc, "ENCODER", "Multi Engine");
    vorbis_dsp_state vd;
    vorbis_block vb;
    vorbis_analysis_init(&vd, &vi);
    vorbis_block_init(&vd, &vb);
    ogg_stream_state os;
    ogg_stream_init(&os, 0x4d45);  // a fixed serial number: the same samples give the same file
    ogg_page og;
    ogg_packet op;
    auto writePage = [&]() {
        out.write(reinterpret_cast<const char*>(og.header), og.header_len);
        out.write(reinterpret_cast<const char*>(og.body), og.body_len);
    };
    {
        ogg_packet header, comments, codebooks;
        vorbis_analysis_headerout(&vd, &vc, &header, &comments, &codebooks);
        ogg_stream_packetin(&os, &header);
        ogg_stream_packetin(&os, &comments);
        ogg_stream_packetin(&os, &codebooks);
        while (ogg_stream_flush(&os, &og) != 0) writePage();
    }
    constexpr uint64_t kChunk = 4096;
    uint64_t at = 0;
    bool eos = false;
    while (!eos) {
        const uint64_t n = std::min(kChunk, frames - at);
        if (n == 0) {
            vorbis_analysis_wrote(&vd, 0);  // the end
        } else {
            float** buffer = vorbis_analysis_buffer(&vd, static_cast<int>(n));
            for (uint64_t i = 0; i < n; ++i)
                for (uint32_t c = 0; c < channels; ++c) buffer[c][i] = samples[(at + i) * channels + c];
            vorbis_analysis_wrote(&vd, static_cast<int>(n));
            at += n;
        }
        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, nullptr);
            vorbis_bitrate_addblock(&vb);
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                ogg_stream_packetin(&os, &op);
                while (!eos && ogg_stream_pageout(&os, &og) != 0) {
                    writePage();
                    if (ogg_page_eos(&og)) eos = true;
                }
            }
        }
        if (n == 0 && !eos) {  // whatever is left after the last block
            while (ogg_stream_flush(&os, &og) != 0) writePage();
            eos = true;
        }
    }
    ogg_stream_clear(&os);
    vorbis_block_clear(&vb);
    vorbis_dsp_clear(&vd);
    vorbis_comment_clear(&vc);
    vorbis_info_clear(&vi);
    if (!out) return fail("cannot write " + file.string());
    return true;
}

namespace {

AssetId metaId(const fs::path& file) {
    fs::path meta = file;
    meta += ".meta";
    std::ifstream f(meta);
    if (!f) return 0;
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    return j.is_object() ? AssetDatabase::idFromString(j.value("guid", std::string())) : 0;
}

// The share of one core rendering the event takes (rendered 2D for at most `seconds`).
float cpuShare(const AudioEventDesc& d, const fs::path& audioDir, const MixerDesc& mixer, float seconds) {
    RenderOptions o;
    o.audioDir = audioDir;
    o.mixer = &mixer;
    o.maxSeconds = seconds;
    o.releaseAt = seconds;
    AudioEventDesc flat = d;
    flat.spatial = false;
    RenderResult r;
    const auto t0 = std::chrono::steady_clock::now();
    if (!renderEvent(flat, o, r) || r.frames == 0) return 0.0f;
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return static_cast<float>(took / (static_cast<double>(r.frames) / r.sampleRate));
}

}  // namespace

bool bakeAudioEvents(const BakeOptions& options, BakeReport& report, std::string* error) {
    std::error_code ec;
    const fs::path events = options.projectAudio / "Events";
    if (!fs::is_directory(events, ec)) return true;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(events, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file() && it->path().extension() == ".audioevent") files.push_back(it->path());
    std::sort(files.begin(), files.end());
    MixerDesc empty;  // nothing of the mixer colours the render
    empty.limiter = false;
    for (const fs::path& file : files) {
        AudioEventDesc d;
        std::string why;
        if (!readAudioEvent(file, d, &why)) continue;
        const std::vector<int> tracks = tracksToBake(d);
        if (tracks.empty()) continue;
        const fs::path rel = file.lexically_relative(options.projectAudio);
        BakeReport::Event entry;
        entry.name = rel.lexically_relative("Events").replace_extension().generic_string();
        for (size_t t = 0; t < d.tracks.size(); ++t) {
            if (std::find(tracks.begin(), tracks.end(), static_cast<int>(t)) != tracks.end()) entry.baked.push_back(d.tracks[t].name);
            else if (!d.tracks[t].mute) entry.live.emplace_back(d.tracks[t].name, d.bake == BakeMode::Always ? std::string("a layer") : trackLiveReason(d, t));
        }
        // the render: the tracks as the timeline plays straight through, with their tails
        RenderOptions ro;
        ro.audioDir = options.projectAudio;
        ro.mixer = &empty;
        ro.maxSeconds = 1800.0f;
        for (const AudioParameterDesc& p : d.parameters) ro.parameters.emplace_back(p.name, p.defaultValue);
        RenderResult r;
        if (!renderEvent(stemEvent(d, tracks), ro, r, &why)) {
            report.warnings.push_back(entry.name + ": not baked (" + why + ")");
            continue;
        }
        // silence off the end (the tracks' latency stays at the front: the baked track lines up by it)
        const uint64_t skip = std::min<uint64_t>(kPlaybackDelayFrames, r.frames);
        uint64_t frames = r.frames - skip;
        while (frames > 0) {
            const float* s = &r.samples[(skip + frames - 1) * 2];
            if (std::fabs(s[0]) > 1e-5f || std::fabs(s[1]) > 1e-5f) break;
            --frames;
        }
        if (frames == 0) {
            report.warnings.push_back(entry.name + ": not baked (its tracks are silent)");
            continue;
        }
        // a 3D event whose sounds are mono: the render is mono too (the spatializer gets what it got live)
        uint32_t channels = 2;
        if (d.spatial) {
            bool same = true;
            for (uint64_t i = skip; i < skip + frames && same; ++i) same = r.samples[i * 2] == r.samples[i * 2 + 1];
            channels = same ? 1 : 2;
        }
        std::vector<float> samples(static_cast<size_t>(frames * channels));
        for (uint64_t i = 0; i < frames; ++i)
            for (uint32_t c = 0; c < channels; ++c) samples[i * channels + c] = r.samples[(skip + i) * 2 + c];
        // the sound: an asset of the build with an id made from the event's (the same every build)
        const AssetId eventId = metaId(file);
        const uint64_t hash = stemHash(d, tracks);
        char suffix[24];
        std::snprintf(suffix, sizeof(suffix), "-%08x", static_cast<uint32_t>(hash));
        const fs::path soundRel = fs::path("Sources") / "Baked" / (rel.lexically_relative("Events").replace_extension().generic_string() + suffix + ".ogg");
        const fs::path sound = options.buildAudio / soundRel;
        fs::create_directories(sound.parent_path(), ec);
        if (!writeOggVorbis(sound, samples.data(), frames, channels, r.sampleRate, options.quality, error)) return false;
        const AssetId soundId = static_cast<AssetId>(hashCombine(eventId ? eventId : fnv1a64(entry.name), fnv1a64("baked")) | 1);
        {
            fs::path meta = sound;
            meta += ".meta";
            std::ofstream m(meta);
            m << nlohmann::json{{"guid", AssetDatabase::idToString(soundId)}, {"type", "audio"}}.dump(2) << "\n";
            if (!m) {
                if (error) *error = "cannot write " + meta.string();
                return false;
            }
        }
        entry.bytes = fs::file_size(sound, ec);
        entry.seconds = static_cast<float>(static_cast<double>(frames) / r.sampleRate);
        AudioEventDesc baked = d;
        replaceWithBaked(baked, tracks, soundId, entry.seconds, renderLatency(r.latencyFrames, r.sampleRate));
        // long baked music streams (the decoded sound would be large) unless a live clip needs decoded data
        if (entry.seconds > 15.0f) {
            bool canStream = true;
            for (const AudioTrack& t : baked.tracks)
                for (const AudioClip& c : t.clips) canStream = canStream && !c.reverse && c.stretch == 1.0f && c.sourceTempo <= 0.0f;
            if (canStream) baked.stream = true;
        }
        entry.streamed = baked.stream;
        if (!writeAudioEvent(options.buildAudio / rel, baked, error)) return false;
        if (options.measureCpu) {
            entry.cpuBefore = cpuShare(d, options.projectAudio, empty, 10.0f);
            baked.files = {{soundId, sound}};
            entry.cpuAfter = cpuShare(baked, options.projectAudio, empty, 10.0f);
        }
        report.events.push_back(std::move(entry));
    }
    return true;
}

std::vector<std::string> bakeReportLines(const BakeReport& report) {
    std::vector<std::string> lines;
    char text[256];
    for (const BakeReport::Event& e : report.events) {
        std::string baked;
        for (const std::string& n : e.baked) baked += (baked.empty() ? "" : ", ") + n;
        std::snprintf(text, sizeof(text), "baked %s: %s (%.1f s, %.0f kB Vorbis%s)", e.name.c_str(), baked.c_str(), e.seconds, static_cast<double>(e.bytes) / 1024.0,
                      e.streamed ? ", streamed" : "");
        lines.emplace_back(text);
        for (const auto& [name, why] : e.live) lines.push_back("  live: " + name + " (" + why + ")");
        if (e.cpuBefore > 0.0f) {
            std::snprintf(text, sizeof(text), "  CPU while it plays: %.2f%% -> %.2f%% of a core", 100.0 * e.cpuBefore, 100.0 * e.cpuAfter);
            lines.emplace_back(text);
        }
    }
    for (const std::string& w : report.warnings) lines.push_back("warning: " + w);
    return lines;
}

}  // namespace me::audio
