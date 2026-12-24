// The C functions the package's C# assembly (MultiEngine.SoftBody) calls with [DllImport("me.softbody")].
#include <algorithm>
#include <cstring>
#include <vector>

#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"
#include "me/softbody/SoftBodySystem.h"

using namespace me;

namespace {
SoftBodySystem* systemOf(void* host) { return host ? SoftBodySystem::forWorld(worldHostOf(host)->hostWorld()) : nullptr; }
Vec3 vec(const float* v) { return {v[0], v[1], v[2]}; }
}  // namespace

extern "C" ME_EXPORT void meSoftBodyAddImpulse(void* host, uint32_t entity, const float* impulse3) {
    if (SoftBodySystem* s = systemOf(host)) s->addImpulse(entity, vec(impulse3));
}
extern "C" ME_EXPORT void meSoftBodyPush(void* host, const float* center6, float radius, float speed) {
    if (SoftBodySystem* s = systemOf(host)) s->push(worldPosition(center6), radius, speed);
}
// How many particles there are; the first `capacity` of them are written to `out` (x, y, z and the rest of each: a WorldPosition; may be null).
extern "C" ME_EXPORT int32_t meSoftBodyParticles(void* host, uint32_t entity, float* out, int32_t capacity) {
    SoftBodySystem* s = systemOf(host);
    if (!s) return 0;
    const std::vector<WorldPosition>& p = s->particles(entity);
    static_assert(sizeof(WorldPosition) == 6 * sizeof(float));
    if (out && capacity > 0 && !p.empty()) std::memcpy(out, p.data(), std::min(p.size(), static_cast<size_t>(capacity)) * sizeof(WorldPosition));
    return static_cast<int32_t>(p.size());
}
extern "C" ME_EXPORT void meWindAt(void* host, const float* position6, float* out3) {
    Vec3 w{};
    if (host) w = windAt(worldHostOf(host)->hostWorld(), worldPosition(position6), worldHostOf(host)->hostTime());
    out3[0] = w.x, out3[1] = w.y, out3[2] = w.z;
}
