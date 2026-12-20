#include "me/animation/Bvh.h"
#include "me/core/VirtualFiles.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

namespace me::anim {

namespace {

enum class Channel : uint8_t { Xpos, Ypos, Zpos, Xrot, Yrot, Zrot };

struct Joint {
    std::string name;
    int parent = -1;
    Vec3 offset;
    std::vector<Channel> channels;
    size_t firstValue = 0;  // where its channels start in a frame's values
};

// A tokenizer over whitespace (BVH has no strings with spaces except joint names, which are one word).
class Tokens {
public:
    explicit Tokens(std::string_view text) : text_(text) {}
    std::string_view next() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        const size_t start = pos_;
        while (pos_ < text_.size() && !std::isspace(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        return text_.substr(start, pos_ - start);
    }
    bool number(float& out) {
        const std::string_view t = next();
        if (t.empty()) return false;
        const std::string s(t);
        char* end = nullptr;
        out = std::strtof(s.c_str(), &end);
        return end && *end == 0;
    }
    bool done() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        return pos_ >= text_.size();
    }

private:
    std::string_view text_;
    size_t pos_ = 0;
};

Quat axisRotation(Channel c, float degrees) {
    const float r = degrees * 0.0174532925f;
    switch (c) {
        case Channel::Xrot: return axisAngle({1, 0, 0}, r);
        case Channel::Yrot: return axisAngle({0, 1, 0}, r);
        default: return axisAngle({0, 0, 1}, r);
    }
}

}  // namespace

bool parseBvh(std::string_view text, const BvhSettings& settings, BvhResult& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = "BVH: " + why;
        return false;
    };
    Tokens tk(text);
    if (tk.next() != "HIERARCHY") return fail("no HIERARCHY");
    std::vector<Joint> joints;
    std::vector<int> stack;  // open joints
    size_t values = 0;
    int endSites = 0;
    for (;;) {
        const std::string_view t = tk.next();
        if (t.empty()) return fail("the file ends inside the hierarchy");
        if (t == "MOTION") break;
        if (t == "ROOT" || t == "JOINT" || t == "End") {
            Joint j;
            if (t == "End") {
                tk.next();  // "Site"
                j.name = (stack.empty() ? std::string("End") : joints[static_cast<size_t>(stack.back())].name) + "_End";
                ++endSites;
            } else {
                j.name = std::string(tk.next());
            }
            j.parent = stack.empty() ? -1 : stack.back();
            if (tk.next() != "{") return fail("'{' expected after " + j.name);
            joints.push_back(std::move(j));
            stack.push_back(static_cast<int>(joints.size()) - 1);
            continue;
        }
        if (t == "OFFSET") {
            if (stack.empty()) return fail("OFFSET outside a joint");
            Vec3& o = joints[static_cast<size_t>(stack.back())].offset;
            if (!tk.number(o.x) || !tk.number(o.y) || !tk.number(o.z)) return fail("a bad OFFSET");
            continue;
        }
        if (t == "CHANNELS") {
            if (stack.empty()) return fail("CHANNELS outside a joint");
            float count = 0;
            if (!tk.number(count) || count < 0 || count > 6) return fail("a bad CHANNELS count");
            Joint& j = joints[static_cast<size_t>(stack.back())];
            j.firstValue = values;
            for (int i = 0; i < static_cast<int>(count); ++i) {
                const std::string_view c = tk.next();
                if (c == "Xposition") j.channels.push_back(Channel::Xpos);
                else if (c == "Yposition") j.channels.push_back(Channel::Ypos);
                else if (c == "Zposition") j.channels.push_back(Channel::Zpos);
                else if (c == "Xrotation") j.channels.push_back(Channel::Xrot);
                else if (c == "Yrotation") j.channels.push_back(Channel::Yrot);
                else if (c == "Zrotation") j.channels.push_back(Channel::Zrot);
                else return fail("unknown channel " + std::string(c));
            }
            values += j.channels.size();
            continue;
        }
        if (t == "}") {
            if (stack.empty()) return fail("an unmatched '}'");
            stack.pop_back();
            continue;
        }
        return fail("unexpected '" + std::string(t) + "'");
    }
    if (joints.empty()) return fail("no joints");
    if (tk.next() != "Frames:") return fail("'Frames:' expected");
    float frames = 0, frameTime = 0;
    if (!tk.number(frames) || frames < 1) return fail("a bad frame count");
    if (tk.next() != "Frame" || tk.next() != "Time:" || !tk.number(frameTime) || !(frameTime > 0)) return fail("a bad 'Frame Time:'");
    const size_t frameCount = static_cast<size_t>(frames);
    std::vector<float> data(frameCount * values);
    for (float& v : data)
        if (!tk.number(v)) return fail("the motion has fewer values than its channels need");

