#include "me/rendering/VfxEffect.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>

#include <nlohmann/json.hpp>

namespace me::vfx {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr uint32_t kMagic = 0x5846454Du;  // "MEFX"
constexpr uint32_t kVersion = 1;

const char* const kSpawnTypes[] = {"rate", "burst", "periodicBurst", "variableRate", "perDistance"};
const char* const kOutputKinds[] = {"quad", "mesh", "light", "strip"};

template <class E, size_t N>
E enumFrom(const json& j, const char* key, const char* const (&names)[N], E fallback) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return fallback;
    const std::string s = it->get<std::string>();
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<E>(i);
    return fallback;
}

json valueJson(const EffectValue& v) { return json{{"c", v.constant}, {"p", v.property}}; }
EffectValue valueFrom(const json& j) {
    EffectValue v;
    if (!j.is_object()) return v;
    const json c = j.value("c", json::array());
    for (size_t i = 0; i < 4 && i < c.size(); ++i) v.constant[i] = c[i].get<float>();
    v.property = j.value("p", -1);
    return v;
}
json vec3Json(Vec3 v) { return json::array({v.x, v.y, v.z}); }
Vec3 vec3From(const json& j, Vec3 fallback) {
    if (!j.is_array() || j.size() != 3) return fallback;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

// Blobs (SPIR-V, compiled shaders) follow the JSON header; the header refers to them by index.
struct BlobWriter {
    std::vector<std::vector<uint8_t>> blobs;
    int add(const void* data, size_t bytes) {
        const auto* p = static_cast<const uint8_t*>(data);
        blobs.emplace_back(p, p + bytes);
        return static_cast<int>(blobs.size()) - 1;
    }
    int spirv(const std::vector<uint32_t>& words) { return add(words.data(), words.size() * 4); }
    int shader(const CompiledShader& s) {
        blobs.push_back(serializeCompiledShader(s));
        return static_cast<int>(blobs.size()) - 1;
    }
};

float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

uint32_t hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

}  // namespace

int CompiledEffect::findProperty(const std::string& key) const {
    for (size_t i = 0; i < properties.size(); ++i)
        if (properties[i].name == key || properties[i].reference == key) return static_cast<int>(i);
    return -1;
}

bool CompiledEffect::useWebGpuStages() {
    if (!propertyShader.useWebGpuStages()) return false;
    for (EffectSystem& s : systems) {
        if (s.initWgsl.empty() || s.updateWgsl.empty()) return false;
        s.initSpirv = std::move(s.initWgsl);
        s.updateSpirv = std::move(s.updateWgsl);
        s.initWgsl.clear();
        s.updateWgsl.clear();
        for (EffectOutput& o : s.outputs)
            if (!o.shader.vertexSpirv.empty() && !o.shader.useWebGpuStages()) return false;
    }
    return true;
}

bool CompiledEffect::useCompatStages() {
    if (!propertyShader.useCompatStages()) return false;
    for (EffectSystem& s : systems) {
        if (s.initSpirvCompat.empty() || s.updateSpirvCompat.empty()) return false;
        s.initSpirv = std::move(s.initSpirvCompat);
        s.updateSpirv = std::move(s.updateSpirvCompat);
        s.initSpirvCompat.clear();
        s.updateSpirvCompat.clear();
        for (EffectOutput& o : s.outputs)
            if (!o.shader.vertexSpirv.empty() && !o.shader.useCompatStages()) return false;
    }
    return true;
}

// ------------------------------------------------------------------------------------ files

