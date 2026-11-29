// 3D previews for C# editor windows (MultiEngine.Editor.AnimationPreview in the package's C# assembly): a picture
// of models - posed by a clip at a time, with other models hung on their bones - that the window draws with one
// call, orbits with the mouse, and draws lines and capsules over (hit volumes, paths). The same PosePreview the
// Animation Preview window uses: its own SceneRenderer, rendered offscreen only in the frames it was drawn.
//
// A preview is a handle; C# calls come from a window's OnGui (the editor's main thread, inside its ImGui frame):
//   meAnimPreviewSetMotion(...)  pose a figure     meAnimPreviewLine / Capsule(...)  overlays of this frame
//   meAnimPreviewDraw(w, h)      the image at the cursor, then the overlays over it
// The package renders every preview drawn this frame in its renderOffscreen().
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "PosePreview.h"
#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationSystem.h"
#include "me/core/Export.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/editor/EditorContext.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

namespace {
using namespace me::anim;

struct ScriptPreview {
    PosePreview view;
    bool initTried = false;
    uint64_t drawnAt = 0;  // the frame it was last drawn in (g_frame)
    bool frameAll = false;  // the camera frames everything at the next draw that has the meshes' bounds

    struct Figure {
        uint64_t model = 0;
        std::shared_ptr<const Skeleton> skeleton;
        MotionSampler sampler;
        PreviewMotion motion;
        float time = 0.0f;
        Vec3 offset;
        std::vector<BoneTransform> pose;  // local; the rest pose until a motion is set
        std::vector<Mat34> bones;         // model space, of `pose`
    };
    std::vector<Figure> figures;

    // A model hung on a figure's bone the way Attachment does it (the bone's place and rotation without its scale,
    // then the local offset), or standing on its own (figure -1).
    struct Prop {
        uint64_t model = 0, material = 0;
        int figure = -1, bone = -1;
        Vec3 position;
        Quat rotation{0, 0, 0, 1};
    };
    std::vector<Prop> props;

    struct Line {
        Vec3 a, b;
        ImU32 color;
        float width;
    };
    std::vector<Line> lines;  // of this frame: drawn and forgotten by draw()
};

EditorContext* g_previewContext = nullptr;
std::unordered_map<int32_t, std::unique_ptr<ScriptPreview>>& previews() {
    static std::unordered_map<int32_t, std::unique_ptr<ScriptPreview>> all;
    return all;
}
int32_t g_nextPreview = 1;
uint64_t g_frame = 0;
// A preview nobody drew for this many frames gives its renderer back (a window closed without Dispose, or left
// behind by a script build); it is made again when it is drawn.
constexpr uint64_t kIdleFrames = 1800;

ScriptPreview* find(int32_t handle) {
    auto it = previews().find(handle);
    return it == previews().end() ? nullptr : it->second.get();
}

void restPose(ScriptPreview::Figure& f) {
    f.pose.clear();
    f.bones.clear();
    if (!f.skeleton) return;
    f.pose.resize(f.skeleton->bones.size());
    for (size_t i = 0; i < f.pose.size(); ++i) f.pose[i] = f.skeleton->bones[i].rest;
    localToModel(*f.skeleton, f.pose, f.bones);
}

// A bone's place and rotation in the preview (model space plus the figure's offset), without the bone's scale.
bool boneOf(const ScriptPreview::Figure& f, int bone, Vec3& position, Quat& rotation) {
    if (bone < 0 || static_cast<size_t>(bone) >= f.bones.size()) return false;
    const Mat34& m = f.bones[static_cast<size_t>(bone)];
    position = m.translation() + f.offset;
    float r[3][3];
    for (int col = 0; col < 3; ++col) {
        const float len = std::sqrt(m.m[0][col] * m.m[0][col] + m.m[1][col] * m.m[1][col] + m.m[2][col] * m.m[2][col]);
        for (int row = 0; row < 3; ++row) r[row][col] = len > 1e-8f ? m.m[row][col] / len : (row == col ? 1.0f : 0.0f);
    }
    rotation = quatFromMatrix(r);
    return true;
}

Mat34 matrixOf(Vec3 position, const Quat& rotation) {
    float r[3][3];
    rotationMatrix(rotation, r);
    Mat34 m;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) m.m[row][col] = r[row][col];
    }
    m.m[0][3] = position.x;
    m.m[1][3] = position.y;
    m.m[2][3] = position.z;
    return m;
}

