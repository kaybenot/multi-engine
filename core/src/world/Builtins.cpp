#include "me/world/Builtins.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "me/world/Spline.h"
#include "me/world/World.h"

namespace me {

int PositionEncoding::bits() const {
    const double steps = 2.0 * static_cast<double>(range) / static_cast<double>(precision);
    if (!(steps > 1.0)) return 1;
    return static_cast<int>(std::clamp(std::ceil(std::log2(steps + 1.0)), 1.0, 48.0));
}

void registerBuiltins(ComponentRegistry& registry, const PositionEncoding& positions) {
    registry.add<Transform>(kTransformName,
                            {
                                ME_FIELD_Q(Transform, position, Vec3, Unreliable, positions.bits(), -positions.range, positions.range),
                                ME_FIELD(Transform, rotation, Quat, Unreliable),  // 32 bits
                                ME_FIELD(Transform, scale, Vec3, Reliable),
                            });
    registry.add<Name>(kNameName, {ME_FIELD(Name, text, String, None)});
    registry.add<Attachment>(kAttachmentName, {
                                                  ME_FIELD_ENTITY(Attachment, parent, Reliable),
                                                  ME_FIELD(Attachment, localPosition, Vec3, Reliable),
                                                  ME_FIELD_Q(Attachment, localRotation, Quat, Reliable, 16, 0.0f, 0.0f),  // (finer than a pose: long parts of a building)
                                                  ME_FIELD(Attachment, bone, String, Reliable),
                                              });
    // The curve goes to clients once (they draw rails along it, Splines.Place): what rides on it moves like any other body.
    registry.add<Spline>(kSplineName, {
                                          ME_FIELD(Spline, count, UInt, Reliable),
                                          ME_FIELD(Spline, closed, UInt, Reliable),
                                          ME_FIELD(Spline, carryUp, UInt, Reliable),
                                          ME_FIELD_ENTITY(Spline, next, Reliable),
                                          ME_FIELD(Spline, points, Raw, Reliable),
                                          ME_FIELD(Spline, kind, UInt, Reliable),
                                          ME_FIELD(Spline, handles, Raw, Reliable),
                                      });
    registry.setServerStatic(kSplineName);  // static ones are loaded by the server too: things ride on them there
    registry.setCrowdLook(kTransformName);
    registry.setCrowdLook(kAttachmentName);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kTransformName, "Core");
    registry.setCategory(kNameName, "Core");
    registry.setCategory(kAttachmentName, "Core");
    registry.setCategory(kSplineName, "Core");
}

namespace {
AttachmentBoneLocator g_boneLocator = nullptr;
}
void setAttachmentBoneLocator(AttachmentBoneLocator locator) { g_boneLocator = locator; }
AttachmentBoneLocator attachmentBoneLocator() { return g_boneLocator; }

std::vector<EntityId> attachedTo(const World& world, EntityId parent) {
    std::vector<EntityId> out;
    const ComponentId id = world.registry().idOf(kAttachmentName);
    if (id == kInvalidComponent || parent == kInvalidEntity) return out;
    for (EntityId e : world.entitiesWith(id))
        if (const auto* a = static_cast<const Attachment*>(world.get(id, e)); a && a->parent == parent && e != parent) out.push_back(e);
    std::sort(out.begin(), out.end());
    return out;
}

void updateAttachments(World& world) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId attachmentId = reg.idOf(kAttachmentName), transformId = reg.idOf(kTransformName);
    if (attachmentId == kInvalidComponent || transformId == kInvalidComponent) return;
    const auto& attached = world.entitiesWith(attachmentId);
    if (attached.empty()) return;
    std::unordered_map<EntityId, int> state;  // 1 = being placed, 2 = placed this call
    auto place = [&](auto& self, EntityId e, int depth) -> void {
        int& s = state[e];
        if (s) return;  // done, or a loop
        s = 1;
        const auto* a = static_cast<const Attachment*>(world.get(attachmentId, e));
        auto* t = static_cast<Transform*>(world.get(transformId, e));
        if (a && t && a->parent != e && world.alive(a->parent) && depth < kMaxAttachmentDepth) {
            if (world.has(attachmentId, a->parent)) self(self, a->parent, depth + 1);  // its parent first
            if (const auto* pt = static_cast<const Transform*>(world.get(transformId, a->parent))) *t = attachedTransform(*pt, *a, *t);
        }
        s = 2;
    };
    const std::vector<EntityId> list(attached.begin(), attached.end());
    for (EntityId e : list) place(place, e, 0);
}

}  // namespace me
