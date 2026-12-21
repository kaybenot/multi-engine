#include "me/actions/ActionAsset.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/core/Hash.h"
#include "me/replication/Protocol.h"
#include "me/core/VirtualFiles.h"

namespace me::actions {

using nlohmann::json;

namespace {

double lerpD(double a, double b, double t) { return a + (b - a) * t; }
Vec3 lerpV(Vec3 a, Vec3 b, double t) {
    return {static_cast<float>(lerpD(a.x, b.x, t)), static_cast<float>(lerpD(a.y, b.y, t)), static_cast<float>(lerpD(a.z, b.z, t))};
}
// The fraction of the way from t0 to t1 at t, computed the same way everywhere (integers, then one division).
double fraction(NetTime t0, NetTime t1, NetTime t) {
    if (t1 <= t0) return 0.0;
    return static_cast<double>(t - t0) / static_cast<double>(t1 - t0);
}

NetTime seconds(const json& v) { return v.is_number() ? secondsToNetTime(v.get<double>()) : 0; }

Vec3 vec3(const json& a, size_t at) {
    if (!a.is_array() || a.size() < at + 3) return {};
    return {a[at].get<float>(), a[at + 1].get<float>(), a[at + 2].get<float>()};
}

}  // namespace

// ---------------------------------------------------------------- evaluation

bool ActionDef::inWindow(int tagIndex, NetTime phase) const {
    if (tagIndex < 0 || tagIndex >= kMaxTags || !(tagMask & (uint64_t{1} << tagIndex))) return false;
    if (phase < 0 || phase >= length) return false;
    for (const ActionTrack& t : tracks) {
        if (t.tagIndex != tagIndex) continue;
        for (const PhaseRange& r : t.ranges) {
            if (phase < r.begin) break;  // sorted
            if (phase < r.end) return true;
        }
    }
    return false;
}

bool ActionDef::anyWindow(NetTime phase) const {
    if (phase < 0 || phase >= length) return false;
    for (const ActionTrack& t : tracks)
        for (const PhaseRange& r : t.ranges) {
            if (phase < r.begin) break;
            if (phase < r.end) return true;
        }
    return false;
}

bool ActionDef::nextWindow(int tagIndex, NetTime phase, PhaseRange& out) const {
    bool found = false;
    for (const ActionTrack& t : tracks) {
        if (t.tagIndex != tagIndex) continue;
        for (const PhaseRange& r : t.ranges)
            if (r.end > phase && (!found || r.begin < out.begin)) {
                out = r;
                found = true;
            }
    }
    return found;
}

RootMotionKey ActionDef::rootMotionAt(NetTime phase) const {
    if (rootMotion.empty()) return {phase, {}, 0.0f};
    if (phase <= rootMotion.front().time) return rootMotion.front();
    if (phase >= rootMotion.back().time) return rootMotion.back();
    auto it = std::upper_bound(rootMotion.begin(), rootMotion.end(), phase, [](NetTime p, const RootMotionKey& k) { return p < k.time; });
    const RootMotionKey& b = *it;
    const RootMotionKey& a = *(it - 1);
    const double f = fraction(a.time, b.time, phase);
    return {phase, lerpV(a.position, b.position, f), static_cast<float>(lerpD(a.yaw, b.yaw, f))};
}

void ActionDef::rootMotionDelta(NetTime p0, NetTime p1, Vec3& position, float& yaw) const {
    const RootMotionKey a = rootMotionAt(std::clamp<NetTime>(p0, 0, length));
    const RootMotionKey b = rootMotionAt(std::clamp<NetTime>(p1, 0, length));
    position = b.position - a.position;
    yaw = b.yaw - a.yaw;
}

const ActionVolume* ActionDef::volume(uint32_t nameHash) const {
    for (const ActionVolume& v : volumes)
        if (v.nameHash == nameHash) return &v;
    return nullptr;
}

bool ActionDef::sweep(uint32_t volumeHash, NetTime p0, NetTime p1, std::vector<Capsule>& out, uint32_t aimValue,
                      std::vector<NetTime>* phases) const {
    const ActionVolume* v = volume(volumeHash);
    if (!v) return false;
    if (v->samples.empty() || p1 < p0) return true;
    auto at = [&](NetTime p) -> Capsule {
        const auto& s = v->samples;
        if (p <= s.front().time) return {s.front().a, s.front().b, v->radius};
        if (p >= s.back().time) return {s.back().a, s.back().b, v->radius};
        auto it = std::upper_bound(s.begin(), s.end(), p, [](NetTime q, const VolumeSample& x) { return q < x.time; });
        const double f = fraction((it - 1)->time, it->time, p);
        return {lerpV((it - 1)->a, it->a, f), lerpV((it - 1)->b, it->b, f), v->radius};
    };
    // the start's aim: each bone of the chain turns about its joint, the capsule's ends (and the joints below) follow
    const bool aimed = aimValue != 0 && aim.enabled && !aim.samples.empty() && aim.bones() > 0;
    auto turned = [&](Capsule c, NetTime p) -> Capsule {
        if (!aimed) return c;
        float pitch = 0.0f, yaw = 0.0f;
        aim.anglesAt(aimValue, p, pitch, yaw);
        if (pitch == 0.0f && yaw == 0.0f) return c;
        Vec3 joints[kMaxAimBones];
        aim.jointsAt(p, joints);
        const int n = aim.bones();
        const Quat whole = quatFromYawPitchRoll(yaw, pitch);
        for (int i = 0; i < n; ++i) {
            const Quat r = slerp(Quat{}, whole, aim.weights[i]);
            c.a = joints[i] + rotate(r, c.a - joints[i]);
            c.b = joints[i] + rotate(r, c.b - joints[i]);
            for (int k = i + 1; k < n; ++k) joints[k] = joints[i] + rotate(r, joints[k] - joints[i]);
        }
        return c;
    };
    // the two ends, and every sample in between: consecutive capsules form the swept volume
    out.push_back(turned(at(p0), p0));
    if (phases) phases->push_back(p0);
    for (const VolumeSample& s : v->samples)
        if (s.time > p0 && s.time < p1) {
            out.push_back(turned({s.a, s.b, v->radius}, s.time));
            if (phases) phases->push_back(s.time);
        }
    if (p1 > p0) {
        out.push_back(turned(at(p1), p1));
        if (phases) phases->push_back(p1);
    }
    return true;
}

float ActionAim::weightAt(NetTime phase) const {
    if (!enabled || phase < range.begin || phase > range.end) return 0.0f;
    double w = 1.0;
    if (blend > 0) w = std::min(fraction(0, blend, phase - range.begin), fraction(0, blend, range.end - phase));
    w = std::clamp(w, 0.0, 1.0);
    return static_cast<float>(w * w * (3.0 - 2.0 * w));
}

void ActionAim::anglesAt(uint32_t value, NetTime phase, float& pitch, float& yaw) const {
    unpackAim(value, pitch, yaw);
    const float w = weightAt(phase);
    pitch = std::clamp(pitch, pitchMin, pitchMax) * w;
    yaw = std::clamp(yaw, yawMin, yawMax) * w;
}

bool ActionAim::jointsAt(NetTime p, Vec3 (&out)[kMaxAimBones]) const {
    if (samples.empty()) return false;
    const AimSample* a = &samples.front();
    const AimSample* b = a;
    double f = 0.0;
    if (p >= samples.back().time) {
        a = b = &samples.back();
    } else if (p > samples.front().time) {
        auto it = std::upper_bound(samples.begin(), samples.end(), p, [](NetTime q, const AimSample& x) { return q < x.time; });
        a = &*(it - 1);
        b = &*it;
        f = fraction(a->time, b->time, p);
    }
    for (int i = 0; i < kMaxAimBones; ++i) out[i] = lerpV(a->joints[i], b->joints[i], f);
    return true;
}

uint32_t packAim(float pitch, float yaw) {
    auto q = [](float a) {
        const long v = std::lround(std::clamp(a, -3.2767f, 3.2767f) * 10000.0f);
        return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(v)));
    };
    return q(pitch) | (q(yaw) << 16);
}

