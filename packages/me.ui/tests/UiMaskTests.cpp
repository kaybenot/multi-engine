// UI tests of stage 3: masks of any shape (outlines, the inside test, ear clipping, cutting triangles, the file format,
// hit testing through a mask), seeking an animation (the UI Builder's timeline) and the pointer on a UI drawn into a
// texture in the world (UiSurface.h).
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "me/testing/Check.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiMask.h"
#include "me/ui/UiSurface.h"
#include "UiTestSupport.h"

using namespace me::ui;
using namespace me::ui::testing;

namespace {

float areaOf(const MaskClipper::Pieces& pieces) {
    float total = 0.0f;
    size_t at = 0;
    for (uint32_t count : pieces.counts) {
        std::vector<Vec2> polygon;
        for (uint32_t k = 0; k < count; ++k) polygon.push_back(pieces.corners[at + k].pos);
        total += std::fabs(signedArea(polygon));
        at += count;
    }
    return total;
}

void testOutlines() {
    const Rect r{10, 20, 100, 50};
    std::vector<Vec2> out;
    MaskDesc none;
    maskOutline(none, r, 0, 1, out);
    CHECK(out.empty());

    MaskDesc ellipse{MaskShape::Ellipse, {}};
    maskOutline(ellipse, r, 0, 1, out);
    CHECK(out.size() >= 12);
    CHECK(signedArea(out) > 0.0f && isConvex(out));
    CHECK(near(signedArea(out), 3.14159f * 50 * 25, 3.14159f * 50 * 25 * 0.01f));  // close to the true ellipse
    std::vector<Vec2> fine;
    maskOutline(ellipse, r, 0, 4, fine);  // more pixels per unit: more segments
    CHECK(fine.size() > out.size());
    CHECK(maskContains(ellipse, r, 0, {60, 45}));
    CHECK(!maskContains(ellipse, r, 0, {12, 22}));  // the rect's corner is outside the ellipse
    CHECK(maskContains(ellipse, r, 0, {109, 45}) && !maskContains(ellipse, r, 0, {111, 45}));

    MaskDesc rounded{MaskShape::Rounded, {}};
    maskOutline(rounded, r, 10, 1, out);
    CHECK(signedArea(out) > 0.0f && isConvex(out));
    const float exact = 100 * 50 - (4 - 3.14159f) * 100;  // a rect less its four corners outside the arcs
    CHECK(near(signedArea(out), exact, exact * 0.01f));
    CHECK(!maskContains(rounded, r, 10, {11, 21}) && maskContains(rounded, r, 10, {15, 30}) && maskContains(rounded, r, 10, {60, 21}));
    maskOutline(rounded, r, 0, 1, out);  // no radius: the rect
    CHECK(out.size() == 4 && near(signedArea(out), 5000));
    maskOutline(rounded, r, 1000, 1, out);  // the radius stops at half the smaller side
    CHECK(isConvex(out) && signedArea(out) < 5000 && signedArea(out) > 4000);

    // a polygon's points are 0..1 of the rect; written either way round, the outline turns the same way
    MaskDesc triangle{MaskShape::Polygon, {{0.5f, 0}, {0, 1}, {1, 1}}};
    maskOutline(triangle, r, 0, 1, out);
    CHECK(out.size() == 3 && signedArea(out) > 0 && near(signedArea(out), 2500));
    CHECK(std::count_if(out.begin(), out.end(), [](Vec2 v) { return v.x == 60 && v.y == 20; }) == 1);  // the top point
    CHECK(maskContains(triangle, r, 0, {60, 60}) && !maskContains(triangle, r, 0, {15, 25}));
    MaskDesc two{MaskShape::Polygon, {{0, 0}, {1, 1}}};
    maskOutline(two, r, 0, 1, out);
    CHECK(out.empty());  // not a shape: drawn without a mask
    CHECK(maskContains(two, r, 0, {0, 0}));
}

void testTriangulation() {
    // an L: concave, 6 corners -> 4 triangles that cover its area
    const std::vector<Vec2> l{{0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2}};
    CHECK(!isConvex(l));
    std::vector<uint32_t> tris;
    CHECK(triangulatePolygon(l, tris));
    CHECK(tris.size() == 12);
    float area = 0;
    for (size_t t = 0; t + 2 < tris.size(); t += 3) {
        const std::vector<Vec2> tri{l[tris[t]], l[tris[t + 1]], l[tris[t + 2]]};
        area += std::fabs(signedArea(tri));
    }
    CHECK(near(area, 3.0f));
    // a star (10 corners, concave), the other way round
    std::vector<Vec2> star;
    for (int i = 0; i < 10; ++i) {
        const float a = -6.2831853f * static_cast<float>(i) / 10.0f, r = (i % 2) ? 0.4f : 1.0f;
        star.push_back({std::cos(a) * r, std::sin(a) * r});
    }
    CHECK(signedArea(star) < 0 && !isConvex(star));
    CHECK(triangulatePolygon(star, tris) && tris.size() == 24);
    // a bow tie (edges cross): not simple
    const std::vector<Vec2> bow{{0, 0}, {1, 1}, {1, 0}, {0, 1}};
    CHECK(!triangulatePolygon(bow, tris));
    CHECK(pointInPolygon(l, {0.5f, 1.5f}) && !pointInPolygon(l, {1.5f, 1.5f}));
}

void testClipping() {
    MaskClipper clipper;
    const std::vector<Vec2> square{{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    clipper.setOutline(square);
    MaskClipper::Pieces pieces;
    CHECK(clipper.clip({1, 1}, {9, 1}, {1, 9}, pieces) == MaskClipper::Result::Inside && pieces.counts.empty());
    CHECK(clipper.clip({20, 20}, {30, 20}, {20, 30}, pieces) == MaskClipper::Result::Outside);
    // half in: the part inside, with weights that give back the positions
    const Vec2 a{-10, 0}, b{10, 0}, c{-10, 10};
    CHECK(clipper.clip(a, b, c, pieces) == MaskClipper::Result::Cut);
    CHECK(pieces.counts.size() == 1);
    CHECK(near(areaOf(pieces), 25.0f));  // the part of the 20 x 10 triangle with x >= 0
    for (const MaskClipper::Corner& k : pieces.corners) {
        CHECK(k.pos.x >= -1e-4f);
        CHECK(near(k.w[0] + k.w[1] + k.w[2], 1.0f, 1e-4f));
        CHECK(near(a.x * k.w[0] + b.x * k.w[1] + c.x * k.w[2], k.pos.x, 1e-3f));
        CHECK(near(a.y * k.w[0] + b.y * k.w[1] + c.y * k.w[2], k.pos.y, 1e-3f));
    }
    // a concave outline: the parts of a triangle over an L add up to the overlap
    const std::vector<Vec2> l{{0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2}};
    clipper.setOutline(l);
    pieces.clear();
    CHECK(clipper.clip({0, 0}, {4, 0}, {0, 4}, pieces) == MaskClipper::Result::Cut);  // covers the whole L
    CHECK(near(areaOf(pieces), 3.0f, 1e-3f));
    pieces.clear();
    CHECK(clipper.clip({1.2f, 1.2f}, {1.9f, 1.2f}, {1.2f, 1.9f}, pieces) == MaskClipper::Result::Outside);  // in the L's notch
    // an empty clipper cuts nothing
    MaskClipper empty;
    CHECK(empty.clip({0, 0}, {1, 0}, {0, 1}, pieces) == MaskClipper::Result::Inside);
}

void testMaskInDocuments() {
    TestResources res;
    auto doc = parse(R"({"root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1]}, "children": [
        {"type": "Panel", "name": "Avatar", "mask": "ellipse", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [100, 100]},
         "children": [{"type": "Button", "name": "Inner", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1]}}]},
        {"type": "Panel", "name": "Star", "mask": {"shape": "polygon", "points": [[0.5, 0], [1, 1], [0, 1]]},
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [200, 0], "size": [100, 100]},
         "children": [{"type": "Button", "name": "Tri", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1]}}]},
        {"type": "Button", "name": "Bad", "mask": "blob"}]}})");
    CHECK(doc != nullptr);
    if (!doc) return;
    const ElementDesc* avatar = doc->find("Avatar");
    const ElementDesc* star = doc->find("Star");
    CHECK(avatar && avatar->mask.shape == MaskShape::Ellipse);
    CHECK(star && star->mask.shape == MaskShape::Polygon && star->mask.points.size() == 3);
    CHECK(doc->find("Bad") && doc->find("Bad")->mask.shape == MaskShape::None);  // an unknown shape: a warning, no mask
    // written back the same, only when there is one
    ElementDesc back;
    CHECK(fromJson(toJson(*star), back) && back.mask == star->mask);
    CHECK(toJson(*doc->find("Bad")).contains("mask") == false);
    CHECK(toJson(*avatar)["mask"]["shape"] == "ellipse");
    MaskShape shape;
    for (int k = 0; k < static_cast<int>(MaskShape::Count); ++k) CHECK(parseMaskShape(maskShapeName(static_cast<MaskShape>(k)), shape) && shape == static_cast<MaskShape>(k));

    UiInstance ui;
    ui.load(doc, res);
    ui.setView(1920, 1080);
    ui.layout();
    const int inner = ui.find("Inner"), tri = ui.find("Tri");
    CHECK(ui.hitTest({50, 50}) == inner);
    CHECK(ui.hitTest({3, 3}) != inner);   // the button's corner is outside the circle: what is below gets it
    CHECK(ui.hitTest({250, 90}) == tri);
    CHECK(ui.hitTest({205, 10}) != tri);  // outside the triangle
}