    // the skeleton: offsets in meters, no rotation (or a frame's pose)
    const float s = settings.scale;
    std::vector<int> boneOf(joints.size(), -1);
    Skeleton& skel = out.skeleton;
    skel = Skeleton{};
    for (size_t i = 0; i < joints.size(); ++i) {
        const Joint& j = joints[i];
        const bool end = j.channels.empty() && j.name.size() > 4 && j.name.ends_with("_End");
        if (end && !settings.endSites) continue;
        Bone b;
        b.name = j.name;
        b.nameHash = nameHash(b.name);
        b.parent = j.parent >= 0 ? boneOf[static_cast<size_t>(j.parent)] : -1;
        b.rest.translation = j.offset * s;
        boneOf[i] = static_cast<int>(skel.bones.size());
        skel.bones.push_back(std::move(b));
    }
    // a frame's local transform of a joint (position channels replace the offset)
    auto localAt = [&](size_t joint, size_t frame) {
        const Joint& j = joints[joint];
        BoneTransform t;
        t.translation = j.offset * s;
        Vec3 p = j.offset;
        bool moved = false;
        Quat q;
        for (size_t c = 0; c < j.channels.size(); ++c) {
            const float v = data[frame * values + j.firstValue + c];
            switch (j.channels[c]) {
                case Channel::Xpos: p.x = v, moved = true; break;
                case Channel::Ypos: p.y = v, moved = true; break;
                case Channel::Zpos: p.z = v, moved = true; break;
                default: q = normalize(q * axisRotation(j.channels[c], v)); break;  // in the file's order
            }
        }
        if (moved) t.translation = p * s;
        t.rotation = q;
        return t;
    };
    if (settings.restFrame >= 0 && static_cast<size_t>(settings.restFrame) < frameCount)
        for (size_t i = 0; i < joints.size(); ++i)
            if (boneOf[i] >= 0) skel.bones[static_cast<size_t>(boneOf[i])].rest = localAt(i, static_cast<size_t>(settings.restFrame));
    std::vector<BoneTransform> rest(skel.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = skel.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(skel, rest, model);
    for (size_t i = 0; i < skel.bones.size(); ++i) skel.bones[i].inverseBind = inverse(model[i]);

    // the clip, resampled
    AnimationClip& clip = out.clip;
    clip = AnimationClip{};
    clip.name = "Take";
    clip.nameHash = nameHash(clip.name);
    clip.duration = static_cast<float>(frameCount - 1) * frameTime;
    const float rate = settings.sampleRate >= 60.0f ? 60.0f : 30.0f;
    clip.frameCount = clip.duration > 0.0f ? std::max<uint32_t>(2, static_cast<uint32_t>(std::ceil(clip.duration * rate - 1e-3f)) + 1) : 1;
    clip.sampleRate = clip.duration > 0.0f ? static_cast<float>(clip.frameCount - 1) / clip.duration : rate;
    clip.flags = kClipLoop;
    for (size_t i = 0; i < joints.size(); ++i) {
        if (boneOf[i] < 0 || joints[i].channels.empty()) continue;
        AnimationTrack t;
        t.bone = joints[i].name;
        t.boneHash = nameHash(t.bone);
        bool moves = false;
        for (Channel c : joints[i].channels) moves = moves || c <= Channel::Zpos;
        for (uint32_t f = 0; f < clip.frameCount; ++f) {
            const float time = static_cast<float>(f) / clip.sampleRate;
            const float x = std::clamp(time / frameTime, 0.0f, static_cast<float>(frameCount - 1));
            const size_t f0 = static_cast<size_t>(x), f1 = std::min(f0 + 1, frameCount - 1);
            const float a = x - static_cast<float>(f0);
            const BoneTransform t0 = localAt(i, f0), t1 = localAt(i, f1);
            Quat q = nlerp(t0.rotation, t1.rotation, a);
            if (!t.rotations.empty() && dot(q, t.rotations.back()) < 0.0f) q = {-q.x, -q.y, -q.z, -q.w};
            t.rotations.push_back(q);
            if (moves) t.translations.push_back(lerp(t0.translation, t1.translation, a));
        }
        if (!moves) t.translations = {skel.bones[static_cast<size_t>(boneOf[i])].rest.translation};
        t.scales = {{1, 1, 1}};
        clip.tracks.push_back(std::move(t));
    }
    out.fileFrames = static_cast<uint32_t>(frameCount);
    out.fileFrameTime = frameTime;
    (void)endSites;
    return true;
}

bool readBvh(const std::filesystem::path& path, const BvhSettings& settings, BvhResult& out, std::string* error) {
    vfs::IStream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (!parseBvh(text, settings, out, error)) {
        if (error) *error = path.filename().string() + ": " + *error;
        return false;
    }
    out.clip.name = path.stem().string();
    out.clip.nameHash = nameHash(out.clip.name);
    return true;
}

}  // namespace me::anim