void unpackAim(uint32_t aim, float& pitch, float& yaw) {
    pitch = static_cast<float>(static_cast<int16_t>(aim & 0xFFFFu)) / 10000.0f;
    yaw = static_cast<float>(static_cast<int16_t>(aim >> 16)) / 10000.0f;
}

void ActionDef::resolveTags(std::span<const std::string> projectTags) {
    tagMask = 0;
    for (ActionTrack& t : tracks) {
        t.tagIndex = -1;
        for (size_t i = 0; i < projectTags.size() && i < static_cast<size_t>(kMaxTags); ++i)
            if (projectTags[i] == t.tag) {
                t.tagIndex = static_cast<int>(i);
                break;
            }
        if (t.tagIndex >= 0 && !t.ranges.empty()) tagMask |= uint64_t{1} << t.tagIndex;
    }
}

float paramDirection(uint32_t param) { return proto::yawValue(static_cast<uint16_t>(param & 0xFFFFu)); }

uint32_t directionParam(float yaw, uint16_t extra) { return static_cast<uint32_t>(proto::quantizeYaw(yaw)) | (static_cast<uint32_t>(extra) << 16); }

const char* directionName(ActionDrive::Direction d) {
    switch (d) {
        case ActionDrive::Direction::Param: return "param";
        case ActionDrive::Direction::Start: return "start";
        case ActionDrive::Direction::Facing: return "facing";
        case ActionDrive::Direction::World: return "world";
    }
    return "start";
}

