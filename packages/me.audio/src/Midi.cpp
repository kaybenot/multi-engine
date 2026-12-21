#include "me/audio/Midi.h"
#include "me/core/VirtualFiles.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>

namespace me::audio {

namespace {

struct Reader {
    const std::vector<uint8_t>& b;
    size_t at = 0;
    bool ok = true;
    uint8_t u8() {
        if (at >= b.size()) {
            ok = false;
            return 0;
        }
        return b[at++];
    }
    uint32_t be(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v = (v << 8) | u8();
        return v;
    }
    uint32_t vlq() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const uint8_t c = u8();
            v = (v << 7) | (c & 0x7f);
            if (!(c & 0x80)) return v;
        }
        return v;
    }
};

void putVlq(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t buf[5];
    int n = 0;
    buf[n++] = static_cast<uint8_t>(v & 0x7f);
    while ((v >>= 7) > 0) buf[n++] = static_cast<uint8_t>((v & 0x7f) | 0x80);
    while (n > 0) out.push_back(buf[--n]);
}
void putBe(std::vector<uint8_t>& out, uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) out.push_back(static_cast<uint8_t>(v >> (i * 8)));
}

}  // namespace

bool readMidi(const std::vector<uint8_t>& bytes, MidiSong& out, std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    out = MidiSong{};
    Reader r{bytes};
    if (r.be(4) != 0x4D546864 /* MThd */) return fail("not a MIDI file (no MThd header)");
    const uint32_t headerLength = r.be(4);
    const uint32_t format = r.be(2), count = r.be(2), division = r.be(2);
    r.at += headerLength > 6 ? headerLength - 6 : 0;
    if (!r.ok || format > 1) return fail(format > 1 ? "MIDI type 2 files are not supported" : "a broken MIDI header");
    if (division & 0x8000) return fail("MIDI files timed in SMPTE frames are not supported");
    const double ticksPerBeat = std::max<uint32_t>(1, division);
    bool tempoSet = false, meterSet = false;
    for (uint32_t t = 0; t < count && r.ok && r.at < bytes.size(); ++t) {
        if (r.be(4) != 0x4D54726B /* MTrk */) return fail("a broken MIDI track");
        const uint32_t length = r.be(4);  // read first: in one expression with r.at the order is unspecified (GCC reads r.at first)
        const size_t end = std::min(bytes.size(), r.at + length);
        MidiTrack track;
        bool programSet = false;
        std::map<int, std::pair<uint64_t, int>> open;  // key + 128 * channel -> (start tick, velocity)
        uint64_t tick = 0;
        uint8_t status = 0;
        int channel = -1;
        while (r.ok && r.at < end) {
            tick += r.vlq();
            uint8_t s = r.u8();
            if (s < 0x80) {  // running status
                --r.at;
                s = status;
            } else if (s < 0xF0) {
                status = s;
            }
            if (s == 0xFF) {  // meta
                const uint8_t type = r.u8();
                const uint32_t length = r.vlq();
                const size_t start = r.at;
                if (type == 0x51 && length == 3 && !tempoSet) {
                    const uint32_t us = r.be(3);
                    if (us > 0) out.tempo = static_cast<float>(60000000.0 / us), tempoSet = true;
                } else if (type == 0x58 && length >= 2 && !meterSet) {
                    out.meterBeats = std::max(1, static_cast<int>(r.u8()));
                    out.meterNote = 1 << std::min(5, static_cast<int>(r.u8()));
                    meterSet = true;
                } else if (type == 0x03 && track.name.empty()) {
                    for (uint32_t i = 0; i < length; ++i) track.name.push_back(static_cast<char>(r.u8()));
                }
                r.at = start + length;
                continue;
            }
            if (s == 0xF0 || s == 0xF7) {  // sysex
                r.at += r.vlq();
                continue;
            }
            const int kind = s & 0xF0, ch = s & 0x0F;
            const uint8_t a = r.u8();
            const uint8_t b = (kind == 0xC0 || kind == 0xD0) ? 0 : r.u8();
            if (kind == 0xC0 && !programSet) track.program = a, programSet = true;
            if (kind != 0x90 && kind != 0x80) continue;
            if (channel < 0) channel = ch;
            const int key = a & 0x7f, id = key + 128 * ch;
            if (kind == 0x90 && b > 0) {
                open[id] = {tick, b};
            } else if (auto it = open.find(id); it != open.end()) {
                PatternNote n;
                n.key = key;
                n.start = static_cast<float>(static_cast<double>(it->second.first) / ticksPerBeat);
                n.length = std::max(1.0f / 64.0f, static_cast<float>(static_cast<double>(tick - it->second.first) / ticksPerBeat));
                n.velocity = std::clamp(it->second.second, 1, 127);
                track.notes.push_back(n);
                open.erase(it);
            }
        }
        r.at = end;
        if (track.notes.empty()) continue;
        track.channel = std::max(0, channel);
        std::stable_sort(track.notes.begin(), track.notes.end(), [](const PatternNote& x, const PatternNote& y) { return x.start < y.start; });
        for (const PatternNote& n : track.notes) out.length = std::max(out.length, n.start + n.length);
        if (track.name.empty()) track.name = track.drums() ? "Drums" : "Track " + std::to_string(out.tracks.size() + 1);
        out.tracks.push_back(std::move(track));
    }
    if (!r.ok) return fail("the MIDI file ends too early");
    return true;
}