// 0xRRGGBBAA as the caller gave it -> ImGui's color (the window's code picks its colors: overlays of its own data).
ImU32 colorOf(uint32_t rgba) {
    const float k = 1.0f / 255.0f;
    return ImGui::ColorConvertFloat4ToU32(ImVec4(static_cast<float>((rgba >> 24) & 0xff) * k, static_cast<float>((rgba >> 16) & 0xff) * k,
                                                 static_cast<float>((rgba >> 8) & 0xff) * k, static_cast<float>(rgba & 0xff) * k));
}

// The outline of a capsule as lines: a ring at each end, four lines along it and two half circles over each end.
void capsuleLines(std::vector<ScriptPreview::Line>& out, Vec3 a, Vec3 b, float radius, ImU32 color, float width) {
    Vec3 axis = b - a;
    const float length = std::sqrt(dot(axis, axis));
    axis = length > 1e-5f ? axis * (1.0f / length) : Vec3{0, 1, 0};
    const Vec3 helper = std::fabs(axis.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    const Vec3 u = normalize(cross(axis, helper));
    const Vec3 v = cross(axis, u);
    constexpr int kSegments = 16;
    constexpr float kTau = 6.2831853f;
    auto ring = [&](Vec3 center) {
        for (int i = 0; i < kSegments; ++i) {
            const float t0 = kTau * static_cast<float>(i) / kSegments, t1 = kTau * static_cast<float>(i + 1) / kSegments;
            out.push_back({center + (u * std::cos(t0) + v * std::sin(t0)) * radius, center + (u * std::cos(t1) + v * std::sin(t1)) * radius, color, width});
        }
    };
    ring(a);
    ring(b);
    for (const Vec3& side : {u, v, u * -1.0f, v * -1.0f}) out.push_back({a + side * radius, b + side * radius, color, width});
    // the caps: half circles in the planes (axis, u) and (axis, v), bulging away from the other end
    auto cap = [&](Vec3 center, Vec3 away, Vec3 side) {
        for (int i = 0; i < kSegments / 2; ++i) {
            const float t0 = kTau * 0.5f * static_cast<float>(i) / (kSegments / 2), t1 = kTau * 0.5f * static_cast<float>(i + 1) / (kSegments / 2);
            out.push_back({center + (side * std::cos(t0) + away * std::sin(t0)) * radius, center + (side * std::cos(t1) + away * std::sin(t1)) * radius, color, width});
        }
    };
    for (const Vec3& side : {u, v}) {
        cap(a, axis * -1.0f, side);
        cap(b, axis, side);
    }
}

// ---- a PNG without a library: stored (not compressed) deflate blocks; icons are small
uint32_t crc32Of(const uint8_t* data, size_t size, uint32_t crc = 0) {
    static uint32_t table[256];
    static bool made = false;
    if (!made) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        made = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xffu] ^ (crc >> 8);
    return ~crc;
}

void put32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void chunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
    put32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc32Of(out.data() + start, out.size() - start));
}

std::vector<uint8_t> encodePng(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height) {
    std::vector<uint8_t> raw;  // every row: filter 0, then its pixels
    raw.reserve((static_cast<size_t>(width) * 4 + 1) * height);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + static_cast<size_t>(y) * width * 4, rgba.begin() + static_cast<size_t>(y + 1) * width * 4);
    }
    std::vector<uint8_t> zlib{0x78, 0x01};
    uint32_t a = 1, b = 0;  // adler32
    for (size_t at = 0; at < raw.size() || at == 0;) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + n >= raw.size();
        zlib.push_back(last ? 1 : 0);
        zlib.push_back(static_cast<uint8_t>(n));
        zlib.push_back(static_cast<uint8_t>(n >> 8));
        zlib.push_back(static_cast<uint8_t>(~n));
        zlib.push_back(static_cast<uint8_t>((~n) >> 8));
        for (size_t i = 0; i < n; ++i) {
            const uint8_t byte = raw[at + i];
            zlib.push_back(byte);
            a = (a + byte) % 65521u;
            b = (b + a) % 65521u;
        }
        at += n;
        if (last) break;
    }
    put32(zlib, (b << 16) | a);

    std::vector<uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> header;
    put32(header, width);
    put32(header, height);
    header.insert(header.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA
    chunk(png, "IHDR", header);
    chunk(png, "IDAT", zlib);
    chunk(png, "IEND", {});
    return png;
}