// ---------------------------------------------------------------- JSON

namespace {

void parseDrive(const json& j, NetTime length, ActionDrive& d) {
    d = ActionDrive{};
    d.enabled = j.value("mode", std::string("controller")) == "controller";
    d.range = {0, length};
    if (auto r = j.find("range"); r != j.end() && r->is_array() && r->size() >= 2) {
        d.range.begin = std::clamp<NetTime>(seconds((*r)[0]), 0, length);
        d.range.end = std::clamp<NetTime>(seconds((*r)[1]), 0, length);
        if (d.range.end < d.range.begin) std::swap(d.range.begin, d.range.end);
    }
    d.horizontal = j.value("horizontal", std::string("curve")) == "curve";
    d.vertical = j.value("vertical", std::string("none")) == "curve";
    d.gravity = std::max(0.0f, j.value("gravity", 1.0f));
    d.control = std::clamp(j.value("control", 0.0f), 0.0f, 1.0f);
    d.jump = j.value("jump", false);
    const std::string dir = j.value("direction", std::string("start"));
    d.direction = dir == "param" ? ActionDrive::Direction::Param
                  : dir == "facing" ? ActionDrive::Direction::Facing
                  : dir == "world" ? ActionDrive::Direction::World
                                   : ActionDrive::Direction::Start;
    if (auto im = j.find("impulses"); im != j.end() && im->is_array())
        for (const json& ij : *im) {
            if (!ij.is_object()) continue;
            ActionImpulse impulse;
            impulse.time = std::clamp<NetTime>(seconds(ij.value("time", json(0.0))), 0, length);
            if (auto v = ij.find("velocity"); v != ij.end()) impulse.velocity = vec3(*v, 0);
            impulse.set = ij.value("set", false);
            d.impulses.push_back(impulse);
        }
    std::stable_sort(d.impulses.begin(), d.impulses.end(), [](const ActionImpulse& a, const ActionImpulse& b) { return a.time < b.time; });
}

json driveToJson(const ActionDrive& d) {
    auto sec = [](NetTime t) { return netTimeToSeconds(t); };
    json impulses = json::array();
    for (const ActionImpulse& i : d.impulses) {
        json ij = {{"time", sec(i.time)}, {"velocity", {i.velocity.x, i.velocity.y, i.velocity.z}}};
        if (i.set) ij["set"] = true;
        impulses.push_back(ij);
    }
    return {{"mode", d.enabled ? "controller" : "none"},
            {"range", {sec(d.range.begin), sec(d.range.end)}},
            {"horizontal", d.horizontal ? "curve" : "none"},
            {"vertical", d.vertical ? "curve" : "none"},
            {"gravity", d.gravity},
            {"control", d.control},
            {"jump", d.jump},
            {"direction", directionName(d.direction)},
            {"impulses", impulses}};
}

void parseAim(const json& j, NetTime length, ActionAim& a) {
    a = ActionAim{};
    if (auto c = j.find("chain"); c != j.end() && c->is_array())
        for (const json& b : *c)
            if (b.is_string() && a.chain.size() < static_cast<size_t>(kMaxAimBones)) a.chain.push_back(b.get<std::string>());
    a.enabled = !a.chain.empty();
    const int n = a.bones();
    bool given = false;
    if (auto w = j.find("weights"); w != j.end() && w->is_array())
        for (int i = 0; i < n && i < static_cast<int>(w->size()); ++i)
            if ((*w)[static_cast<size_t>(i)].is_number()) a.weights[i] = (*w)[static_cast<size_t>(i)].get<float>(), given = true;
    if (!given)
        for (int i = 0; i < n; ++i) a.weights[i] = 1.0f / static_cast<float>(n);
    auto limits = [&](const char* key, float& lo, float& hi) {
        if (auto r = j.find(key); r != j.end() && r->is_array() && r->size() >= 2 && (*r)[0].is_number() && (*r)[1].is_number()) {
            lo = (*r)[0].get<float>();
            hi = (*r)[1].get<float>();
            if (hi < lo) std::swap(lo, hi);
        }
    };
    limits("pitch", a.pitchMin, a.pitchMax);
    limits("yaw", a.yawMin, a.yawMax);
    a.range = {0, length};
    if (auto r = j.find("range"); r != j.end() && r->is_array() && r->size() >= 2) {
        a.range.begin = std::clamp<NetTime>(seconds((*r)[0]), 0, length);
        a.range.end = std::clamp<NetTime>(seconds((*r)[1]), 0, length);
        if (a.range.end < a.range.begin) std::swap(a.range.begin, a.range.end);
    }
    a.blend = std::clamp<NetTime>(seconds(j.value("blend", json(0.0))), 0, (a.range.end - a.range.begin) / 2);
}

json aimToJson(const ActionAim& a) {
    auto sec = [](NetTime t) { return netTimeToSeconds(t); };
    json weights = json::array();
    for (int i = 0; i < a.bones(); ++i) weights.push_back(a.weights[i]);
    return {{"chain", a.chain},
            {"weights", weights},
            {"pitch", {a.pitchMin, a.pitchMax}},
            {"yaw", {a.yawMin, a.yawMax}},
            {"range", {sec(a.range.begin), sec(a.range.end)}},
            {"blend", sec(a.blend)}};
}

}  // namespace