bool writeCompiledEffect(const fs::path& path, const CompiledEffect& effect, std::string* error) {
    BlobWriter blobs;
    json j;
    j["name"] = effect.name;
    j["uniformBytes"] = effect.uniformBytes;
    j["propertyShader"] = blobs.shader(effect.propertyShader);
    json systems = json::array();
    for (const EffectSystem& s : effect.systems) {
        json js;
        js["name"] = s.name;
        js["capacity"] = s.capacity;
        js["worldSpace"] = s.worldSpace;
        js["boundsCenter"] = vec3Json(s.boundsCenter);
        js["boundsSize"] = vec3Json(s.boundsSize);
        js["stride"] = s.stride;
        js["init"] = blobs.spirv(s.initSpirv);
        js["update"] = blobs.spirv(s.updateSpirv);
        if (!s.initSpirvCompat.empty()) {  // the Compat tier (optional: older files have none)
            js["initCompat"] = blobs.spirv(s.initSpirvCompat);
            js["updateCompat"] = blobs.spirv(s.updateSpirvCompat);
        }
        if (!s.initWgsl.empty()) {  // WebGPU (optional)
            js["initWgsl"] = blobs.spirv(s.initWgsl);
            js["updateWgsl"] = blobs.spirv(s.updateWgsl);
        }
        js["eventParent"] = s.eventParent;
        js["eventTargets"] = s.eventTargets;
        js["lights"] = s.lights;
        js["depthCollision"] = s.depthCollision;
        js["trailPoints"] = s.trailPoints;
        js["trailInterval"] = s.trailInterval;
        js["sampleMesh"] = s.sampleMesh;
        js["sampleEntity"] = s.sampleEntity;
        js["lodDistance"] = s.lodDistance;
        json spawners = json::array();
        for (const SpawnContext& c : s.spawners) {
            json jc;
            jc["start"] = c.startEvents;
            jc["stop"] = c.stopEvents;
            jc["duration"] = c.duration;
            jc["loops"] = c.loops;
            jc["delay"] = c.delay;
            json blocks = json::array();
            for (const SpawnBlock& b : c.blocks)
                blocks.push_back({{"type", kSpawnTypes[static_cast<size_t>(b.type)]}, {"a", valueJson(b.a)}, {"b", valueJson(b.b)}, {"c", valueJson(b.c)}});
            jc["blocks"] = std::move(blocks);
            spawners.push_back(std::move(jc));
        }
        js["spawners"] = std::move(spawners);
        json direct = json::array();
        for (const DirectEvent& d : s.directEvents) direct.push_back({{"name", d.name}, {"count", d.count}});
        js["directEvents"] = std::move(direct);
        json outputs = json::array();
        for (const EffectOutput& o : s.outputs) {
            json jo;
            jo["kind"] = kOutputKinds[static_cast<size_t>(o.kind)];
            jo["name"] = o.name;
            jo["mesh"] = AssetDatabase::idToString(o.mesh);
            jo["sort"] = o.sort;
            if (o.castShadows) jo["castShadows"] = true;
            jo["sceneDepth"] = o.sceneDepth;
            jo["sceneColor"] = o.sceneColor;
            jo["shader"] = o.kind == OutputKind::Light ? -1 : blobs.shader(o.shader);
            outputs.push_back(std::move(jo));
        }
        js["outputs"] = std::move(outputs);
        systems.push_back(std::move(js));
    }
    j["systems"] = std::move(systems);
    const std::string text = j.dump();

    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    u32(kMagic);
    u32(kVersion);
    u32(static_cast<uint32_t>(text.size()));
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    u32(static_cast<uint32_t>(blobs.blobs.size()));
    for (const auto& b : blobs.blobs) {
        u32(static_cast<uint32_t>(b.size()));
        out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    }
    if (!out && error) *error = "write failed: " + path.string();
    return static_cast<bool>(out);
}