// The middle square of a picture, scaled down to size x size (the average of the pixels each one covers; the color
// weighted by alpha, so transparent pixels leave no fringe of their color on the edges).
std::vector<uint8_t> squareScaled(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t size) {
    const uint32_t side = std::min(width, height);
    const uint32_t x0 = (width - side) / 2, y0 = (height - side) / 2;
    std::vector<uint8_t> out(static_cast<size_t>(size) * size * 4);
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const uint32_t sx0 = x0 + x * side / size, sx1 = std::max(sx0 + 1, x0 + (x + 1) * side / size);
            const uint32_t sy0 = y0 + y * side / size, sy1 = std::max(sy0 + 1, y0 + (y + 1) * side / size);
            uint64_t sum[3] = {0, 0, 0}, alpha = 0;
            uint32_t count = 0;
            for (uint32_t sy = sy0; sy < sy1 && sy < height; ++sy) {
                for (uint32_t sx = sx0; sx < sx1 && sx < width; ++sx) {
                    const uint8_t* p = &rgba[(static_cast<size_t>(sy) * width + sx) * 4];
                    for (int c = 0; c < 3; ++c) sum[c] += uint64_t{p[c]} * p[3];
                    alpha += p[3];
                    ++count;
                }
            }
            uint8_t* o = &out[(static_cast<size_t>(y) * size + x) * 4];
            for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>(alpha ? sum[c] / alpha : 0);
            o[3] = static_cast<uint8_t>(count ? alpha / count : 0);
        }
    }
    return out;
}

}  // namespace

// The animation package's editor part owns the previews: it renders them and drops them when it goes.
void setScriptPreviewContext(EditorContext* context) {
    g_previewContext = context;
    if (!context) previews().clear();
}

void renderScriptPreviews(rhi::CommandList& cmd, uint32_t frameIndex) {
    ++g_frame;
    for (auto& [handle, p] : previews()) {
        p->view.renderOffscreen(cmd, frameIndex);
        if (p->view.ready() && g_frame - p->drawnAt > kIdleFrames) {
            p->view.shutdown();
            p->initTried = false;
        }
    }
}

}  // namespace me::editor

using namespace me;
using namespace me::editor;

// A new preview: its handle (0: the editor's animation package is not running).
extern "C" ME_EXPORT int32_t meAnimPreviewCreate() {
    if (!g_previewContext) return 0;
    const int32_t handle = g_nextPreview++;
    previews()[handle] = std::make_unique<ScriptPreview>();
    return handle;
}

extern "C" ME_EXPORT void meAnimPreviewDestroy(int32_t handle) { previews().erase(handle); }

// Forgets the figures and what hangs on them.
extern "C" ME_EXPORT void meAnimPreviewClear(int32_t handle) {
    if (ScriptPreview* p = find(handle)) {
        p->figures.clear();
        p->props.clear();
    }
}

// A model to pose (a skinned one in its rest pose until meAnimPreviewSetMotion; a static one as it is): its index.
extern "C" ME_EXPORT int32_t meAnimPreviewAddFigure(int32_t handle, uint64_t model) {
    ScriptPreview* p = find(handle);
    if (!p || !model) return -1;
    ScriptPreview::Figure f;
    f.model = model;
    f.skeleton = anim::AnimationAssets::instance().skeleton(model);
    restPose(f);
    p->figures.push_back(std::move(f));
    return static_cast<int32_t>(p->figures.size() - 1);
}

// Poses a figure: `motion` is a model file (with `clip`: the clip's name, "" = its first), a .clip or a .blendtree,
// `time` in seconds of the clip. motion 0: the rest pose.
extern "C" ME_EXPORT void meAnimPreviewSetMotion(int32_t handle, int32_t figure, uint64_t motion, const char* clip, float time) {
    ScriptPreview* p = find(handle);
    if (!p || figure < 0 || static_cast<size_t>(figure) >= p->figures.size()) return;
    ScriptPreview::Figure& f = p->figures[static_cast<size_t>(figure)];
    if (!f.skeleton) return;
    const std::string name = clip ? clip : "";
    if (motion != f.motion.asset || name != f.motion.clip) {
        f.motion.asset = motion;
        f.motion.clip = name;
        f.sampler.bind(f.motion, f.skeleton);
    }
    f.time = time;
    if (motion && f.sampler.ready()) {
        f.sampler.sample(time, f.pose);
        localToModel(*f.skeleton, f.pose, f.bones);
    } else {
        restPose(f);
    }
}