bool parseActionJson(const json& j, ActionDef& out, std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    if (!j.is_object()) return fail("an action is a JSON object");
    ActionDef d;
    d.length = seconds(j.value("length", json(1.0)));
    if (d.length <= 0) return fail("length must be above 0");
    if (auto c = j.find("clip"); c != j.end() && c->is_object()) {
        const std::string asset = c->value("asset", std::string());
        d.clip = asset.empty() ? 0 : std::strtoull(asset.c_str(), nullptr, 16);
        d.clipName = c->value("name", std::string());
        d.clipSpeed = c->value("speed", 1.0f);
        if (!(d.clipSpeed > 0.0f)) d.clipSpeed = 1.0f;
        d.clipMask = c->value("mask", std::string());
    }
    d.priority = j.value("priority", 0);
    if (auto t = j.find("tracks"); t != j.end() && t->is_array())
        for (const json& tj : *t) {
            ActionTrack track;
            track.tag = tj.value("tag", std::string());
            if (track.tag.empty()) continue;
            if (auto r = tj.find("ranges"); r != tj.end() && r->is_array())
                for (const json& rj : *r)
                    if (rj.is_array() && rj.size() >= 2) {
                        PhaseRange range{std::clamp<NetTime>(seconds(rj[0]), 0, d.length), std::clamp<NetTime>(seconds(rj[1]), 0, d.length)};
                        if (range.end > range.begin) track.ranges.push_back(range);
                    }
            std::sort(track.ranges.begin(), track.ranges.end(), [](const PhaseRange& a, const PhaseRange& b) { return a.begin < b.begin; });
            // overlapping ranges become one
            std::vector<PhaseRange> merged;
            for (const PhaseRange& r : track.ranges) {
                if (!merged.empty() && r.begin <= merged.back().end) merged.back().end = std::max(merged.back().end, r.end);
                else merged.push_back(r);
            }
            track.ranges = std::move(merged);
            // the same tag twice: one track
            auto same = std::find_if(d.tracks.begin(), d.tracks.end(), [&](const ActionTrack& x) { return x.tag == track.tag; });
            if (same != d.tracks.end()) {
                same->ranges.insert(same->ranges.end(), track.ranges.begin(), track.ranges.end());
                std::sort(same->ranges.begin(), same->ranges.end(), [](const PhaseRange& a, const PhaseRange& b) { return a.begin < b.begin; });
            } else {
                d.tracks.push_back(std::move(track));
            }
        }
    if (auto e = j.find("events"); e != j.end() && e->is_array())
        for (const json& ej : *e) {
            ActionEventDef ev;
            ev.time = std::clamp<NetTime>(seconds(ej.value("time", json(0.0))), 0, d.length);
            ev.name = ej.value("name", std::string());
            if (ev.name.empty()) continue;
            ev.nameHash = fnv1a32(ev.name);
            ev.server = ej.value("server", false);
            if (auto p = ej.find("params"); p != ej.end() && p->is_object()) ev.params = p->dump();
            d.events.push_back(std::move(ev));
        }
    std::stable_sort(d.events.begin(), d.events.end(), [](const ActionEventDef& a, const ActionEventDef& b) { return a.time < b.time; });
    if (auto r = j.find("rootMotion"); r != j.end() && r->is_object()) {
        d.rootMotionBaked = r->value("source", std::string("none")) == "baked";
        if (auto k = r->find("keys"); k != r->end() && k->is_array())
            for (const json& kj : *k)
                if (kj.is_array() && kj.size() >= 5)
                    d.rootMotion.push_back({std::clamp<NetTime>(seconds(kj[0]), 0, d.length), vec3(kj, 1), kj[4].get<float>()});
        std::sort(d.rootMotion.begin(), d.rootMotion.end(), [](const RootMotionKey& a, const RootMotionKey& b) { return a.time < b.time; });
        if (auto dr = r->find("drive"); dr != r->end() && dr->is_object()) parseDrive(*dr, d.length, d.drive);
    }
    if (auto v = j.find("volumes"); v != j.end() && v->is_array())
        for (const json& vj : *v) {
            ActionVolume vol;
            vol.name = vj.value("name", std::string());
            if (vol.name.empty()) continue;
            vol.nameHash = fnv1a32(vol.name);
            vol.bone = vj.value("bone", std::string());
            vol.radius = std::max(0.0f, vj.value("radius", 0.05f));
            if (auto f = vj.find("from"); f != vj.end()) vol.from = vec3(*f, 0);
            if (auto t = vj.find("to"); t != vj.end()) vol.to = vec3(*t, 0);
            if (auto s = vj.find("samples"); s != vj.end() && s->is_array())
                for (const json& sj : *s)
                    if (sj.is_array() && sj.size() >= 7) vol.samples.push_back({std::clamp<NetTime>(seconds(sj[0]), 0, d.length), vec3(sj, 1), vec3(sj, 4)});
            std::sort(vol.samples.begin(), vol.samples.end(), [](const VolumeSample& a, const VolumeSample& b) { return a.time < b.time; });
            d.volumes.push_back(std::move(vol));
        }
    if (auto a = j.find("aim"); a != j.end() && a->is_object()) parseAim(*a, d.length, d.aim);
    out = std::move(d);
    return true;
}