bool readCompiledEffect(const fs::path& path, CompiledEffect& effect, std::string* error) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(in.tellg()));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    size_t at = 0;
    bool ok = true;
    auto u32 = [&]() -> uint32_t {
        uint32_t v = 0;
        if (at + 4 > bytes.size()) return ok = false, 0u;
        std::memcpy(&v, bytes.data() + at, 4);
        at += 4;
        return v;
    };
    auto fail = [&](const std::string& why) {
        if (error) *error = why + ": " + path.string();
        return false;
    };
    if (u32() != kMagic || u32() != kVersion) return fail("not a compiled effect (or an old version, reimport it)");
    const uint32_t textSize = u32();
    if (!ok || at + textSize > bytes.size()) return fail("truncated compiled effect");
    const std::string text(reinterpret_cast<const char*>(bytes.data() + at), textSize);
    at += textSize;
    std::vector<std::pair<size_t, size_t>> blobs;  // offset, size
    const uint32_t blobCount = u32();
    for (uint32_t i = 0; i < blobCount && ok; ++i) {
        const uint32_t size = u32();
        if (at + size > bytes.size()) return fail("truncated compiled effect");
        blobs.push_back({at, size});
        at += size;
    }
    if (!ok) return fail("truncated compiled effect");
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded()) return fail("broken compiled effect");

    auto spirv = [&](int index, std::vector<uint32_t>& out) {
        out.clear();
        if (index < 0 || index >= static_cast<int>(blobs.size())) return;
        out.resize(blobs[static_cast<size_t>(index)].second / 4);
        std::memcpy(out.data(), bytes.data() + blobs[static_cast<size_t>(index)].first, out.size() * 4);
    };
    auto shader = [&](int index, CompiledShader& out) {
        if (index < 0 || index >= static_cast<int>(blobs.size())) return false;
        return deserializeCompiledShader(bytes.data() + blobs[static_cast<size_t>(index)].first, blobs[static_cast<size_t>(index)].second, out);
    };

    effect = CompiledEffect{};
    effect.name = j.value("name", "");
    effect.uniformBytes = j.value("uniformBytes", 16u);
    if (!shader(j.value("propertyShader", -1), effect.propertyShader)) return fail("compiled effect without its property shader");
    effect.properties = effect.propertyShader.properties;
    for (const json& js : j.value("systems", json::array())) {
        EffectSystem s;
        s.name = js.value("name", "");
        s.capacity = std::clamp(js.value("capacity", 1024u), 1u, kMaxCapacity);
        s.worldSpace = js.value("worldSpace", false);
        s.boundsCenter = vec3From(js.value("boundsCenter", json()), s.boundsCenter);
        s.boundsSize = vec3From(js.value("boundsSize", json()), s.boundsSize);
        s.stride = std::max(2u, js.value("stride", 2u));
        spirv(js.value("init", -1), s.initSpirv);
        spirv(js.value("update", -1), s.updateSpirv);
        spirv(js.value("initCompat", -1), s.initSpirvCompat);
        spirv(js.value("updateCompat", -1), s.updateSpirvCompat);
        spirv(js.value("initWgsl", -1), s.initWgsl);
        spirv(js.value("updateWgsl", -1), s.updateWgsl);
        s.eventParent = js.value("eventParent", -1);
        s.eventTargets = js.value("eventTargets", std::vector<uint32_t>{});
        if (s.eventTargets.size() > kMaxEventTargets) s.eventTargets.resize(kMaxEventTargets);
        s.lights = js.value("lights", false);
        s.depthCollision = js.value("depthCollision", false);
        s.trailPoints = std::min(js.value("trailPoints", 0u), kMaxTrailPoints);
        s.trailInterval = js.value("trailInterval", 0.0f);
        s.sampleMesh = js.value("sampleMesh", uint64_t{0});
        s.sampleEntity = js.value("sampleEntity", false);
        s.lodDistance = std::max(js.value("lodDistance", 0.0f), 0.0f);
        for (const json& jc : js.value("spawners", json::array())) {
            SpawnContext c;
            c.startEvents = jc.value("start", std::vector<std::string>{"OnPlay"});
            c.stopEvents = jc.value("stop", std::vector<std::string>{"OnStop"});
            c.duration = jc.value("duration", 0.0f);
            c.loops = jc.value("loops", 0);
            c.delay = jc.value("delay", 0.0f);
            for (const json& jb : jc.value("blocks", json::array())) {
                SpawnBlock b;
                b.type = enumFrom(jb, "type", kSpawnTypes, SpawnBlockType::ConstantRate);
                b.a = valueFrom(jb.value("a", json()));
                b.b = valueFrom(jb.value("b", json()));
                b.c = valueFrom(jb.value("c", json()));
                c.blocks.push_back(b);
            }
            s.spawners.push_back(std::move(c));
        }
        for (const json& jd : js.value("directEvents", json::array())) s.directEvents.push_back({jd.value("name", ""), jd.value("count", 1u)});
        for (const json& jo : js.value("outputs", json::array())) {
            EffectOutput o;
            o.kind = enumFrom(jo, "kind", kOutputKinds, OutputKind::Quad);
            o.name = jo.value("name", "");
            o.mesh = AssetDatabase::idFromString(jo.value("mesh", ""));
            o.sort = jo.value("sort", false);
            o.castShadows = jo.value("castShadows", false);
            o.sceneDepth = jo.value("sceneDepth", false);
            o.sceneColor = jo.value("sceneColor", false);
            if (o.kind != OutputKind::Light && !shader(jo.value("shader", -1), o.shader)) return fail("broken output shader in compiled effect");
            if (s.outputs.size() < kMaxOutputs) s.outputs.push_back(std::move(o));
        }
        if (s.initSpirv.empty() || s.updateSpirv.empty()) return fail("compiled effect without simulation kernels");
        if (effect.systems.size() < kMaxSystems) effect.systems.push_back(std::move(s));
    }
    return true;
}

