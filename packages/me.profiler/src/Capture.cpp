#include "me/profiler/Capture.h"

#include <algorithm>
#include <cmath>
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
    j["version"] = 3;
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
    // version 2 (optional: version 1 files have none): zone sources, arguments, managed allocations
    json src = json::array();
    for (size_t i = 0; i < sources.size(); ++i)
        if (sources[i].known()) src.push_back(json::array({i, sources[i].file, sources[i].line, sources[i].function, sources[i].flags}));
    j["sources"] = std::move(src);
    json a = json::array();
    for (const ZoneArg& arg : args) a.push_back(arg.isText ? json(arg.text) : json(arg.value));
    j["args"] = std::move(a);
    json za = json::array(), zm = json::array();
    for (size_t i = 0; i < zones.size(); ++i) {
        if (zones[i].arg != UINT32_MAX) {
            za.push_back(i);
            za.push_back(zones[i].arg);
        }
        if (zones[i].alloc >= 0) {
            zm.push_back(i);
            zm.push_back(zones[i].alloc);
        }
    }
    j["zoneArgs"] = std::move(za);
    j["zoneAlloc"] = std::move(zm);
    // version 3 (optional): counters' modules and units, the GPU track [name, track, depth, start, end, ...]
    json ci = json::array();
    for (size_t i = 0; i < counterInfo.size(); ++i)
        if (counterInfo[i].known()) ci.push_back(json::array({i, counterInfo[i].group, counterInfo[i].unit}));
    if (!ci.empty()) j["counterInfo"] = std::move(ci);
    if (!gpuZones.empty()) {
        json g = json::array();
        for (const GpuZone& gz : gpuZones) {
            g.push_back(gz.name);
            g.push_back(gz.track);
            g.push_back(gz.depth);
            g.push_back(gz.start);
            g.push_back(gz.end);
        }
        j["gpu"] = std::move(g);
        j["gpuClock"] = gpuClock;
        // what each zone is (passes, labels inside them, groups of passes): optional, older files have none
        json kinds = json::array();
        for (const GpuZone& gz : gpuZones) kinds.push_back(gz.kind);
        j["gpuKinds"] = std::move(kinds);
    }
    if (!samples.empty()) {  // C++ sampling: [thread, time, first, count, ...], stacks, functions
        json sm = json::array();
        for (const Sample& s : samples) {
            sm.push_back(s.thread);
            sm.push_back(s.time);
            sm.push_back(s.first);
            sm.push_back(s.count);
        }
        j["samples"] = std::move(sm);
        j["sampleStacks"] = sampleStacks;
        json fn = json::array();
        for (const SampledFunction& sf : functions) fn.push_back(json::array({sf.name, sf.module, sf.file, sf.line}));
        j["functions"] = std::move(fn);
        j["sampleInterval"] = sampleIntervalMs;
    }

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
        // version 2
        if (j.contains("sources"))
            for (const auto& s : j["sources"]) {
                const size_t n = s.at(0).get<size_t>();
                if (n >= c.names.size()) continue;
                if (c.sources.size() <= n) c.sources.resize(n + 1);
                c.sources[n] = {s.at(1).get<std::string>(), s.at(3).get<std::string>(), s.at(2).get<uint32_t>(), s.at(4).get<uint32_t>()};
            }
        if (j.contains("args"))
            for (const auto& a : j["args"]) c.args.push_back(a.is_string() ? ZoneArg{true, a.get<std::string>(), 0} : ZoneArg{false, {}, a.get<double>()});
        if (j.contains("zoneArgs")) {
            const json& za = j["zoneArgs"];
            for (size_t i = 0; i + 1 < za.size(); i += 2) {
                const size_t zi = za[i].get<size_t>();
                const uint32_t ai = za[i + 1].get<uint32_t>();
                if (zi < c.zones.size() && ai < c.args.size()) c.zones[zi].arg = ai;
            }
        }
        if (j.contains("zoneAlloc")) {
            const json& zm = j["zoneAlloc"];
            for (size_t i = 0; i + 1 < zm.size(); i += 2) {
                const size_t zi = zm[i].get<size_t>();
                if (zi < c.zones.size()) c.zones[zi].alloc = zm[i + 1].get<int64_t>();
            }
        }
        // version 3
        if (j.contains("counterInfo"))
            for (const auto& x : j["counterInfo"]) {
                const size_t n = x.at(0).get<size_t>();
                if (n >= c.names.size()) continue;
                if (c.counterInfo.size() <= n) c.counterInfo.resize(n + 1);
                c.counterInfo[n] = {x.at(1).get<std::string>(), x.at(2).get<std::string>()};
            }
        if (j.contains("gpu")) {
            const json& g = j["gpu"];
            for (size_t i = 0; i + 4 < g.size(); i += 5) {
                GpuZone gz{g[i].get<uint32_t>(), g[i + 1].get<uint32_t>(), g[i + 2].get<uint16_t>(), g[i + 3].get<uint64_t>(), g[i + 4].get<uint64_t>()};
                if (gz.name < c.names.size() && gz.track < c.names.size() && gz.end >= gz.start) c.gpuZones.push_back(gz);
            }
            c.gpuClock = j.value("gpuClock", "");
            if (j.contains("gpuKinds") && j["gpuKinds"].size() == c.gpuZones.size()) {
                for (size_t i = 0; i < c.gpuZones.size(); ++i) c.gpuZones[i].kind = j["gpuKinds"][i].get<uint8_t>();
            } else {
                for (GpuZone& gz : c.gpuZones) gz.kind = gz.depth == 0 ? 0 : 1;  // files without groups
            }
        }
        if (j.contains("samples")) {
            for (const auto& f : j.at("functions"))
                c.functions.push_back({f.at(0).get<std::string>(), f.at(1).get<std::string>(), f.at(2).get<std::string>(), f.at(3).get<uint32_t>()});
            c.sampleStacks = j.at("sampleStacks").get<std::vector<uint32_t>>();
            for (uint32_t s : c.sampleStacks)
                if (s >= c.functions.size()) throw std::runtime_error("sample out of range");
            const json& sm = j["samples"];
            for (size_t i = 0; i + 3 < sm.size(); i += 4) {
                Sample s{sm[i].get<uint16_t>(), sm[i + 1].get<uint64_t>(), sm[i + 2].get<uint32_t>(), sm[i + 3].get<uint16_t>()};
                if (size_t{s.first} + s.count <= c.sampleStacks.size()) c.samples.push_back(s);
            }
            c.sampleIntervalMs = j.value("sampleInterval", 1.0);
        }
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
            json e{{"name", names[z.name]}, {"ph", "X"}, {"pid", 1}, {"tid", z.thread}, {"ts", z.start / 1000.0}, {"dur", (z.end - z.start) / 1000.0}};
            json extra = json::object();
            if (z.arg < args.size()) extra["arg"] = args[z.arg].isText ? json(args[z.arg].text) : json(args[z.arg].value);
            if (z.alloc >= 0) extra["alloc"] = z.alloc;
            if (const ZoneSource* s = zoneSource(z.name)) extra["source"] = s->file + ":" + std::to_string(s->line);
            if (!extra.empty()) e["args"] = std::move(extra);
            events.push_back(std::move(e));
        }
        for (uint32_t i = 0; i < fr.counterCount; ++i) {
            const CounterValue& c = counters[fr.firstCounter + i];
            events.push_back({{"name", names[c.name]}, {"ph", "C"}, {"pid", 1}, {"ts", fr.end / 1000.0}, {"args", {{"value", c.value}}}});
        }
    }
    events.push_back({{"name", "thread_name"}, {"ph", "M"}, {"pid", 1}, {"tid", 1000}, {"args", {{"name", "Frames (" + frameTrack + ")"}}}});
    // the GPU: one lane per track (graph label)
    std::vector<uint32_t> tracks;
    for (const GpuZone& z : gpuZones) {
        auto it = std::find(tracks.begin(), tracks.end(), z.track);
        size_t lane = static_cast<size_t>(it - tracks.begin());
        if (it == tracks.end()) {
            tracks.push_back(z.track);
            events.push_back({{"name", "thread_name"}, {"ph", "M"}, {"pid", 2}, {"tid", lane}, {"args", {{"name", "GPU: " + names[z.track]}}}});
        }
        events.push_back({{"name", names[z.name]}, {"ph", "X"}, {"pid", 2}, {"tid", lane}, {"ts", z.start / 1000.0}, {"dur", (z.end - z.start) / 1000.0}});
    }
    if (!tracks.empty()) events.push_back({{"name", "process_name"}, {"ph", "M"}, {"pid", 2}, {"args", {{"name", "GPU (" + gpuClock + ")"}}}});
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << json{{"traceEvents", events}, {"displayTimeUnit", "ms"}}.dump();
    return static_cast<bool>(out);
}

