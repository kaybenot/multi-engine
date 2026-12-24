using System;
using System.Collections.Generic;
using System.Numerics;
using MultiEngine;

namespace Samples.EndlessDigging;

// Endless Digging - a sample of package me.terrain.graph: the server.
//
// Press Play and walk (WASD, Space jumps): the ground is generated around you from Hills.terraingraph, without an end.
// The left mouse button digs, the right one puts the ground back where you look. Double-click Hills.terraingraph to change
// what the world is like. A companion walks after you: dig a ditch around it, and it has to find another way (the navigation
// mesh is made while you play). Holes are part of a saved game, the world around them is not: it is made again from the graph.
public sealed class DiggingSystem : ServerSystem
{
    static readonly AssetRef Hills = new(0x1a7e5a0d00000040UL);  // Hills.terraingraph (its .meta file)
    const float Reach = 7f, EveryDig = 0.12f;
    readonly List<Player> _waiting = [];
    readonly List<EntityId> _gone = [];
    float _follow;

    public override void OnStart()
    {
        if (World.TryGetSingleton<TerrainWorld>(out _)) return;  // already set up (hot reload, a saved game)
        var ground = World.Create();
        World.Add(ground, new Transform());
        World.Add(ground, new Terrain { Generator = "me.terrain.graph", GeneratorAsset = Hills, GeneratorSeed = 7 });
        World.Add(ground, new TerrainWorld { Size = 512, Resolution = 513, ServerDistance = 300, ClientDistance = 2500 });

        // the ground where players start is there also before the first one comes
        var start = World.Create();
        World.Add(start, new Transform());
        World.Add(start, new TerrainAnchor { Radius = 50 });
    }

    public override void OnTick(float dt)
    {
        foreach (var hero in World.Query<Digger>())
        {
            ref var digger = ref World.Get<Digger>(hero);
            digger.Wait = MathF.Max(0, digger.Wait - dt);
        }
        // Players who came before the ground was made wait for it.
        for (int i = _waiting.Count - 1; i >= 0; --i)
        {
            var player = _waiting[i];
            var at = new Vector3(player.Id % 4 * 1.5f, 0, 0);
            if (!Terrain.Sample(at, out var ground, layers: false)) continue;
            _waiting.RemoveAt(i);
            var hero = World.Create();
            World.Add(hero, new Transform { Position = at with { Y = ground.Height + 0.1f }, Scale = new Vector3(0.6f, 1.8f, 0.4f) });
            World.Add(hero, new Model { Tint = new Color32(230, 90, 70) });
            World.Add(hero, new CharacterController());
            World.Add(hero, new Digger());
            World.SetOwner(hero, player);
            Net.SetViewer(player, hero);

            var companion = World.Create();
            World.Add(companion, new Transform { Position = at with { X = at.X - 4, Y = ground.Height + 0.1f }, Scale = new Vector3(0.5f, 1.3f, 0.5f) });
            World.Add(companion, new Model { Tint = new Color32(90, 150, 230) });
            World.Add(companion, new NavAgent { Speed = 4.5f, StoppingDistance = 2.5f });
            World.Add(companion, new Companion { Of = hero });
        }

        _follow -= dt;
        if (_follow > 0) return;
        _follow = 0.5f;
        foreach (var companion in World.Query<Companion>())
        {
            var hero = World.Get<Companion>(companion).Of;
            if (!World.IsAlive(hero)) _gone.Add(companion);
            else Navigation.SetDestination(companion, World.Get<Transform>(hero).Position);
        }
        foreach (var companion in _gone) World.Destroy(companion);
        _gone.Clear();
    }

    public override void OnPlayerConnected(Player player) => _waiting.Add(player);

    public override void OnPlayerDisconnected(Player player)
    {
        _waiting.Remove(player);
        var hero = Net.ViewerOf(player);
        if (World.IsAlive(hero)) World.Destroy(hero);
    }

    [Handler]
    void OnDig(Player from, Dig msg)
    {
        var hero = Net.ViewerOf(from);
        if (!World.IsAlive(hero) || !World.Has<Digger>(hero)) return;
        // the client only asks: how far and how often is decided here
        if (!(Vector3.Distance(msg.Point, World.Get<Transform>(hero).Position) <= Reach)) return;
        ref var digger = ref World.Get<Digger>(hero);
        if (digger.Wait > 0) return;
        digger.Wait = EveryDig;

        if (!msg.PutBack) digger.Carried += Terrain.Lower(msg.Point, radius: 2.2f, meters: 0.35f);
        else if (digger.Carried > 1) digger.Carried -= Terrain.Raise(msg.Point, radius: 2.2f, meters: 0.35f);
    }
}