// ------------------------------------------------------------------------------------ overrides

PropertyOverrides parseOverrides(const char* text) {
    PropertyOverrides out;
    if (!text) return out;
    std::string_view s(text);
    while (!s.empty()) {
        const size_t end = s.find(';');
        std::string_view item = s.substr(0, end);
        s = end == std::string_view::npos ? std::string_view{} : s.substr(end + 1);
        const size_t eq = item.find('=');
        if (eq == std::string_view::npos || eq == 0) continue;
        std::string name(item.substr(0, eq));
        while (!name.empty() && name.back() == ' ') name.pop_back();
        while (!name.empty() && name.front() == ' ') name.erase(name.begin());
        std::array<float, 4> v{0, 0, 0, 0};
        std::string_view values = item.substr(eq + 1);
        for (int i = 0; i < 4 && !values.empty(); ++i) {
            while (!values.empty() && values.front() == ' ') values.remove_prefix(1);
            const size_t comma = values.find(',');
            const std::string_view number = values.substr(0, comma);
            float f = 0.0f;
            std::from_chars(number.data(), number.data() + number.size(), f);
            v[static_cast<size_t>(i)] = f;
            values = comma == std::string_view::npos ? std::string_view{} : values.substr(comma + 1);
        }
        if (!name.empty()) setOverride(out, name, v);
    }
    return out;
}

std::string formatOverrides(const PropertyOverrides& values) {
    std::string out;
    for (const auto& [name, v] : values) {
        if (!out.empty()) out += ';';
        out += name;
        out += '=';
        int last = 3;
        while (last > 0 && v[static_cast<size_t>(last)] == 0.0f) --last;
        for (int i = 0; i <= last; ++i) {
            if (i) out += ',';
            char buf[32];
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v[static_cast<size_t>(i)]);
            out.append(buf, p);
        }
    }
    return out;
}

void setOverride(PropertyOverrides& values, const std::string& name, std::array<float, 4> value) {
    for (auto& [n, v] : values)
        if (n == name) {
            v = value;
            return;
        }
    values.emplace_back(name, value);
}

void effectPropertyValues(const CompiledEffect& effect, const PropertyOverrides& overrides, std::vector<std::array<float, 4>>& out) {
    out.assign(effect.properties.size(), {0, 0, 0, 0});
    for (size_t i = 0; i < effect.properties.size(); ++i) out[i] = effect.properties[i].value;
    for (const auto& [name, v] : overrides) {
        const int i = effect.findProperty(name);
        if (i >= 0) out[static_cast<size_t>(i)] = v;
    }
    for (size_t i = 0; i < effect.properties.size(); ++i)
        if (effect.properties[i].type == ShaderPropertyType::Color && !effect.properties[i].hdr)
            for (int c = 0; c < 3; ++c) out[i][static_cast<size_t>(c)] = srgbToLinear(out[i][static_cast<size_t>(c)]);
}