uint32_t zoneAt(const Capture& capture, uint16_t thread, uint64_t time) {
    // the frame containing the time, then its zones of that thread (sorted by thread, start)
    auto fr = std::upper_bound(capture.frames.begin(), capture.frames.end(), time, [](uint64_t t, const Frame& f) { return t < f.start; });
    if (fr == capture.frames.begin()) return UINT32_MAX;
    --fr;
    uint32_t best = UINT32_MAX;
    int depth = -1;
    for (uint32_t i = 0; i < fr->zoneCount; ++i) {
        const Zone& z = capture.zones[fr->firstZone + i];
        if (z.thread != thread || z.start > time || z.end < time) continue;
        if (static_cast<int>(z.depth) > depth) {
            depth = z.depth;
            best = z.name;
        }
    }
    return best;
}

std::vector<FunctionStats> sampledFunctions(const Capture& capture, size_t firstFrame, size_t frameCount) {
    std::vector<FunctionStats> out;
    if (capture.samples.empty() || firstFrame >= capture.frames.size()) return out;
    const size_t last = std::min(capture.frames.size(), firstFrame + frameCount) - 1;
    const uint64_t from = capture.frames[firstFrame].start, to = capture.frames[last].end;
    std::unordered_map<uint32_t, size_t> index;
    std::unordered_map<uint64_t, uint32_t> zoneSamples;  // function << 32 | zone -> samples
    std::vector<uint32_t> seen;
    auto it = std::lower_bound(capture.samples.begin(), capture.samples.end(), from, [](const Sample& s, uint64_t t) { return s.time < t; });
    for (; it != capture.samples.end() && it->time <= to; ++it) {
        seen.clear();
        const uint32_t zone = zoneAt(capture, it->thread, it->time);
        for (uint32_t k = 0; k < it->count; ++k) {
            const uint32_t f = capture.sampleStacks[it->first + k];
            if (std::find(seen.begin(), seen.end(), f) != seen.end()) continue;  // recursion: once per sample
            seen.push_back(f);
            auto [pos, fresh] = index.emplace(f, out.size());
            if (fresh) out.push_back({f, 0, 0, UINT32_MAX, 0});
            FunctionStats& st = out[pos->second];
            ++st.totalSamples;
            if (k == 0) ++st.selfSamples;
            if (zone != UINT32_MAX) ++zoneSamples[(uint64_t{f} << 32) | zone];
        }
    }
    for (const auto& [key, n] : zoneSamples) {
        FunctionStats& st = out[index[static_cast<uint32_t>(key >> 32)]];
        if (n > st.zoneSamples) {
            st.zoneSamples = n;
            st.zone = static_cast<uint32_t>(key & 0xFFFFFFFFu);
        }
    }
    return out;
}