void testSeek() {
    TestResources res;
    auto doc = parse(R"({"root": {"type": "Panel", "name": "Root", "children": [{"type": "Panel", "name": "A"}]}})");
    CHECK(doc != nullptr);
    if (!doc) return;
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(400, 300);
    ui.layout();
    const int a = ui.find("A");
    auto anim = std::make_shared<AnimationDesc>();
    anim->name = "slide";
    anim->duration = 1.0f;
    anim->delay = 0.5f;
    anim->easing = Easing::Linear;
    AnimationKey k0, k1;
    k0.translate = Vec2{0, 0};
    k1.time = 1.0f;
    k1.translate = Vec2{100, 0};
    anim->keys = {k0, k1};
    ui.seek(a, anim, 1.0f);  // half way (after the delay)
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(a).look.translate.x, 50.0f));
    ui.update(5.0f, nullptr);  // paused: time does not move it
    CHECK(near(ui.node(a).look.translate.x, 50.0f) && ui.isPlaying(a, "slide"));
    ui.seek(a, anim, 0.2f);  // still in the delay: the first key
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(a).look.translate.x, 0.0f));
    ui.seek(a, anim, 9.0f);  // past the end: the last key, and it stays (no hold needed)
    ui.update(0.1f, nullptr);
    CHECK(near(ui.node(a).look.translate.x, 100.0f) && ui.isPlaying(a, "slide"));
    CHECK(ui.node(a).animations.size() == 1);  // seeking replaces, it does not stack
    ui.stop(a, "slide");
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(a).look.translate.x, 0.0f) && !ui.isPlaying(a));
}

