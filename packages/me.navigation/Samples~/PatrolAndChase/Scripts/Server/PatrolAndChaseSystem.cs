using System;
using System.Numerics;
using MultiEngine;

namespace Samples.PatrolAndChase;

// Patrol and Chase - a sample of package me.navigation.
//
// Open PatrolAndChase.scene, bake its navigation mesh (Window > Tools > Navigation > Bake) and press Play. The red
// guard walks its patrol points; the blue runner wanders. When the guard sees the runner (closer than 12 m and
// nothing in between: Navigation.Linecast on the mesh) it chases it, updating its destination four times a second.
// When it loses sight of it, it goes where it saw it last and looks around, then returns to the patrol. A caught
// runner is put somewhere else (Navigation.Warp). In the Scene view (Navigation window > Agents in play mode) select
// the guard to see its path.
//
// Everything that walks is a NavAgent: game code only sets destinations (Navigation.SetDestination) and reads
// NavAgentState; the navigation system finds the paths and moves the agents on the server.
public sealed class PatrolAndChaseSystem : ServerSystem
{
    const float SightRange = 12f;     // m
    const float CatchDistance = 1.2f;  // m
    const float ChaseRepath = 0.25f;   // s between path updates while chasing
    const float SearchTime = 5f;       // s

    // A project without a player character (a new one): its players watch from the middle of the courtyard. A client
    // gets the entities near its viewer entity, so without one it would not see the agents. The game's own spawn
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
        // The scene's guard and runner become agents the first time (a scene file keeps no C# defaults: NavAgent()).
        foreach (var e in World.Query<Guard>())
            if (!World.Has<NavAgent>(e)) World.Add(e, new NavAgent { Speed = 3.2f, Acceleration = 12f });
        foreach (var e in World.Query<Runner>())
            if (!World.Has<NavAgent>(e)) World.Add(e, new NavAgent { Speed = 3.6f, AvoidancePriority = 60 });

        foreach (var e in World.Query<Runner>()) Wander(e, dt);
        foreach (var e in World.Query<Guard>()) Think(e, dt);
    }

    void Think(EntityId guard, float dt)
    {
        ref var g = ref World.Get<Guard>(guard);
        var position = World.Get<Transform>(guard).Position;
        var status = World.TryGet<NavAgentState>(guard, out var state) ? state.Status : NavStatus.Idle;
        bool sees = Spot(position, out var target, out var targetPosition);

        switch (g.Mode)
        {
            case GuardMode.Patrol:
                if (sees)
                {
                    g.Mode = GuardMode.Chase;
                    g.Target = target;
                    g.LastSeen = targetPosition;
                    g.Timer = 0;
                    Log.Info("[navigation sample] the guard sees the runner: chase");
                    break;
                }
                // at a point (or not started yet): on to the next one
                if (status == NavStatus.Idle || status == NavStatus.Arrived || status == NavStatus.Failed) GoToNextPoint(guard, ref g);
                break;

            case GuardMode.Chase:
                if (!World.IsAlive(g.Target))
                {
                    g.Mode = GuardMode.Patrol;
                    GoToNextPoint(guard, ref g);
                    break;
                }
                if (sees && target == g.Target) g.LastSeen = targetPosition;
                if (Vector3.Distance(position, World.Get<Transform>(g.Target).Position) < CatchDistance)
                {
                    Caught(g.Target);
                    g.Mode = GuardMode.Patrol;
                    GoToNextPoint(guard, ref g);
                    break;
                }
                if (!sees)
                {
                    g.Mode = GuardMode.Search;
                    g.Timer = SearchTime;
                    Navigation.SetDestination(guard, g.LastSeen);
                    Log.Info("[navigation sample] the guard lost sight of the runner: searching");
                    break;
                }
                g.Timer -= dt;
                if (g.Timer <= 0)
                {
                    g.Timer = ChaseRepath;  // a new path a few times a second, not every tick (paths have a budget per tick)
                    Navigation.SetDestination(guard, g.LastSeen);
                }
                break;

            case GuardMode.Search:
                if (sees)
                {
                    Log.Info("[navigation sample] the guard sees the runner again");
                    g.Mode = GuardMode.Chase;
                    g.Target = target;
                    g.LastSeen = targetPosition;
                    g.Timer = 0;
                    break;
                }
                g.Timer -= dt;
                if (g.Timer <= 0)
                {
                    g.Mode = GuardMode.Patrol;
                    GoToNextPoint(guard, ref g);
                    Log.Info("[navigation sample] the guard gives up and returns to its patrol");
                }
                break;
        }
    }

    // The nearest Chaseable the guard sees: close enough, and a straight line on the mesh gets there (a wall cuts the
    // mesh, so it blocks the line).
    bool Spot(Vector3 from, out EntityId target, out Vector3 at)
    {
        target = EntityId.None;
        at = default;
        float best = SightRange;
        foreach (var e in World.Query<Chaseable, Transform>())
        {
            var p = World.Get<Transform>(e).Position;
            float d = Vector3.Distance(from, p);
            if (d >= best || Navigation.Linecast(from, p, out _)) continue;
            best = d;
            target = e;
            at = p;
        }
        return target.IsValid;
    }

    void GoToNextPoint(EntityId guard, ref Guard g)
    {
        int count = World.Query<PatrolPoint>().Length;
        if (count == 0) return;
        g.NextPoint %= count;
        foreach (var e in World.Query<PatrolPoint, Transform>())
            if (World.Get<PatrolPoint>(e).Order == g.NextPoint)
            {
                Navigation.SetDestination(guard, World.Get<Transform>(e).Position);
                break;
            }
        g.NextPoint = (g.NextPoint + 1) % count;
    }

    static void Caught(EntityId runner)
    {
        // somewhere else on the mesh, away from the guard
        if (Navigation.RandomPointInRadius(Vector3.Zero, 13f, out var p)) Navigation.Warp(runner, p.Position);
        Log.Info("[navigation sample] caught! The runner starts again elsewhere");
    }

    void Wander(EntityId runner, float dt)
    {
        ref var r = ref World.Get<Runner>(runner);
        var position = World.Get<Transform>(runner).Position;
        var status = World.TryGet<NavAgentState>(runner, out var state) ? state.Status : NavStatus.Idle;

        // a guard chasing it close behind: away from it
        foreach (var e in World.Query<Guard, Transform>())
        {
            if (World.Get<Guard>(e).Mode != GuardMode.Chase) continue;
            var away = position - World.Get<Transform>(e).Position;
            away.Y = 0;
            if (away.Length() > 8f || away.Length() < 0.01f) continue;
            r.Timer -= dt;
            if (r.Timer > 0 && status == NavStatus.Moving) return;
            r.Timer = 0.5f;
            if (Navigation.SamplePosition(position + Vector3.Normalize(away) * 6f, 4f, out var flee)) Navigation.SetDestination(runner, flee.Position);
            return;
        }
        r.Timer -= dt;
        if (r.Timer > 0 && status != NavStatus.Arrived && status != NavStatus.Idle) return;
        r.Timer = 4f + 4f * Random.Shared.NextSingle();
        if (Navigation.RandomPointInRadius(position, 10f, out var p)) Navigation.SetDestination(runner, p.Position);
    }
}