std::vector<CallNode> callTree(const Capture& capture, size_t firstFrame, size_t frameCount) {
    std::vector<CallNode> nodes;
    std::unordered_map<uint64_t, uint32_t> child;  // (parent << 32 | name) -> node
    std::vector<uint32_t> roots(capture.threads.size() + 1, UINT32_MAX);
    auto rootOf = [&](uint16_t thread) {
        if (thread >= roots.size()) roots.resize(thread + 1u, UINT32_MAX);
        if (roots[thread] == UINT32_MAX) {
            roots[thread] = static_cast<uint32_t>(nodes.size());
            CallNode r;
            r.thread = thread;
            nodes.push_back(r);
        }
        return roots[thread];
    };
    struct Open {
        size_t zone;
        uint32_t node;
    };
    std::vector<Open> stack;
    const size_t end = std::min(capture.frames.size(), firstFrame + frameCount);
    for (size_t f = firstFrame; f < end; ++f) {
        const Frame& fr = capture.frames[f];
        // zones of a frame are sorted by (thread, start, depth): a stack finds each one's parent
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
            const uint32_t parent = stack.empty() ? rootOf(z.thread) : stack.back().node;
            const uint64_t key = (uint64_t{parent} << 32) | z.name;
            uint32_t node;
            if (auto it = child.find(key); it != child.end()) {
                node = it->second;
            } else {
                node = static_cast<uint32_t>(nodes.size());
                CallNode n;
                n.name = z.name;
                n.thread = z.thread;
                n.parent = parent;
                n.depth = static_cast<uint16_t>(nodes[parent].depth + 1);
                nodes.push_back(n);
                nodes[parent].children.push_back(node);
                child.emplace(key, node);
            }
            const double ms = static_cast<double>(z.duration()) / 1e6;
            CallNode& n = nodes[node];
            ++n.calls;
            n.totalMs += ms;
            n.maxMs = std::max(n.maxMs, ms);
            if (z.alloc >= 0) n.allocBytes = (n.allocBytes < 0 ? 0 : n.allocBytes) + z.alloc;
            stack.push_back({zi, node});
        }
    }
    // self = total - the children's total; a thread's root: the sum of its top zones
    for (size_t i = nodes.size(); i-- > 0;) {
        CallNode& n = nodes[i];
        double inside = 0;
        int64_t alloc = -1;
        for (uint32_t c : n.children) {
            inside += nodes[c].totalMs;
            if (nodes[c].allocBytes >= 0) alloc = (alloc < 0 ? 0 : alloc) + nodes[c].allocBytes;
        }
        if (n.name == UINT32_MAX) {
            n.totalMs = inside;
            n.allocBytes = alloc;
            n.calls = 1;
        }
        n.selfMs = std::max(0.0, n.totalMs - inside);
    }
    return nodes;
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
            if (z.alloc >= 0) s.allocBytes = (s.allocBytes < 0 ? 0 : s.allocBytes) + z.alloc;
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