void testSurface() {
    // a camera at (0, 0, 5) looking down -Z at a 2 x 1 m screen standing at the origin (the built-in Plane turned upright:
    // its local +Y towards the camera, its far edge (z = -0.5, v = 0) at the top)
    UiSurface s;
    const me::Mat4 view = me::lookAt({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
    const me::Mat4 proj = me::perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f);
    s.viewProj = proj * view;
    s.inverseViewProj = me::inverse(proj * view);
    s.viewWidth = 1600;
    s.viewHeight = 900;
    s.center = {0, 0, 0};
    s.axisU = {2, 0, 0};   // local X times the scale (width)
    s.axisV = {0, -1, 0};  // local Z turned upright: towards -Y (height)
    s.documentSize = {1920, 1080};
    s.valid = true;
    Vec2 p;
    CHECK(surfacePoint(s, 800, 450, p));  // the middle of the view: the middle of the screen
    CHECK(near(p.x, 960, 1.0f) && near(p.y, 540, 1.0f));
    // a point near the screen's top-left corner, projected, comes back as the document's point there
    float sx = 0, sy = 0, depth = 0;
    CHECK(me::projectToScreen(proj * view, {-0.9f, 0.4f, 0}, sx, sy, depth));
    CHECK(surfacePoint(s, sx * 1600, sy * 900, p));
    CHECK(near(p.x, 96, 1.0f) && near(p.y, 108, 1.0f));
    CHECK(!surfacePoint(s, 5, 5, p));  // the view's corner misses it
    float vx = 0, vy = 0;  // and a document point maps back to where it shows
    CHECK(surfaceToView(s, {96, 108}, vx, vy));
    CHECK(near(vx, sx * 1600, 0.5f) && near(vy, sy * 900, 0.5f));
    // from behind it takes no pointer
    UiSurface back = s;
    back.inverseViewProj = me::inverse(proj * me::lookAt({0, 0, -5}, {0, 0, 0}, {0, 1, 0}));
    CHECK(!surfacePoint(back, 800, 450, p));
    UiSurface none;
    CHECK(!surfacePoint(none, 800, 450, p));
}

}  // namespace

void runMaskTests() {
    testOutlines();
    testTriangulation();
    testClipping();
    testMaskInDocuments();
    testSeek();
    testSurface();
}
