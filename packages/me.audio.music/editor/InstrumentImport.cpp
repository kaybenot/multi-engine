// SFZ and SoundFont 2 import into sampler zones (InstrumentImport.h).
#include "InstrumentImport.h"

#include "me/audio/SoundFile.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define TSF_IMPLEMENTATION
#include "tsf.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace me::audio {

namespace fs = std::filesystem;

int parseKey(const std::string& text) {
    if (text.empty()) return -1;
    if (std::isdigit(static_cast<unsigned char>(text[0])) || text[0] == '-') {
        try {
            return std::clamp(std::stoi(text), 0, 127);
        } catch (...) {
            return -1;
        }
    }
    static const int kBase[] = {9, 11, 0, 2, 4, 5, 7};  // a b c d e f g
    const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(text[0])));
    if (c < 'a' || c > 'g') return -1;
    int key = kBase[c - 'a'];
    size_t i = 1;
    if (i < text.size() && (text[i] == '#' || text[i] == 's')) ++key, ++i;
    else if (i < text.size() && text[i] == 'b') --key, ++i;
    if (i >= text.size()) return -1;
    try {
        const int octave = std::stoi(text.substr(i));
        return std::clamp(key + (octave + 1) * 12, 0, 127);
    } catch (...) {
        return -1;
    }
}

namespace {

// SFZ: `<header> opcode=value opcode=value ...`, comments with //; values of `sample` may hold spaces (they end
// where the next opcode begins).
struct SfzOpcodes : std::map<std::string, std::string> {};

std::vector<std::pair<std::string, SfzOpcodes>> parseSfz(const std::string& text) {
    std::string clean;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        const size_t comment = line.find("//");
        if (comment != std::string::npos) line.resize(comment);
        clean += line + "\n";
    }
    std::vector<std::pair<std::string, SfzOpcodes>> out;
    size_t at = 0;
    while (at < clean.size()) {
        const size_t open = clean.find('<', at);
        if (open == std::string::npos) break;
        const size_t close = clean.find('>', open);
        if (close == std::string::npos) break;
        const std::string header = clean.substr(open + 1, close - open - 1);
        const size_t next = clean.find('<', close);
        const std::string body = clean.substr(close + 1, (next == std::string::npos ? clean.size() : next) - close - 1);
        SfzOpcodes ops;
        // opcodes: name=value, a value runs until the next " name=" or the end
        size_t i = 0;
        while (i < body.size()) {
            while (i < body.size() && std::isspace(static_cast<unsigned char>(body[i]))) ++i;
            const size_t eq = body.find('=', i);
            if (eq == std::string::npos) break;
            const std::string name = body.substr(i, eq - i);
            size_t end = eq + 1, scan = eq + 1;
            for (;;) {
                const size_t nextEq = body.find('=', scan);
                if (nextEq == std::string::npos) {
                    end = body.size();
                    break;
                }
                size_t space = nextEq;
                while (space > eq + 1 && !std::isspace(static_cast<unsigned char>(body[space - 1]))) --space;
                if (space > eq + 1 && std::isspace(static_cast<unsigned char>(body[space - 1]))) {
                    end = space - 1;
                    break;
                }
                scan = nextEq + 1;
            }
            std::string value = body.substr(eq + 1, end - eq - 1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
            ops[name] = value;
            i = end;
        }
        out.emplace_back(header, ops);
        at = next == std::string::npos ? clean.size() : next;
    }
    return out;
}

void writeWav16(const fs::path& file, const float* samples, size_t frames, uint32_t rate) {
    std::ofstream f(file, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t bytes = static_cast<uint32_t>(frames * 2);
    f.write("RIFF", 4);
    u32(36 + bytes);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(1);
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    f.write("data", 4);
    u32(bytes);
    std::vector<int16_t> pcm(frames);
    for (size_t i = 0; i < frames; ++i) pcm[i] = static_cast<int16_t>(std::lround(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f));
    f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(bytes));
}

}  // namespace