float effectValue(const EffectValue& v, const std::vector<std::array<float, 4>>& values, int component) {
    const size_t c = static_cast<size_t>(std::clamp(component, 0, 3));
    if (v.property >= 0 && static_cast<size_t>(v.property) < values.size()) return values[static_cast<size_t>(v.property)][c];
    return v.constant[c];
}

// ------------------------------------------------------------------------------------ spawning

void Spawner::reset() { *this = Spawner{}; }

void Spawner::start() {
    active_ = true;
    finished_ = false;
    time_ = 0.0f;
    loop_ = 0;
    accumulator_ = 0.0f;
    variableTimer_ = 0.0f;
    bursts_.clear();
}

void Spawner::stop() { active_ = false; }

uint32_t Spawner::step(const SpawnContext& context, float dt, const std::vector<std::array<float, 4>>& values, float moved, uint32_t seed) {
    if (!active_ || dt < 0.0f) return 0;
    if (random_ == 1) random_ = hash(seed ^ 0x9e3779b9u) | 1u;
    auto value = [&](const EffectValue& v, int c = 0) { return effectValue(v, values, c); };
    if (bursts_.size() != context.blocks.size()) bursts_.assign(context.blocks.size(), 0);

    const float delay = std::max(context.delay, 0.0f);
    const float duration = context.duration;
    const float before = time_;
    time_ += dt;
    // time inside the loop (after the delay)
    const float t0 = before - delay, t1 = time_ - delay;
    double spawned = 0.0;
    if (t1 > 0.0f) {
        const float from = std::max(t0, 0.0f);
        float to = t1;
        if (duration > 0.0f) to = std::min(to, duration);
        const float span = std::max(to - from, 0.0f);
        for (size_t i = 0; i < context.blocks.size(); ++i) {
            const SpawnBlock& b = context.blocks[i];
            switch (b.type) {
                case SpawnBlockType::ConstantRate: accumulator_ += std::max(value(b.a), 0.0f) * span; break;
                case SpawnBlockType::VariableRate: {
                    variableTimer_ -= span;
                    if (variableTimer_ <= 0.0f) {
                        random_ = hash(random_);
                        const float r = static_cast<float>(random_ & 0xFFFFFF) / 16777216.0f;
                        variableRate_ = value(b.a) + (value(b.b) - value(b.a)) * r;
                        variableTimer_ = std::max(value(b.c), 0.01f);
                    }
                    accumulator_ += std::max(variableRate_, 0.0f) * span;
                    break;
                }
                case SpawnBlockType::SingleBurst:
                    if (bursts_[i] == 0 && t1 >= value(b.b) && (duration <= 0.0f || value(b.b) <= duration)) {
                        spawned += std::max(value(b.a), 0.0f);
                        bursts_[i] = 1;
                    }
                    break;
                case SpawnBlockType::PeriodicBurst: {
                    const float first = value(b.b), period = std::max(value(b.c), 0.01f);
                    // every burst whose time has come in this loop (at most a few per frame)
                    for (int guard = 0; guard < 64; ++guard) {
                        const float at = first + period * static_cast<float>(bursts_[i]);
                        if (at > t1 || (duration > 0.0f && at > duration)) break;
                        spawned += std::max(value(b.a), 0.0f);
                        ++bursts_[i];
                    }
                    break;
                }
                case SpawnBlockType::PerDistance:
                    if (span > 0.0f) accumulator_ += std::max(value(b.a), 0.0f) * std::max(moved, 0.0f);
                    break;
            }
        }
    }
    const float whole = std::floor(accumulator_);
    accumulator_ -= whole;
    spawned += whole;
    // next loop
    if (duration > 0.0f && time_ - delay >= duration) {
        ++loop_;
        if (context.loops > 0 && loop_ >= context.loops) {
            active_ = false;
            finished_ = true;
        } else {
            time_ = 0.0f;
            std::fill(bursts_.begin(), bursts_.end(), 0);
        }
    }
    return static_cast<uint32_t>(std::min(spawned, 1e7));
}

}  // namespace me::vfx