json actionToJson(const ActionDef& d) {
    auto sec = [](NetTime t) { return netTimeToSeconds(t); };
    json j;
    j["version"] = 1;
    j["length"] = sec(d.length);
    if (d.clip) {
        char id[17];
        std::snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(d.clip));
        j["clip"] = {{"asset", id}, {"name", d.clipName}, {"speed", d.clipSpeed}};
        if (!d.clipMask.empty()) j["clip"]["mask"] = d.clipMask;
    }
    if (d.priority) j["priority"] = d.priority;
    json tracks = json::array();
    for (const ActionTrack& t : d.tracks) {
        json ranges = json::array();
        for (const PhaseRange& r : t.ranges) ranges.push_back({sec(r.begin), sec(r.end)});
        tracks.push_back({{"tag", t.tag}, {"ranges", ranges}});
    }
    j["tracks"] = tracks;
    json events = json::array();
    for (const ActionEventDef& e : d.events) {
        json ej = {{"time", sec(e.time)}, {"name", e.name}};
        if (e.server) ej["server"] = true;
        if (!e.params.empty()) ej["params"] = json::parse(e.params, nullptr, false);
        events.push_back(ej);
    }
    j["events"] = events;
    if (!d.rootMotion.empty() || d.rootMotionBaked || d.drive.enabled) {
        json keys = json::array();
        for (const RootMotionKey& k : d.rootMotion) keys.push_back({sec(k.time), k.position.x, k.position.y, k.position.z, k.yaw});
        j["rootMotion"] = {{"source", d.rootMotionBaked ? "baked" : (d.rootMotion.empty() ? "none" : "manual")}, {"keys", keys}};
        if (d.drive.enabled) j["rootMotion"]["drive"] = driveToJson(d.drive);
    }
    json volumes = json::array();
    for (const ActionVolume& v : d.volumes) {
        json samples = json::array();
        for (const VolumeSample& s : v.samples) samples.push_back({sec(s.time), s.a.x, s.a.y, s.a.z, s.b.x, s.b.y, s.b.z});
        volumes.push_back({{"name", v.name},
                           {"bone", v.bone},
                           {"radius", v.radius},
                           {"from", {v.from.x, v.from.y, v.from.z}},
                           {"to", {v.to.x, v.to.y, v.to.z}},
                           {"samples", samples}});
    }
    if (!volumes.empty()) j["volumes"] = volumes;
    if (d.aim.enabled) j["aim"] = aimToJson(d.aim);
    return j;
}