extern "C" ME_EXPORT void meAnimPreviewSetOffset(int32_t handle, int32_t figure, float x, float y, float z) {
    ScriptPreview* p = find(handle);
    if (p && figure >= 0 && static_cast<size_t>(figure) < p->figures.size()) p->figures[static_cast<size_t>(figure)].offset = {x, y, z};
}

// A model on a figure's bone (as an Attachment with that bone: position3 / rotation4 xyzw are its local offset), or on
// its own at that place (figure -1). material 0: the importer's materials. Returns its index, -1: no such figure / bone.
extern "C" ME_EXPORT int32_t meAnimPreviewAttach(int32_t handle, uint64_t model, uint64_t material, int32_t figure, const char* bone,
                                                 const float* position3, const float* rotation4) {
    ScriptPreview* p = find(handle);
    if (!p || !model) return -1;
    ScriptPreview::Prop prop;
    prop.model = model;
    prop.material = material;
    if (figure >= 0) {
        if (static_cast<size_t>(figure) >= p->figures.size()) return -1;
        const ScriptPreview::Figure& f = p->figures[static_cast<size_t>(figure)];
        prop.figure = figure;
        if (bone && *bone) {
            prop.bone = f.skeleton ? f.skeleton->find(bone) : -1;
            if (prop.bone < 0) return -1;
        }
    }
    if (position3) prop.position = {position3[0], position3[1], position3[2]};
    if (rotation4) prop.rotation = normalize(Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]});
    p->props.push_back(prop);
    return static_cast<int32_t>(p->props.size() - 1);
}

// Where a bone of a figure is in its current pose (the preview's space; the rotation without the bone's scale).
extern "C" ME_EXPORT int32_t meAnimPreviewBone(int32_t handle, int32_t figure, const char* bone, float* position3, float* rotation4) {
    ScriptPreview* p = find(handle);
    if (!p || figure < 0 || static_cast<size_t>(figure) >= p->figures.size() || !bone) return 0;
    const ScriptPreview::Figure& f = p->figures[static_cast<size_t>(figure)];
    Vec3 position;
    Quat rotation;
    if (!f.skeleton || !boneOf(f, f.skeleton->find(bone), position, rotation)) return 0;
    if (position3) position3[0] = position.x, position3[1] = position.y, position3[2] = position.z;
    if (rotation4) rotation4[0] = rotation.x, rotation4[1] = rotation.y, rotation4[2] = rotation.z, rotation4[3] = rotation.w;
    return 1;
}

// Overlays of this frame, in the preview's space (meters): rgba = 0xRRGGBBAA, width in pixels.
extern "C" ME_EXPORT void meAnimPreviewLine(int32_t handle, const float* a3, const float* b3, uint32_t rgba, float width) {
    ScriptPreview* p = find(handle);
    if (p && a3 && b3) p->lines.push_back({{a3[0], a3[1], a3[2]}, {b3[0], b3[1], b3[2]}, colorOf(rgba), width});
}

extern "C" ME_EXPORT void meAnimPreviewCapsule(int32_t handle, const float* a3, const float* b3, float radius, uint32_t rgba, float width) {
    ScriptPreview* p = find(handle);
    if (p && a3 && b3) capsuleLines(p->lines, {a3[0], a3[1], a3[2]}, {b3[0], b3[1], b3[2]}, radius, colorOf(rgba), width);
}

// The camera looks at `center` from far enough to see a ball of `radius` around it.
extern "C" ME_EXPORT void meAnimPreviewFrame(int32_t handle, const float* center3, float radius) {
    ScriptPreview* p = find(handle);
    if (p && center3) p->view.frame({center3[0], center3[1], center3[2]}, radius);
}

// The camera frames everything the preview holds (as soon as the models are loaded: at one of the next draws).
extern "C" ME_EXPORT void meAnimPreviewFrameAll(int32_t handle) {
    if (ScriptPreview* p = find(handle)) p->frameAll = true;
}

extern "C" ME_EXPORT void meAnimPreviewOptions(int32_t handle, int32_t ground, int32_t grid) {
    if (ScriptPreview* p = find(handle)) {
        p->view.ground = ground != 0;
        p->view.grid = grid != 0;
    }
}

