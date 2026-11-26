// The C functions the package's C# assembly (MultiEngine.Projectiles) calls with [DllImport("me.projectiles")].
// host: MapInstance* (isServer != 0) or ClientHost*.
#include <cstring>

#include "me/core/Export.h"
#include "me/projectiles/Projectiles.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;
using namespace me::projectiles;

namespace {
// The layout C# mirrors (MultiEngine.BallisticSpec): 72 bytes.
struct NativeSpec {
    float origin[3];
    float velocity[3];
    float gravity[3];
    float drag;
    float radius;
    float maxLifetime;
    uint32_t owner;
    uint32_t type;
    uint32_t interaction;
    uint32_t seed;
    int64_t start;
};
static_assert(sizeof(NativeSpec) == 72, "mirrored in C# (BallisticSpec)");

// The layout C# mirrors (MultiEngine.ProjectileView): 40 bytes.
struct NativeView {
    uint32_t id;
    uint32_t type;
    uint32_t owner;
    float position[3];
    float velocity[3];
    uint32_t ended;
};
static_assert(sizeof(NativeView) == 40, "mirrored in C# (ProjectileView)");

BallisticSpec fromNative(const NativeSpec& n) {
    BallisticSpec s;
    s.origin = {n.origin[0], n.origin[1], n.origin[2]};
    s.velocity = {n.velocity[0], n.velocity[1], n.velocity[2]};
    s.gravity = {n.gravity[0], n.gravity[1], n.gravity[2]};
    s.drag = n.drag;
    s.radius = n.radius;
    s.maxLifetime = n.maxLifetime;
    s.owner = n.owner;
    s.type = n.type;
    s.interaction = n.interaction;
    s.seed = n.seed;
    s.start = n.start;
    return s;
}

void toView(const Projectile& p, NetTime t, Vec3 shown, NativeView& v) {
    v.id = p.id;
    v.type = p.type;
    v.owner = p.segments[p.segmentCount - 1].owner;
    v.position[0] = shown.x;
    v.position[1] = shown.y;
    v.position[2] = shown.z;
    const Vec3 vel = velocityAt(p.segmentAt(t), p.gravity, p.drag, t);
    v.velocity[0] = vel.x;
    v.velocity[1] = vel.y;
    v.velocity[2] = vel.z;
    v.ended = p.ended ? 1 : 0;
}
}  // namespace

// Server: starts a projectile (its id, 0: refused). Client: the shooter's prediction (a local id).
extern "C" ME_EXPORT uint32_t meProjectilesSpawn(void* host, int32_t isServer, const NativeSpec* spec) {
    if (!host || !spec) return 0;
    if (isServer) {
        ProjectilesServer* s = ProjectilesServer::of(*static_cast<MapInstance*>(host));
        return s ? s->spawn(fromNative(*spec)) : 0;
    }
    ProjectilesClient* c = ProjectilesClient::of(*static_cast<ClientHost*>(host));
    return c ? c->predict(fromNative(*spec)) : 0;
}

// Server: a new course from `at` (kNoNetTime: now). owner 0: keeps its owner.
extern "C" ME_EXPORT int32_t meProjectilesRedirect(void* host, uint32_t id, const float* velocity3, uint32_t owner, int64_t at) {
    if (!host || !velocity3) return 0;
    ProjectilesServer* s = ProjectilesServer::of(*static_cast<MapInstance*>(host));
    return s && s->redirect(id, {velocity3[0], velocity3[1], velocity3[2]}, owner, at) ? 1 : 0;
}

extern "C" ME_EXPORT void meProjectilesRemove(void* host, uint32_t id) {
    if (!host) return;
    if (ProjectilesServer* s = ProjectilesServer::of(*static_cast<MapInstance*>(host))) s->remove(id);
}

// Where a projectile is at `time` (server: its path; client: kNoNetTime = where it is shown now). 1 = found.
extern "C" ME_EXPORT int32_t meProjectilesPosition(void* host, int32_t isServer, uint32_t id, int64_t time, float* out3) {
    if (!host || !out3) return 0;
    Vec3 at;
    if (isServer) {
        const ProjectilesServer* s = ProjectilesServer::of(*static_cast<MapInstance*>(host));
        const Projectile* p = s ? s->pool().find(id) : nullptr;
        if (!p) return 0;
        at = p->position(time == kNoNetTime ? static_cast<MapInstance*>(host)->netNow() : time);
    } else {
        const ProjectilesClient* c = ProjectilesClient::of(*static_cast<ClientHost*>(host));
        if (!c) return 0;
        if (time == kNoNetTime) {
            if (!c->shownPosition(id, at)) return 0;
        } else {
            const Projectile* p = c->pool().find(id);
            if (!p) return 0;
            at = p->position(time);
        }
    }
    out3[0] = at.x;
    out3[1] = at.y;
    out3[2] = at.z;
    return 1;
}

// Every projectile (client: where it is shown now; server: now), into out (at most max); returns how many there are.
extern "C" ME_EXPORT uint32_t meProjectilesAll(void* host, int32_t isServer, NativeView* out, uint32_t max) {
    if (!host) return 0;
    uint32_t n = 0;
    if (isServer) {
        MapInstance* instance = static_cast<MapInstance*>(host);
        const ProjectilesServer* s = ProjectilesServer::of(*instance);
        if (!s) return 0;
        const NetTime now = instance->netNow();
        for (const Projectile& p : s->pool().all()) {
            if (n < max) toView(p, now, p.position(now), out[n]);
            ++n;
        }
        return n;
    }
    const ProjectilesClient* c = ProjectilesClient::of(*static_cast<ClientHost*>(host));
    if (!c) return 0;
    for (const Projectile& p : c->pool().all()) {
        if (n < max) {
            Vec3 shown;
            c->shownPosition(p.id, shown);
            toView(p, std::min(c->viewTime(p), p.end), shown, out[n]);
        }
        ++n;
    }
    return n;
}