// ---------------------------------------------------------------- compiled file

namespace {
constexpr char kMagic[4] = {'M', 'E', 'A', 'C'};

struct Out {
    std::vector<uint8_t> bytes;
    template <class T>
    void pod(const T& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        bytes.insert(bytes.end(), p, p + sizeof(T));
    }
    void str(const std::string& s) {
        pod(static_cast<uint32_t>(s.size()));
        bytes.insert(bytes.end(), s.begin(), s.end());
    }
};
struct In {
    const std::vector<uint8_t>& bytes;
    size_t at = 0;
    bool ok = true;
    template <class T>
    T pod() {
        T v{};
        if (at + sizeof(T) > bytes.size()) {
            ok = false;
            return v;
        }
        std::memcpy(&v, bytes.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    std::string str() {
        const uint32_t n = pod<uint32_t>();
        if (!ok || at + n > bytes.size() || n > (1u << 20)) {
            ok = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(bytes.data() + at), n);
        at += n;
        return s;
    }
    uint32_t count(uint32_t max) {
        const uint32_t n = pod<uint32_t>();
        if (n > max) ok = false;
        return ok ? n : 0;
    }
};
}  // namespace

bool writeActionFile(const std::filesystem::path& file, const ActionDef& d, std::string* error) {
    Out o;
    o.bytes.insert(o.bytes.end(), kMagic, kMagic + 4);
    o.pod(kActionFileVersion);
    o.pod(d.length);
    o.pod(d.clip);
    o.str(d.clipName);
    o.pod(d.clipSpeed);
    o.str(d.clipMask);
    o.pod(d.priority);
    o.pod(static_cast<uint32_t>(d.tracks.size()));
    for (const ActionTrack& t : d.tracks) {
        o.str(t.tag);
        o.pod(static_cast<uint32_t>(t.ranges.size()));
        for (const PhaseRange& r : t.ranges) o.pod(r);
    }
    o.pod(static_cast<uint32_t>(d.events.size()));
    for (const ActionEventDef& e : d.events) {
        o.pod(e.time);
        o.str(e.name);
        o.pod(static_cast<uint8_t>(e.server ? 1 : 0));
        o.str(e.params);
    }
    o.pod(static_cast<uint8_t>(d.rootMotionBaked ? 1 : 0));
    o.pod(static_cast<uint32_t>(d.rootMotion.size()));
    for (const RootMotionKey& k : d.rootMotion) o.pod(k);
    o.pod(static_cast<uint32_t>(d.volumes.size()));
    for (const ActionVolume& v : d.volumes) {
        o.str(v.name);
        o.str(v.bone);
        o.pod(v.radius);
        o.pod(v.from);
        o.pod(v.to);
        o.pod(static_cast<uint32_t>(v.samples.size()));
        for (const VolumeSample& s : v.samples) o.pod(s);
    }
    // 3: the drive
    const ActionDrive& dr = d.drive;
    o.pod(static_cast<uint8_t>(dr.enabled ? 1 : 0));
    o.pod(dr.range);
    o.pod(static_cast<uint8_t>((dr.horizontal ? 1 : 0) | (dr.vertical ? 2 : 0) | (dr.jump ? 4 : 0)));
    o.pod(dr.gravity);
    o.pod(dr.control);
    o.pod(static_cast<uint8_t>(dr.direction));
    o.pod(static_cast<uint32_t>(dr.impulses.size()));
    for (const ActionImpulse& i : dr.impulses) {
        o.pod(i.time);
        o.pod(i.velocity);
        o.pod(static_cast<uint8_t>(i.set ? 1 : 0));
    }
    // 4: the aim
    const ActionAim& a = d.aim;
    o.pod(static_cast<uint8_t>(a.enabled ? 1 : 0));
    o.pod(static_cast<uint32_t>(a.chain.size()));
    for (const std::string& b : a.chain) o.str(b);
    o.pod(a.weights);
    o.pod(a.pitchMin);
    o.pod(a.pitchMax);
    o.pod(a.yawMin);
    o.pod(a.yawMax);
    o.pod(a.range);
    o.pod(a.blend);
    o.pod(static_cast<uint32_t>(a.samples.size()));
    for (const AimSample& sample : a.samples) o.pod(sample);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path tmp = file.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            if (error) *error = "cannot write " + tmp.string();
            return false;
        }
        f.write(reinterpret_cast<const char*>(o.bytes.data()), static_cast<std::streamsize>(o.bytes.size()));
        if (!f) {
            if (error) *error = "cannot write " + tmp.string();
            return false;
        }
    }
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        if (error) *error = "cannot write " + file.string() + ": " + ec.message();
        return false;
    }
    return true;
}

