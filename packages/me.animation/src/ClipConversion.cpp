#include "me/animation/ClipConversion.h"

#include <cstring>

#include <nlohmann/json.hpp>

#include "me/core/Hash.h"

namespace me::anim {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

fs::path pathFromUtf8String(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string pathToUtf8String(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

uint64_t mixBytes(uint64_t h, const void* data, size_t size) {
    return fnv1a64(std::string_view(static_cast<const char*>(data), size), h);
}
template <class T>
uint64_t mixVector(uint64_t h, const std::vector<T>& v) {
    h = hashCombine(h, v.size());
    return v.empty() ? h : mixBytes(h, v.data(), v.size() * sizeof(T));
}

}  // namespace

bool convertsTakes(const json& meta) {
    if (!meta.is_object()) return true;
    const auto a = meta.find("animation");
    if (a == meta.end() || !a->is_object()) return true;
    const auto c = a->find("convert");
    return c == a->end() || !c->is_boolean() || c->get<bool>();
}

uint64_t takeHash(const AnimationClip& take) {
    uint64_t h = fnv1a64(take.name);
    h = mixBytes(h, &take.duration, sizeof take.duration);
    h = mixBytes(h, &take.sampleRate, sizeof take.sampleRate);
    h = hashCombine(h, take.frameCount);
    h = hashCombine(h, take.flags);
    h = mixBytes(h, &take.rootVelocity, sizeof take.rootVelocity);
    for (const AnimationTrack& t : take.tracks) {
        h = fnv1a64(t.bone, h);
        h = mixVector(h, t.translations);
        h = mixVector(h, t.rotations);
        h = mixVector(h, t.scales);
    }
    for (const ClipEvent& e : take.events) {
        h = fnv1a64(e.name, h);
        h = mixBytes(h, &e.time, sizeof e.time);
    }
    for (const ClipMarker& m : take.markers) {
        h = fnv1a64(m.name, h);
        h = mixBytes(h, &m.time, sizeof m.time);
    }
    return h ? h : 1;
}

uint64_t clipContentHash(const ClipSource& clip) {
    ClipSource copy = clip;
    copy.source = {};
    copy.region = {};
    const uint64_t h = fnv1a64(copy.toJson().dump());
    return h ? h : 1;
}

bool clipEdited(const ClipSource& clip) { return clip.source.valid() && clip.source.clipHash != clipContentHash(clip); }

ClipSource convertTake(const AnimationClip& take, uint64_t model, const ReduceSettings& settings) {
    ClipSource clip = sourceFromClip(take);
    clip.name = take.name;
    reduceKeys(clip, settings);
    clip.source.model = model;
    clip.source.take = take.name;
    clip.source.takeHash = takeHash(take);
    clip.source.clipHash = clipContentHash(clip);
    return clip;
}

fs::path convertedFolder(const fs::path& modelFile) {
    fs::path stem = modelFile.stem();
    stem += " Animations";
    return modelFile.parent_path() / stem;
}

std::string takeFileName(const std::string& take) {
    std::string out;
    for (const char c : take) {
        const bool bad = c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
                         static_cast<unsigned char>(c) < 32;
        out.push_back(bad ? '_' : c);
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();  // Windows drops them
    return out.empty() ? std::string("Take") : out;
}

ConvertReport convertModelTakes(const fs::path& modelFile, uint64_t model, const AnimationClipSet& takes, AnimationClipSet& play,
                                const ReduceSettings& settings) {
    ConvertReport report;
    play = takes;
    if (takes.clips.empty()) return report;
    const fs::path folder = convertedFolder(modelFile);
    std::error_code ec;
    fs::create_directories(folder, ec);
    for (size_t i = 0; i < takes.clips.size(); ++i) {
        const AnimationClip& take = takes.clips[i];
        const fs::path file = folder / pathFromUtf8String(takeFileName(take.name) + ".clip");
        ClipSource clip;
        bool write = true;
        if (fs::exists(file, ec)) {
            ClipSource existing;
            std::string error;
            if (!readClipSource(file, existing, &error)) {
                report.warnings.push_back(take.name + ": " + error + " (the take plays as imported)");
                continue;
            }
            if (existing.source.model != model || existing.source.take != take.name) {
                report.warnings.push_back(take.name + ": " + pathToUtf8String(file.filename()) + " is not this take's clip (the take plays as imported)");
                continue;
            }
            const uint64_t hash = takeHash(take);
            if (clipEdited(existing)) {  // the user's keys stay
                clip = std::move(existing);
                ++report.kept;
                write = false;
                if (clip.source.takeHash != hash && clip.source.pendingTakeHash != hash) {
                    clip.source.pendingTakeHash = hash;
                    write = true;
                }
                if (clip.source.pendingTakeHash) ++report.stale;
            } else if (existing.source.takeHash == hash) {
                clip = std::move(existing);
                write = false;
            }
        }
        if (write && !clip.source.valid()) {
            clip = convertTake(take, model, settings);
            ++report.written;
        }
        if (write) {
            std::string error;
            if (!writeClipSource(file, clip, &error)) {
                report.warnings.push_back(take.name + ": " + error);
                continue;
            }
        }
        report.files.push_back(file);
        AnimationClip compiled;
        std::string error;
        if (!compileClip(clip, compiled, &error)) {
            report.warnings.push_back(take.name + ": " + error + " (the take plays as imported)");
            continue;
        }
        compiled.name = take.name;
        compiled.nameHash = take.nameHash;
        play.clips[i] = std::move(compiled);
    }
    return report;
}

bool patchModelClip(const fs::path& modelAnim, const std::string& take, AnimationClip compiled, std::string* error) {
    AnimationClipSet set;
    if (!readClips(modelAnim, set, ClipLoad::All, error)) return false;
    for (AnimationClip& c : set.clips)
        if (c.name == take) {
            const uint32_t hash = c.nameHash;
            c = std::move(compiled);
            c.name = take;
            c.nameHash = hash;
            return writeClips(modelAnim, set, error);
        }
    if (error) *error = "the model has no take '" + take + "'";
    return false;
}

}  // namespace me::anim