// Draws the preview at the cursor of the window being drawn (width x height pixels; drag: orbit, wheel: zoom), then
// this frame's lines over it.
extern "C" ME_EXPORT void meAnimPreviewDraw(int32_t handle, float width, float height) {
    ScriptPreview* p = find(handle);
    if (!p || !g_previewContext) {
        ImGui::Dummy(ImVec2(width, height));
        return;
    }
    if (!p->initTried) {
        p->initTried = true;
        p->view.init(g_previewContext->renderer().device(), render::defaultAssetLoader(g_previewContext->assets()), "C# animation preview");
    }
    p->drawnAt = g_frame;
    p->view.figures.clear();
    for (const ScriptPreview::Figure& f : p->figures) {
        PosePreview::Figure out;
        out.model = f.model;
        out.skeleton = f.skeleton;
        out.pose = f.pose;
        out.offset = f.offset;
        p->view.figures.push_back(std::move(out));
    }
    p->view.props.clear();
    for (const ScriptPreview::Prop& prop : p->props) {
        Vec3 position = prop.position;
        Quat rotation = prop.rotation;
        if (prop.figure >= 0 && static_cast<size_t>(prop.figure) < p->figures.size()) {
            const ScriptPreview::Figure& f = p->figures[static_cast<size_t>(prop.figure)];
            Vec3 at = f.offset;
            Quat turn{0, 0, 0, 1};
            if (prop.bone >= 0) boneOf(f, prop.bone, at, turn);
            position = at + rotate(turn, prop.position);
            rotation = turn * prop.rotation;
        }
        p->view.props.push_back({prop.model, prop.material, matrixOf(position, rotation)});
    }
    if (p->frameAll) {
        // the box around every figure (its mesh at its offset) and every hung model (its mesh's corners moved)
        Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
        bool any = false, waiting = false;
        auto grow = [&](Vec3 point) {
            lo = {std::min(lo.x, point.x), std::min(lo.y, point.y), std::min(lo.z, point.z)};
            hi = {std::max(hi.x, point.x), std::max(hi.y, point.y), std::max(hi.z, point.z)};
            any = true;
        };
        for (const PosePreview::Figure& f : p->view.figures) {
            Vec3 mn, mx;
            if (!p->view.modelBounds(f.model, mn, mx)) {
                waiting = true;
                continue;
            }
            grow(mn + f.offset);
            grow(mx + f.offset);
        }
        for (const PosePreview::Prop& prop : p->view.props) {
            Vec3 mn, mx;
            if (!p->view.modelBounds(prop.model, mn, mx)) {
                waiting = true;
                continue;
            }
            for (int corner = 0; corner < 8; ++corner)
                grow(prop.transform.point({corner & 1 ? mx.x : mn.x, corner & 2 ? mx.y : mn.y, corner & 4 ? mx.z : mn.z}));
        }
        if (any && !waiting) {
            const Vec3 size = hi - lo;
            p->view.frame((lo + hi) * 0.5f, std::max(0.05f, std::sqrt(size.x * size.x + size.y * size.y + size.z * size.z) * 0.5f));
            p->frameAll = false;
        }
    }
    p->view.draw(ImVec2(std::max(16.0f, width), std::max(16.0f, height)));
    if (!p->lines.empty()) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(p->view.imageMin(), p->view.imageMax(), true);
        for (const ScriptPreview::Line& line : p->lines) {
            ImVec2 a, b;
            if (p->view.project(line.a, a) && p->view.project(line.b, b)) dl->AddLine(a, b, line.color, line.width);
        }
        dl->PopClipRect();
        p->lines.clear();
    }
}

// Writes the picture last rendered as a PNG: its middle square scaled to size x size pixels (size 0: the picture as it
// is); transparent != 0: alpha 0 where nothing was drawn. `path` is an absolute file. 1: written; 0: nothing rendered
// yet, or the file cannot be written.
extern "C" ME_EXPORT int32_t meAnimPreviewSave(int32_t handle, const char* path, int32_t size, int32_t transparent) {
    ScriptPreview* p = find(handle);
    if (!p || !path || !*path) return 0;
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    if (!p->view.readPixels(rgba, width, height, transparent != 0)) return 0;
    if (size > 0) {
        rgba = squareScaled(rgba, width, height, static_cast<uint32_t>(size));
        width = height = static_cast<uint32_t>(size);
    }
    const std::vector<uint8_t> png = encodePng(rgba, width, height);
    std::FILE* file = nullptr;
#ifdef _WIN32
    _wfopen_s(&file, pathFromUtf8(path).c_str(), L"wb");
#else
    file = std::fopen(path, "wb");
#endif
    if (!file) {
        logError("animation preview: cannot write {}", path);
        return 0;
    }
    const bool ok = std::fwrite(png.data(), 1, png.size(), file) == png.size();
    std::fclose(file);
    return ok ? 1 : 0;
}