bool readMidi(const std::filesystem::path& file, MidiSong& out, std::string* error) {
    vfs::IStream in(file);
    if (!in) {
        if (error) *error = "cannot open the file";
        return false;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return readMidi(bytes, out, error);
}

std::vector<uint8_t> midiBytes(const AudioPattern& pattern, float tempo, int meterBeats, int meterNote, int channel) {
    constexpr uint32_t kTicks = 480;
    struct Ev {
        uint64_t tick;
        int order;  // offs before ons at the same tick
        uint8_t status, a, b;
    };
    std::vector<Ev> evs;
    const uint8_t ch = static_cast<uint8_t>(std::clamp(channel, 0, 15));
    for (const PatternNote& n : pattern.notes) {
        const uint64_t on = static_cast<uint64_t>(std::llround(n.start * kTicks));
        const uint64_t off = std::max(on + 1, static_cast<uint64_t>(std::llround((n.start + n.length) * kTicks)));
        evs.push_back({on, 1, static_cast<uint8_t>(0x90 | ch), static_cast<uint8_t>(n.key), static_cast<uint8_t>(std::clamp(n.velocity, 1, 127))});
        evs.push_back({off, 0, static_cast<uint8_t>(0x80 | ch), static_cast<uint8_t>(n.key), 0});
    }
    std::stable_sort(evs.begin(), evs.end(), [](const Ev& x, const Ev& y) { return x.tick != y.tick ? x.tick < y.tick : x.order < y.order; });
    std::vector<uint8_t> track;
    // tempo, meter, name
    putVlq(track, 0);
    track.insert(track.end(), {0xFF, 0x51, 0x03});
    putBe(track, static_cast<uint32_t>(std::lround(60000000.0 / std::max(1.0f, tempo))), 3);
    putVlq(track, 0);
    int noteLog = 0;
    while ((1 << noteLog) < meterNote && noteLog < 5) ++noteLog;
    track.insert(track.end(), {0xFF, 0x58, 0x04, static_cast<uint8_t>(std::clamp(meterBeats, 1, 32)), static_cast<uint8_t>(noteLog), 24, 8});
    if (!pattern.name.empty()) {
        putVlq(track, 0);
        track.insert(track.end(), {0xFF, 0x03});
        putVlq(track, static_cast<uint32_t>(pattern.name.size()));
        track.insert(track.end(), pattern.name.begin(), pattern.name.end());
    }
    uint64_t last = 0;
    for (const Ev& e : evs) {
        putVlq(track, static_cast<uint32_t>(e.tick - last));
        last = e.tick;
        track.insert(track.end(), {e.status, e.a, e.b});
    }
    const uint64_t end = std::max<uint64_t>(last, static_cast<uint64_t>(std::llround(pattern.length * kTicks)));
    putVlq(track, static_cast<uint32_t>(end - last));
    track.insert(track.end(), {0xFF, 0x2F, 0x00});
    std::vector<uint8_t> out = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1};
    putBe(out, kTicks, 2);
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    putBe(out, static_cast<uint32_t>(track.size()), 4);
    out.insert(out.end(), track.begin(), track.end());
    return out;
}

bool writeMidi(const std::filesystem::path& file, const AudioPattern& pattern, float tempo, int meterBeats, int meterNote, int channel, std::string* error) {
    const std::vector<uint8_t> bytes = midiBytes(pattern, tempo, meterBeats, meterNote, channel);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        if (error) *error = "cannot write the file";
        return false;
    }
    return true;
}

}  // namespace me::audio
