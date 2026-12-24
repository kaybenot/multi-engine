// Multi Engine shader library: the entry points of a particle system's simulation (VFX Graph).
//
// The including file (generated from the graph) defines, before including this:
//   #define VFX_SIMULATION, VFX_STRIDE (float4 per particle), VFX_LIST_STORE / VFX_WORLD_SPACE
//   struct VfxParticle { ... every attribute ... };
//   VfxParticle vfxLoad(uint index);  void vfxStore(uint index, VfxParticle p);
//   VfxParticle vfxNewParticle(VfxSource source, uint seed, uint id);   the Initialize context
//   bool vfxUpdateParticle(inout VfxParticle P);                         the Update context
//                                                                         (false: the particle dies)
// The kernels:
//   csInit    one thread per particle to spawn: takes a free slot, initializes the particle,
//             adds it to the list of this frame's living particles
//   csUpdate  one thread per living particle of last frame's list (an indirect dispatch):
//             updates it, then keeps it in this frame's list or frees its slot
#pragma once
#include "me_vfx.slang"

// What a new particle can inherit (Initialize: "Source" attributes): an event sent from game
// code, or a GPU event from a particle of another system.
struct VfxSource
{
    bool fromEvent;
    float3 position;   // world space (from the anchor)
    float3 velocity;
    float4 color;
    float age;
    float lifetime;
    float size;
    float texIndex;
    uint spawnIndex;   // 0, 1, 2, ... within this frame's batch
    float spawnRatio;  // spawnIndex / particles of the batch (0..1)
};

uint vfxListRead() { return vfxPush.counts.z; }

void vfxAppendAlive(uint index)
{
    uint list = 1 - vfxListRead();
    uint slot = VFX_COUNTER_ADD(vfxCounterBase() + list, 1u);
    if (list == 0)
        vfxAlive0[slot] = index;
    else
        vfxAlive1[slot] = index;
}

// A GPU event into another system (Trigger Event blocks): the receiving system spawns one
// particle per event in its Initialize, inheriting these attributes.
void vfxSendEvent(uint target, uint targetSystem, uint targetCapacity, float3 positionWS, float3 velocity, float4 color, float size, float age,
                  float lifetime, uint count)
{
    for (uint k = 0; k < count; ++k)
    {
        uint slot;
        slot = VFX_COUNTER_ADD(targetSystem * kVfxCounters + kVfxEventCount, 1u);
        if (slot >= targetCapacity)
            return;
        uint b = slot * VFX_EVENT_STRIDE;
        float4 e0 = float4(positionWS, age), e1 = float4(velocity, lifetime), e2 = color, e3 = float4(size, 0, 0, 0);
        switch (target)
        {
        case 0: vfxEventsOut0[b] = e0; vfxEventsOut0[b + 1] = e1; vfxEventsOut0[b + 2] = e2; vfxEventsOut0[b + 3] = e3; break;
        case 1: vfxEventsOut1[b] = e0; vfxEventsOut1[b + 1] = e1; vfxEventsOut1[b + 2] = e2; vfxEventsOut1[b + 3] = e3; break;
        case 2: vfxEventsOut2[b] = e0; vfxEventsOut2[b + 1] = e1; vfxEventsOut2[b + 2] = e2; vfxEventsOut2[b + 3] = e3; break;
        default: vfxEventsOut3[b] = e0; vfxEventsOut3[b + 1] = e1; vfxEventsOut3[b + 2] = e2; vfxEventsOut3[b + 3] = e3; break;
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csInit(uint3 id : SV_DispatchThreadID)
{
    uint base = vfxCounterBase();
    bool gpuEvents = (vfxPush.seeds.z & VFX_BATCH_GPU_EVENTS) != 0;
    uint total = gpuEvents ? min(VFX_COUNTER(base + kVfxEventCount), vfxPush.counts.y) : vfxPush.counts.x;
    if (id.x >= total)
        return;
    // a free slot (none left: the system is full, the particle is not spawned)
    uint before = VFX_COUNTER_ADD(base + kVfxDeadCount, 0xFFFFFFFFu);
    if (int(before) <= 0)
    {
        VFX_COUNTER_ADD(base + kVfxDeadCount, 1u);
        return;
    }
    uint index = vfxDead[before - 1];
    VFX_COUNTER_ADD(base + kVfxSpawned, 1u);

    VfxSource s;
    s.fromEvent = false;
    s.position = vfxEffectPosition();
    s.velocity = 0;
    s.color = 1;
    s.age = 0;
    s.lifetime = 1;
    s.size = 0.1;
    s.texIndex = 0;
    s.spawnIndex = id.x + uint(vfxPush.time.w);
    s.spawnRatio = total > 1 ? float(id.x) / float(total - 1) : 0.0;
    if (gpuEvents)
    {
        uint b = id.x * VFX_EVENT_STRIDE;
        float4 e0 = vfxEventsIn[b], e1 = vfxEventsIn[b + 1], e2 = vfxEventsIn[b + 2], e3 = vfxEventsIn[b + 3];
        s.fromEvent = true;
        s.position = e0.xyz;
        s.age = e0.w;
        s.velocity = e1.xyz;
        s.lifetime = e1.w;
        s.color = e2;
        s.size = e3.x;
    }
    else if ((vfxPush.seeds.z & VFX_BATCH_EVENT) != 0)
    {
        s.fromEvent = true;
        if (vfxPush.eventPos.w > 0.5)
            s.position = vfxPush.eventPos.xyz;
        s.velocity = vfxPush.eventData.xyz;
        s.color = vfxUnpackColor(vfxPush.eventData.w);
    }
    uint seed = vfxHash(vfxPush.seeds.x ^ vfxHash(vfxPush.seeds.y + id.x * 0x9E3779B9U));
    VfxParticle P = vfxNewParticle(s, seed, vfxHash(seed ^ 0x51ED27u));
    vfxStore(index, P);
#if VFX_TRAIL > 0
    // a new particle's trail starts where it is (no stale points of the slot's previous particle)
    float4 point = float4(vfxSimToWorld(P.position), vfxTotalTime());
    for (uint k = 0; k < VFX_TRAIL; ++k)
        vfxTrail[index * VFX_TRAIL + k] = point;
#endif
    vfxAppendAlive(index);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csUpdate(uint3 id : SV_DispatchThreadID)
{
    uint base = vfxCounterBase();
    uint list = vfxListRead();
    if (id.x >= VFX_COUNTER(base + list))
        return;
    uint index = list == 0 ? vfxAlive0[id.x] : vfxAlive1[id.x];
    VfxParticle P = vfxLoad(index);
    float3 moved = vfxPush.eventPos.xyz;  // the effect has a new anchor: its positions count from there now
#if VFX_WORLD_SPACE
    P.position += moved;
    P.targetPosition += moved;
#endif
    if (vfxUpdateParticle(P))
    {
        vfxStore(index, P);
#if VFX_TRAIL > 0
        if (any(moved != 0.0))
            for (uint k = 0; k < VFX_TRAIL; ++k)
                vfxTrail[index * VFX_TRAIL + k].xyz += moved;
        if (VFX_COUNTER(base + kVfxTrailSample) != 0)
            vfxTrail[index * VFX_TRAIL + VFX_COUNTER(base + kVfxTrailSlot)] = float4(vfxSimToWorld(P.position), vfxTotalTime());
#endif
        vfxAppendAlive(index);
    }
    else
    {
        uint slot = VFX_COUNTER_ADD(base + kVfxDeadCount, 1u);
        vfxDead[slot] = index;
    }
}