bool readActionFile(const std::filesystem::path& file, ActionDef& out, std::string* error) {
    vfs::IStream f(file);
    if (!f) {
        if (error) *error = "cannot read " + file.string();
        return false;
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() < 8 || std::memcmp(bytes.data(), kMagic, 4) != 0) {
        if (error) *error = file.string() + ": not a compiled action";
        return false;
    }
    In in{bytes, 4};
    const uint32_t version = in.pod<uint32_t>();
    if (version != kActionFileVersion) {
        if (error) *error = file.string() + ": compiled by another version (import it again)";
        return false;
    }
    ActionDef d;
    d.length = in.pod<NetTime>();
    d.clip = in.pod<uint64_t>();
    d.clipName = in.str();
    d.clipSpeed = in.pod<float>();
    d.clipMask = in.str();
    d.priority = in.pod<int32_t>();
    d.tracks.resize(in.count(1024));
    for (ActionTrack& t : d.tracks) {
        t.tag = in.str();
        t.ranges.resize(in.count(1 << 16));
        for (PhaseRange& r : t.ranges) r = in.pod<PhaseRange>();
    }
    d.events.resize(in.count(1 << 16));
    for (ActionEventDef& e : d.events) {
        e.time = in.pod<NetTime>();
        e.name = in.str();
        e.nameHash = fnv1a32(e.name);
        e.server = in.pod<uint8_t>() != 0;
        e.params = in.str();
    }
    d.rootMotionBaked = in.pod<uint8_t>() != 0;
    d.rootMotion.resize(in.count(1 << 20));
    for (RootMotionKey& k : d.rootMotion) k = in.pod<RootMotionKey>();
    d.volumes.resize(in.count(1024));
    for (ActionVolume& v : d.volumes) {
        v.name = in.str();
        v.nameHash = fnv1a32(v.name);
        v.bone = in.str();
        v.radius = in.pod<float>();
        v.from = in.pod<Vec3>();
        v.to = in.pod<Vec3>();
        v.samples.resize(in.count(1 << 20));
        for (VolumeSample& s : v.samples) s = in.pod<VolumeSample>();
    }
    ActionDrive& dr = d.drive;
    dr.enabled = in.pod<uint8_t>() != 0;
    dr.range = in.pod<PhaseRange>();
    const uint8_t driveFlags = in.pod<uint8_t>();
    dr.horizontal = (driveFlags & 1) != 0;
    dr.vertical = (driveFlags & 2) != 0;
    dr.jump = (driveFlags & 4) != 0;
    dr.gravity = in.pod<float>();
    dr.control = in.pod<float>();
    dr.direction = static_cast<ActionDrive::Direction>(std::min<uint8_t>(in.pod<uint8_t>(), 3));
    dr.impulses.resize(in.count(1024));
    for (ActionImpulse& i : dr.impulses) {
        i.time = in.pod<NetTime>();
        i.velocity = in.pod<Vec3>();
        i.set = in.pod<uint8_t>() != 0;
    }
    ActionAim& a = d.aim;
    a.enabled = in.pod<uint8_t>() != 0;
    a.chain.resize(in.count(kMaxAimBones));
    for (std::string& b : a.chain) b = in.str();
    for (float& w : a.weights) w = in.pod<float>();
    a.pitchMin = in.pod<float>();
    a.pitchMax = in.pod<float>();
    a.yawMin = in.pod<float>();
    a.yawMax = in.pod<float>();
    a.range = in.pod<PhaseRange>();
    a.blend = in.pod<NetTime>();
    a.samples.resize(in.count(1 << 20));
    for (AimSample& sample : a.samples) sample = in.pod<AimSample>();
    if (!in.ok) {
        if (error) *error = file.string() + ": damaged compiled action";
        return false;
    }
    out = std::move(d);
    return true;
}

}  // namespace me::actions