namespace {
// Every zone of the frames with its parent (the zone it is nested in on its thread), in order.
template <class F>
void forEachWithParent(const Capture& capture, size_t firstFrame, size_t frameCount, F&& f) {
    std::vector<size_t> stack;
    const size_t end = std::min(capture.frames.size(), firstFrame + frameCount);
    for (size_t fi = firstFrame; fi < end; ++fi) {
        const Frame& fr = capture.frames[fi];
        stack.clear();
        uint16_t thread = 0xFFFF;
        for (uint32_t i = 0; i < fr.zoneCount; ++i) {
            const size_t zi = fr.firstZone + i;
            const Zone& z = capture.zones[zi];
            if (z.thread != thread) {
                stack.clear();
                thread = z.thread;
            }
            while (!stack.empty() && capture.zones[stack.back()].end <= z.start) stack.pop_back();
            f(z, stack.empty() ? nullptr : &capture.zones[stack.back()]);
            stack.push_back(zi);
        }
    }
}
std::vector<ZoneEdge> sorted(std::unordered_map<uint32_t, ZoneEdge>& map) {
    std::vector<ZoneEdge> out;
    for (auto& [_, e] : map) out.push_back(e);
    std::sort(out.begin(), out.end(), [](const ZoneEdge& a, const ZoneEdge& b) { return a.ms > b.ms; });
    return out;
}
}  // namespace

std::vector<ZoneEdge> callers(const Capture& capture, size_t firstFrame, size_t frameCount, uint32_t name) {
    std::unordered_map<uint32_t, ZoneEdge> map;
    forEachWithParent(capture, firstFrame, frameCount, [&](const Zone& z, const Zone* parent) {
        if (z.name != name) return;
        const uint32_t p = parent ? parent->name : UINT32_MAX;
        ZoneEdge& e = map[p];
        e.name = p;
        ++e.calls;
        e.ms += static_cast<double>(z.duration()) / 1e6;
    });
    return sorted(map);
}

std::vector<ZoneEdge> callees(const Capture& capture, size_t firstFrame, size_t frameCount, uint32_t name) {
    std::unordered_map<uint32_t, ZoneEdge> map;
    forEachWithParent(capture, firstFrame, frameCount, [&](const Zone& z, const Zone* parent) {
        if (!parent || parent->name != name) return;
        ZoneEdge& e = map[z.name];
        e.name = z.name;
        ++e.calls;
        e.ms += static_cast<double>(z.duration()) / 1e6;
    });
    return sorted(map);
}

std::vector<ZoneDiff> compare(const Capture& a, size_t aFirst, size_t aCount, const Capture& b, size_t bFirst, size_t bCount) {
    const std::vector<ZoneStats> sa = summarize(a, aFirst, aCount), sb = summarize(b, bFirst, bCount);
    const double na = static_cast<double>(std::max<size_t>(1, std::min(aCount, a.frames.size() - std::min(aFirst, a.frames.size()))));
    const double nb = static_cast<double>(std::max<size_t>(1, std::min(bCount, b.frames.size() - std::min(bFirst, b.frames.size()))));
    std::unordered_map<std::string, ZoneDiff> map;
    for (const ZoneStats& s : sa) {
        ZoneDiff& d = map[a.names[s.name]];
        d.name = a.names[s.name];
        d.totalA = s.totalMs / na;
        d.selfA = s.selfMs / na;
        d.callsA = s.calls / na;
    }
    for (const ZoneStats& s : sb) {
        ZoneDiff& d = map[b.names[s.name]];
        d.name = b.names[s.name];
        d.totalB = s.totalMs / nb;
        d.selfB = s.selfMs / nb;
        d.callsB = s.calls / nb;
    }
    std::vector<ZoneDiff> out;
    for (auto& [_, d] : map) out.push_back(d);
    std::sort(out.begin(), out.end(), [](const ZoneDiff& x, const ZoneDiff& y) { return std::abs(x.totalB - x.totalA) > std::abs(y.totalB - y.totalA); });
    return out;
}

}  // namespace me::profiler
