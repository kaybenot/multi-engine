#include "me/animation/ClipSequence.h"

#include <algorithm>
#include <cmath>

namespace me::anim {

std::vector<float> exitPoses(const ClipSource& clip) {
    std::vector<float> out;
    for (const ClipMarker& m : clip.markers)
        if (m.name == kExitPoseMarker) out.push_back(m.time);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<float> exitPoses(const AnimationClip& clip) {
    std::vector<float> out;
    for (const ClipMarker& m : clip.markers)
        if (m.name == kExitPoseMarker) out.push_back(m.time);
    std::sort(out.begin(), out.end());
    return out;
}

bool toggleExitPose(ClipSource& clip, float time, float snap) {
    for (size_t i = 0; i < clip.markers.size(); ++i) {
        if (clip.markers[i].name == kExitPoseMarker && std::fabs(clip.markers[i].time - time) <= snap) {
            clip.markers.erase(clip.markers.begin() + static_cast<std::ptrdiff_t>(i));
            return false;
        }
    }
    ClipMarker m;
    m.time = std::clamp(time, 0.0f, clip.length);
    m.name = kExitPoseMarker;
    m.nameHash = nameHash(m.name);
    const auto at = std::upper_bound(clip.markers.begin(), clip.markers.end(), m.time, [](float t, const ClipMarker& x) { return t < x.time; });
    clip.markers.insert(at, std::move(m));
    return true;
}

namespace {
float handOver(float length, const std::vector<float>& exits, float at) {
    if (at >= 0.0f) return std::min(at, length);
    return exits.empty() ? length : std::min(exits.front(), length);
}
}  // namespace

float handOverTime(const ClipSource& clip, float at) { return handOver(clip.length, exitPoses(clip), at); }
float handOverTime(const AnimationClip& clip, float at) { return handOver(clip.duration, exitPoses(clip), at); }

std::vector<SequenceStep> buildSequence(uint64_t id, const std::vector<std::pair<uint64_t, const ClipSource*>>& clips, size_t maxSteps) {
    auto source = [&](uint64_t c) -> const ClipSource* {
        for (const auto& [cid, src] : clips)
            if (cid == c) return src;
        return nullptr;
    };
    if (!source(id) || maxSteps == 0) return {};
    std::vector<uint64_t> chain{id};
    auto inChain = [&](uint64_t c) { return std::find(chain.begin(), chain.end(), c) != chain.end(); };
    // back: each clip's first follows link
    while (chain.size() < maxSteps) {
        const ClipSource* first = source(chain.front());
        if (first->follows.empty()) break;
        const uint64_t before = first->follows.front().clip;
        if (!source(before) || inChain(before)) break;
        chain.insert(chain.begin(), before);
    }
    // forward: the first clip that follows the last one
    while (chain.size() < maxSteps) {
        uint64_t next = 0;
        for (const auto& [cid, src] : clips) {
            if (!src || inChain(cid)) continue;
            if (std::any_of(src->follows.begin(), src->follows.end(), [&](const ClipFollow& f) { return f.clip == chain.back(); })) {
                next = cid;
                break;
            }
        }
        if (!next) break;
        chain.push_back(next);
    }
    std::vector<SequenceStep> steps;
    float start = 0.0f;
    for (size_t i = 0; i < chain.size(); ++i) {
        const ClipSource* src = source(chain[i]);
        SequenceStep s;
        s.clip = chain[i];
        s.name = src->name;
        s.length = src->length;
        s.start = start;
        s.handOver = src->length;
        if (i + 1 < chain.size()) {
            float at = -1.0f;
            for (const ClipFollow& f : source(chain[i + 1])->follows)
                if (f.clip == chain[i]) {
                    at = f.at;
                    break;
                }
            s.handOver = handOverTime(*src, at);
        }
        start += s.handOver;
        steps.push_back(std::move(s));
    }
    return steps;
}

float sequenceLength(const std::vector<SequenceStep>& steps) { return steps.empty() ? 0.0f : steps.back().start + steps.back().handOver; }

SequenceTime locateInSequence(const std::vector<SequenceStep>& steps, float time) {
    SequenceTime out;
    if (steps.empty()) return out;
    time = std::clamp(time, 0.0f, sequenceLength(steps));
    out.step = static_cast<int>(steps.size()) - 1;
    for (size_t i = 0; i + 1 < steps.size(); ++i)
        if (time < steps[i + 1].start) {
            out.step = static_cast<int>(i);
            break;
        }
    out.local = time - steps[static_cast<size_t>(out.step)].start;
    return out;
}

}  // namespace me::anim
