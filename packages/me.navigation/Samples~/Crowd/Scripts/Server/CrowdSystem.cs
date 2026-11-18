using System;
using System.Numerics;
using MultiEngine;

namespace Samples.Crowd;

// Crowd - a sample of package me.navigation.
//
// Open Crowd.scene, bake its navigation mesh (Window > Tools > Navigation > Bake) and press Play. 300 walkers appear
// on the plaza and wander to random places around them, avoiding each other (NavQuality.Avoidance) and the
// fountain, pillars and benches (the mesh goes around them). Every 20 seconds the whole crowd heads for one gate:
// many agents going to the same place share one flow field, so it costs about as much as one path. Then they wander
// again. The Instances window shows the navigation of the server's instance (agents, waiting for a path, ms per tick);
// raise CrowdSpawner.Count in the scene to see how it scales.
public sealed class CrowdSystem : ServerSystem
{
    const float WanderRadius = 12f;  // m
    const float PhaseSeconds = 20f;

    // A project without a player character (a new one): its players watch from the middle of the plaza. A client gets
    // the entities near its viewer entity, so without one it would not see the crowd. The game's own spawn
    // (Net.SetViewer on a character) takes over when it comes after this.
    public override void OnPlayerConnected(Player player)
    {
        if (Net.ViewerOf(player).IsValid) return;
        var eye = World.Create();
        World.Add(eye, new Transform { Position = Vector3.Zero, Rotation = Quaternion.Identity, Scale = Vector3.One });
        Net.SetViewer(player, eye);
    }

    public override void OnTick(float dt)
    {
        if (!World.TryGetSingleton<CrowdSpawner>(out var spawnerEntity)) return;
        ref var spawner = ref World.Get<CrowdSpawner>(spawnerEntity);
        var center = World.Get<Transform>(spawnerEntity).Position;
        if (spawner.Spawned == 0)
        {
            Spawn(center, spawner.Count > 0 ? spawner.Count : 300);
            spawner.Spawned = 1;
            spawner.Timer = PhaseSeconds;
        }

        // wandering <-> everyone to one gate
        spawner.Timer -= dt;
        bool switched = spawner.Timer <= 0;
        if (switched)
        {
            spawner.Timer = PhaseSeconds;
            spawner.Gathering = 1 - spawner.Gathering;
            if (spawner.Gathering == 1)
            {
                Log.Info($"[navigation sample] everyone to gate {spawner.Gate + 1}: one flow field for the whole crowd");
            }
            else
            {
                spawner.Gate = (spawner.Gate + 1) % Math.Max(World.Query<CrowdGate>().Length, 1);  // the next gate next time
                Log.Info("[navigation sample] the crowd wanders again");
            }
        }
        var gate = Vector3.Zero;
        bool gathering = spawner.Gathering == 1 && GatePosition(spawner.Gate, out gate);

        foreach (var e in World.Query<Walker>())
        {
            ref var w = ref World.Get<Walker>(e);
            if (gathering)
            {
                // the same point for everyone (not a point near it each): that is what lets them share a flow field
                if (switched) Navigation.SetDestination(e, gate);
                continue;
            }
            w.Timer -= dt;
            var status = World.TryGet<NavAgentState>(e, out var state) ? state.Status : NavStatus.Idle;
            if (!switched && w.Timer > 0 && status != NavStatus.Arrived && status != NavStatus.Idle) continue;
            w.Timer = 5f + 6f * Random.Shared.NextSingle();
            var position = World.Get<Transform>(e).Position;
            if (Navigation.RandomPointInRadius(position, WanderRadius, out var p)) Navigation.SetDestination(e, p.Position);
        }
    }

    void Spawn(Vector3 center, int count)
    {
        int made = 0;
        for (int i = 0; i < count; i++)
        {
            if (!Navigation.RandomPointInRadius(center, 26f, out var p)) continue;  // (the mesh is not baked: nothing to stand on)
            var walker = World.Create();
            float shade = Random.Shared.NextSingle();
            World.Add(walker, new Transform { Position = p.Position, Rotation = Quaternion.Identity, Scale = new Vector3(0.5f, 1.6f, 0.5f) });
            World.Add(walker, new Model { Tint = new Color32((byte)(90 + 140 * shade), (byte)(170 - 60 * shade), (byte)(230 - 150 * shade)) });
            World.Add(walker, new NavAgent
            {
                Speed = 2.4f + 1.6f * Random.Shared.NextSingle(),
                AvoidancePriority = (byte)Random.Shared.Next(20, 80),
                Quality = NavQuality.Avoidance,
            });
            World.Add(walker, new Walker { Timer = 3f * Random.Shared.NextSingle() });
            made++;
        }
        if (made == 0) Log.Warn("[navigation sample] no navigation mesh here: bake it (Window > Tools > Navigation > Bake), then press Play again");
        else Log.Info($"[navigation sample] {made} walkers on the plaza");
    }

    bool GatePosition(int order, out Vector3 position)
    {
        foreach (var e in World.Query<CrowdGate, Transform>())
            if (World.Get<CrowdGate>(e).Order == order)
            {
                position = World.Get<Transform>(e).Position;
                return true;
            }
        position = default;
        return false;
    }
}
