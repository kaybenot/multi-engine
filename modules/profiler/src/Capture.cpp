#include "me/profiler/Capture.h"

#include <algorithm>
#include <fstream>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace me::profiler {
namespace fs = std::filesystem;
using nlohmann::json;

double Capture::counter(const Frame& frame, uint32_t name, double missing) const {
    double value = missing;
    for (uint32_t i = 0; i < frame.counterCount; ++i) {
        const CounterValue& c = counters[frame.firstCounter + i];
        if (c.name == name) value = c.value;
    }
    return value;
}

int Capture::findName(std::string_view name) const {
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == name) return static_cast<int>(i);
    return -1;
}

bool Capture::save(const fs::path& file, std::string* error) const {
    json j;
    j["format"] = "meprof";
    j["version"] = 1;
    j["source"] = source;
    j["frameTrack"] = frameTrack;
    j["created"] = created;
    j["names"] = names;
    j["threads"] = threads;
    json f = json::array();
    for (const Frame& fr : frames)
        f.push_back(json::array({fr.start, fr.end, fr.firstZone, fr.zoneCount, fr.firstCounter, fr.counterCount}));
    j["frames"] = std::move(f);
    // Flat arrays keep files small: zones [name, thread, depth, start, end, ...], counters [name, value, ...]
    json z = json::array();
    for (const Zone& zone : zones) {
        z.push_back(zone.name);
        z.push_back(zone.thread);
        z.push_back(zone.depth);
        z.push_back(zone.start);
        z.push_back(zone.end);
    }
    j["zones"] = std::move(z);
    json c = json::array();
    for (const CounterValue& v : counters) {
        c.push_back(v.name);
        c.push_back(v.value);
    }
    j["counters"] = std::move(c);

    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << j.dump();
    return static_cast<bool>(out);
}

bool Capture::load(const fs::path& file, Capture& out, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object() || j.value("format", "") != "meprof") {
        if (error) *error = file.filename().string() + " is not a profiler capture";
        return false;
    }
    try {
        Capture c;
        c.source = j.value("source", "");
        c.frameTrack = j.value("frameTrack", "");
        c.created = j.value("created", "");
        c.names = j.at("names").get<std::vector<std::string>>();
        c.threads = j.at("threads").get<std::vector<std::string>>();
        for (const auto& f : j.at("frames")) {
            Frame fr;
            fr.start = f.at(0).get<uint64_t>();
            fr.end = f.at(1).get<uint64_t>();
            fr.firstZone = f.at(2).get<uint32_t>();
            fr.zoneCount = f.at(3).get<uint32_t>();
            fr.firstCounter = f.at(4).get<uint32_t>();
            fr.counterCount = f.at(5).get<uint32_t>();
            c.frames.push_back(fr);
        }
        const json& z = j.at("zones");
        for (size_t i = 0; i + 4 < z.size(); i += 5)
            c.zones.push_back({z[i].get<uint32_t>(), z[i + 1].get<uint16_t>(), z[i + 2].get<uint16_t>(), z[i + 3].get<uint64_t>(),
                               z[i + 4].get<uint64_t>()});
        const json& cv = j.at("counters");
        for (size_t i = 0; i + 1 < cv.size(); i += 2) c.counters.push_back({cv[i].get<uint32_t>(), cv[i + 1].get<double>()});
        // Validate indices so a damaged file cannot crash the viewer.
        for (const Frame& fr : c.frames)
            if (size_t{fr.firstZone} + fr.zoneCount > c.zones.size() || size_t{fr.firstCounter} + fr.counterCount > c.counters.size())
                throw std::runtime_error("frame data out of range");
        for (const Zone& zone : c.zones)
            if (zone.name >= c.names.size() || zone.thread >= std::max<size_t>(1, c.threads.size())) throw std::runtime_error("zone out of range");
        for (const CounterValue& v : c.counters)
            if (v.name >= c.names.size()) throw std::runtime_error("counter out of range");
        out = std::move(c);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = file.filename().string() + ": " + e.what();
        return false;
    }
}

bool Capture::exportChromeTrace(const fs::path& file, std::string* error) const {
    json events = json::array();
    for (size_t t = 0; t < threads.size(); ++t)
        events.push_back({{"name", "thread_name"}, {"ph", "M"}, {"pid", 1}, {"tid", t}, {"args", {{"name", threads[t]}}}});
    for (const Frame& fr : frames) {
        events.push_back({{"name", "Frame"}, {"ph", "X"}, {"pid", 1}, {"tid", 1000}, {"ts", fr.start / 1000.0},
                          {"dur", (fr.end - fr.start) / 1000.0}});
        for (uint32_t i = 0; i < fr.zoneCount; ++i) {
            const Zone& z = zones[fr.firstZone + i];
            events.push_back({{"name", names[z.name]}, {"ph", "X"}, {"pid", 1}, {"tid", z.thread}, {"ts", z.start / 1000.0},
                              {"dur", (z.end - z.start) / 1000.0}});
        }
        for (uint32_t i = 0; i < fr.counterCount; ++i) {
            const CounterValue& c = counters[fr.firstCounter + i];
            events.push_back({{"name", names[c.name]}, {"ph", "C"}, {"pid", 1}, {"ts", fr.end / 1000.0}, {"args", {{"value", c.value}}}});
        }
    }
    events.push_back({{"name", "thread_name"}, {"ph", "M"}, {"pid", 1}, {"tid", 1000}, {"args", {{"name", "Frames (" + frameTrack + ")"}}}});
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << json{{"traceEvents", events}, {"displayTimeUnit", "ms"}}.dump();
    return static_cast<bool>(out);
}

std::vector<ZoneStats> summarize(const Capture& capture, size_t firstFrame, size_t frameCount) {
    std::unordered_map<uint32_t, ZoneStats> byName;
    struct Open {
        size_t zone;
    };
    std::vector<Open> stack;
    const size_t end = std::min(capture.frames.size(), firstFrame + frameCount);
    for (size_t f = firstFrame; f < end; ++f) {
        const Frame& fr = capture.frames[f];
        // Zones of a frame are sorted by (thread, start, depth): a stack finds each one's parent.
        stack.clear();
        uint16_t thread = 0xFFFF;
        for (uint32_t i = 0; i < fr.zoneCount; ++i) {
            const size_t zi = fr.firstZone + i;
            const Zone& z = capture.zones[zi];
            if (z.thread != thread) {
                stack.clear();
                thread = z.thread;
            }
            while (!stack.empty() && capture.zones[stack.back().zone].end <= z.start) stack.pop_back();
            const double ms = static_cast<double>(z.duration()) / 1e6;
            ZoneStats& s = byName[z.name];
            s.name = z.name;
            ++s.calls;
            s.totalMs += ms;
            s.selfMs += ms;
            s.maxMs = std::max(s.maxMs, ms);
            if (!stack.empty()) byName[capture.zones[stack.back().zone].name].selfMs -= ms;
            stack.push_back({zi});
        }
    }
    std::vector<ZoneStats> result;
    result.reserve(byName.size());
    for (auto& [name, s] : byName) {
        s.selfMs = std::max(0.0, s.selfMs);
        result.push_back(s);
    }
    std::sort(result.begin(), result.end(), [](const ZoneStats& a, const ZoneStats& b) { return a.totalMs > b.totalMs; });
    return result;
}

}  // namespace me::profiler