bool importSfz(const fs::path& sfz, const fs::path& destination, std::vector<ImportedZone>& out, std::string* error) {
    std::ifstream in(sfz, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open the file";
        return false;
    }
    std::stringstream text;
    text << in.rdbuf();
    std::error_code ec;
    fs::create_directories(destination, ec);
    SfzOpcodes global, master, group;
    std::string defaultPath;
    std::map<fs::path, fs::path> copied;  // source sample -> its copy
    int sequence = 0;
    for (const auto& [header, ops] : parseSfz(text.str())) {
        if (header == "control") {
            if (auto it = ops.find("default_path"); it != ops.end()) defaultPath = it->second;
            continue;
        }
        if (header == "global") global = ops, master.clear(), group.clear();
        else if (header == "master") master = ops, group.clear();
        else if (header == "group") group = ops, ++sequence;
        if (header != "region") continue;
        SfzOpcodes all = global;  // inheritance: global < master < group < region
        for (const auto& kv : master) all[kv.first] = kv.second;
        for (const auto& kv : group) all[kv.first] = kv.second;
        for (const auto& kv : ops) all[kv.first] = kv.second;
        auto get = [&](const char* name, const std::string& fallback = std::string()) {
            auto it = all.find(name);
            return it != all.end() ? it->second : fallback;
        };
        std::string sample = get("sample");
        if (sample.empty() || sample[0] == '*') continue;  // generated sounds (*sine) are not sounds of the project
        std::replace(sample.begin(), sample.end(), '\\', '/');
        const fs::path source = (sfz.parent_path() / defaultPath / sample).lexically_normal();
        if (!fs::exists(source, ec)) continue;
        fs::path& copy = copied[source];
        if (copy.empty()) {
            copy = destination / source.filename();
            for (int n = 2; fs::exists(copy, ec) && !fs::equivalent(copy, source, ec); ++n)
                copy = destination / (source.stem().string() + "_" + std::to_string(n) + source.extension().string());
            fs::copy_file(source, copy, fs::copy_options::overwrite_existing, ec);
        }
        ImportedZone z;
        z.file = copy;
        if (const int key = parseKey(get("key")); key >= 0) z.zone.keyLow = z.zone.keyHigh = z.zone.rootKey = key;
        if (const int k = parseKey(get("lokey")); k >= 0) z.zone.keyLow = k;
        if (const int k = parseKey(get("hikey")); k >= 0) z.zone.keyHigh = k;
        if (const int k = parseKey(get("pitch_keycenter")); k >= 0) z.zone.rootKey = k;
        try {
            if (!get("lovel").empty()) z.zone.velocityLow = std::clamp(std::stoi(get("lovel")), 1, 127);
            if (!get("hivel").empty()) z.zone.velocityHigh = std::clamp(std::stoi(get("hivel")), 1, 127);
            if (!get("tune").empty()) z.zone.tune = std::stof(get("tune"));
            if (!get("transpose").empty()) z.zone.tune += 100.0f * std::stof(get("transpose"));
            if (!get("volume").empty()) z.zone.gainDb = std::stof(get("volume"));
            const std::string loop = get("loop_mode", get("loopmode"));
            if (loop == "loop_continuous" || loop == "loop_sustain") {
                z.zone.loop = true;
                SoundFileInfo info;  // loop points in frames of the file: to seconds at its rate
                const double rate = readSoundFileInfo(copy, info) && info.sampleRate ? info.sampleRate : 44100.0;
                if (!get("loop_start", get("loopstart")).empty()) z.zone.loopStart = std::stod(get("loop_start", get("loopstart"))) / rate;
                if (!get("loop_end", get("loopend")).empty()) z.zone.loopEnd = (std::stod(get("loop_end", get("loopend"))) + 1.0) / rate;
            }
            if (!get("seq_length").empty() && std::stoi(get("seq_length")) > 1) z.zone.roundRobin = sequence > 0 ? sequence : 1;
            if (!get("group").empty() && !get("off_by").empty()) z.zone.choke = std::max(1, std::stoi(get("group")));
        } catch (...) {
            // a malformed number in a hand-written file: the zone keeps its defaults there
        }
        out.push_back(z);
    }
    if (out.empty()) {
        if (error) *error = "no region with a sample that exists";
        return false;
    }
    return true;
}

std::vector<std::string> soundFontPresets(const fs::path& sf2) {
    std::vector<std::string> names;
    tsf* f = tsf_load_filename(sf2.string().c_str());
    if (!f) return names;
    for (int i = 0; i < f->presetNum; ++i) {
        char label[64];
        std::snprintf(label, sizeof(label), "%03d:%03d %s", f->presets[i].bank, f->presets[i].preset, f->presets[i].presetName);
        names.push_back(label);
    }
    tsf_close(f);
    return names;
}

bool importSoundFont(const fs::path& sf2, int preset, const fs::path& destination, std::vector<ImportedZone>& out, std::string* error) {
    tsf* f = tsf_load_filename(sf2.string().c_str());
    if (!f) {
        if (error) *error = "not a SoundFont 2 file, or a broken one";
        return false;
    }
    if (preset < 0 || preset >= f->presetNum) {
        tsf_close(f);
        if (error) *error = "no such preset";
        return false;
    }
    std::error_code ec;
    fs::create_directories(destination, ec);
    const tsf_preset& p = f->presets[preset];
    std::map<std::pair<unsigned, unsigned>, fs::path> written;  // a sample range -> its file (regions share samples)
    for (int r = 0; r < p.regionNum; ++r) {
        const tsf_region& g = p.regions[r];
        if (g.end <= g.offset + 1) continue;
        fs::path& file = written[{g.offset, g.end}];
        if (file.empty()) {
            file = destination / (std::string("sample_") + std::to_string(written.size()) + ".wav");
            writeWav16(file, f->fontSamples + g.offset, g.end - g.offset, g.sample_rate ? g.sample_rate : 44100);
        }
        ImportedZone z;
        z.file = file;
        z.zone.keyLow = g.lokey;
        z.zone.keyHigh = g.hikey;
        z.zone.velocityLow = std::max<int>(1, g.lovel);
        z.zone.velocityHigh = std::max<int>(z.zone.velocityLow, g.hivel);
        z.zone.rootKey = std::clamp(g.pitch_keycenter >= 0 ? g.pitch_keycenter : 60, 0, 127);
        z.zone.tune = static_cast<float>(g.tune + 100 * g.transpose);
        z.zone.gainDb = -g.attenuation;
        if (g.loop_mode != TSF_LOOPMODE_NONE && g.loop_end > g.loop_start && g.loop_start >= g.offset) {
            z.zone.loop = true;
            const double rate = g.sample_rate ? g.sample_rate : 44100.0;
            z.zone.loopStart = (g.loop_start - g.offset) / rate;
            z.zone.loopEnd = (g.loop_end - g.offset + 1) / rate;
        }
        out.push_back(z);
    }
    tsf_close(f);
    if (out.empty()) {
        if (error) *error = "the preset has no samples";
        return false;
    }
    return true;
}

}  // namespace me::audio
