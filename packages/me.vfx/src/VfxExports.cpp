// The C functions the package's C# assembly (MultiEngine.Vfx) calls with [DllImport("me.vfx")].
// host: the WorldHost of the calling world (a client's when isServer == 0). Effects only exist on clients:
// on the server these do nothing (C# sends the request to the clients instead).
// position6: a WorldPosition (six floats).
#include <array>
#include <cstring>

#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"
#include "me/vfx/VfxRuntime.h"

using namespace me;
using namespace me::vfx;

namespace {

const World* worldOf(void* host, int32_t isServer) {
    if (!host || isServer) return nullptr;
    return &worldHostOf(host)->hostWorld();
}

EffectEvent makeEvent(const char* name, const float* position6, const float* color4, const float* velocity3, uint32_t count) {
    EffectEvent e;
    e.name = name ? name : "";
    e.count = count;
    if (position6) {
        e.hasPosition = true;
        e.position = worldPosition(position6);
    }
    if (color4) e.color = {color4[0], color4[1], color4[2], color4[3]};
    if (velocity3) e.velocity = {velocity3[0], velocity3[1], velocity3[2]};
    return e;
}

}  // namespace

extern "C" ME_EXPORT void meVfxSendEvent(void* host, int32_t isServer, uint32_t entity, const char* name, const float* position6,
                                         const float* color4, const float* velocity3, uint32_t count) {
    const World* world = worldOf(host, isServer);
    if (!world || !name) return;
    VfxRuntime::instance().sendEvent(world, entity, makeEvent(name, position6, color4, velocity3, count));
}

extern "C" ME_EXPORT void meVfxSetProperty(void* host, int32_t isServer, uint32_t entity, const char* name, const float* value4) {
    const World* world = worldOf(host, isServer);
    if (!world || !name || !value4) return;
    VfxRuntime::instance().setOverride(world, entity, name, {value4[0], value4[1], value4[2], value4[3]});
}

extern "C" ME_EXPORT void meVfxClearProperties(void* host, int32_t isServer, uint32_t entity) {
    if (const World* world = worldOf(host, isServer)) VfxRuntime::instance().clearOverrides(world, entity);
}

// names / values: exposed property values (count of them; values: 4 floats each).
extern "C" ME_EXPORT uint64_t meVfxPlayOneShot(void* host, int32_t isServer, uint64_t asset, const float* position6, const float* rotation3,
                                               float scale, uint32_t follow, uint32_t seed, const char* const* names, const float* values,
                                               int32_t count) {
    const World* world = worldOf(host, isServer);
    if (!world || !asset) return 0;
    OneShot s;
    s.asset = asset;
    if (position6) s.position = worldPosition(position6);
    if (rotation3) {
        s.yaw = rotation3[0];
        s.pitch = rotation3[1];
        s.roll = rotation3[2];
    }
    s.scale = scale;
    s.follow = follow;
    s.seed = seed;
    for (int32_t i = 0; names && values && i < count; ++i)
        if (names[i]) s.overrides.emplace_back(names[i], std::array<float, 4>{values[i * 4], values[i * 4 + 1], values[i * 4 + 2], values[i * 4 + 3]});
    return VfxRuntime::instance().playOneShot(world, std::move(s));
}

extern "C" ME_EXPORT void meVfxOneShotEvent(uint64_t id, const char* name, const float* position6, const float* color4, const float* velocity3,
                                            uint32_t count) {
    if (id && name) VfxRuntime::instance().sendOneShotEvent(id, makeEvent(name, position6, color4, velocity3, count));
}

extern "C" ME_EXPORT void meVfxStopOneShot(uint64_t id) {
    if (id) VfxRuntime::instance().stopOneShot(id);
}

extern "C" ME_EXPORT uint32_t meVfxAliveCount(void* host, int32_t isServer, uint32_t entity) {
    const World* world = worldOf(host, isServer);
    return world ? VfxRuntime::instance().aliveCount(entityEffectId(world, entity)) : 0;
}

extern "C" ME_EXPORT uint32_t meVfxOneShotAliveCount(uint64_t id) { return id ? VfxRuntime::instance().aliveCount(id) : 0; }
