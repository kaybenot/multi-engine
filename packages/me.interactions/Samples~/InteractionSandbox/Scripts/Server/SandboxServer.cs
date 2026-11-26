using System;
using System.Collections.Generic;
using System.Numerics;
using MultiEngine;

namespace Samples.InteractionSandbox;

// Interaction Sandbox - the server: fighters, the AI, the blows and the arrows.
//
// Each player gets a fighter, a duelist next to it (swings every 1.6 s) and shares the archer 15 m away (shoots every
// 2.5 s). The player swings with Attack and guards with Guard (network input actions: the server gets them with the
// moment they were pressed). A blow is an interaction requested at the moment the blade connects (the Attack window of
// Slash.action); an arrow requests one when its path meets a fighter (me.projectiles). The target judges (TargetView):
// a guard counts when it was pressed in time on the target's own screen, whatever its ping.
public sealed class SandboxServer : ServerSystem
{
    const float Reach = 2.5f;        // m: a blow lands on the nearest fighter this close
    const float SwingEvery = 1.6f;   // s
    const float ShootEvery = 2.5f;   // s
    const float ArrowSpeed = 25f;    // m/s

    struct Blow
    {
        public EntityId Source, Target;
        public long Contact;
    }

    readonly List<Blow> _blows = new();
    int _attack = -1, _guard = -1;
    long _slashWindow;  // from the swing's start to the moment the blade connects
    SandboxSetup _setup;
    EntityId _archer;
    int _players;
    bool _warned;

    public override void OnStart()
    {
        _attack = Inputs.Channel("Player/Attack");
        _guard = Inputs.Channel("Player/Guard");
        if (_attack < 0 || _guard < 0)
            Log.Warn("[sandbox] add the button actions Attack and Guard to the Player map with Network on (Project Settings > Input)");
    }

    public override void OnPlayerConnected(Player player)
    {
        if (!FindSetup()) return;
        var at = new Vector3(5f * _players++, 0f, 0f);
        var hero = Spawn(at, Brain.Player, new Color32(70, 140, 255));
        World.SetOwner(hero, player);
        Net.SetViewer(player, hero);
        Spawn(at + new Vector3(0f, 0f, 2f), Brain.Duelist, new Color32(230, 80, 60));
        if (!World.IsAlive(_archer)) _archer = Spawn(new Vector3(0f, 0f, -15f), Brain.Archer, new Color32(240, 200, 60));
    }

    public override void OnTick(float dt)
    {
        if (!FindSetup()) return;
        foreach (var e in World.Query<Fighter>())
        {
            ref var f = ref World.Get<Fighter>(e);
            switch (f.Brain)
            {
                case Brain.Player: Play(e); break;
                case Brain.Duelist: Duel(e, ref f, dt); break;
                case Brain.Archer: Shoot(e, ref f, dt); break;
            }
        }
        // blows whose blade connects now (on the server's time: the judge's view is the package's business)
        long now = NetTime.Now;
        for (int i = _blows.Count - 1; i >= 0; i--)
        {
            var b = _blows[i];
            if (now < b.Contact) continue;
            _blows.RemoveAt(i);
            if (World.IsAlive(b.Source) && World.IsAlive(b.Target)) Interactions.Request(b.Source, b.Target, InteractionTypes.Slash, b.Contact);
        }
    }

    // A player: its swings and guards from the moment it pressed them.
    void Play(EntityId hero)
    {
        var player = World.OwnerOf(hero);
        foreach (var e in Inputs.ThisTick(player))
        {
            if (!e.Pressed) continue;
            if (e.Channel == _guard) Actions.Start(hero, _setup.Guard, at: e.Time);
            else if (e.Channel == _attack)
            {
                long start = Actions.Start(hero, _setup.Slash, at: e.Time);
                if (start != NetTime.None && Nearest(hero, Reach, Brain.Duelist, out var foe))
                    _blows.Add(new Blow { Source = hero, Target = foe, Contact = start + _slashWindow });
            }
        }
    }

    // The duelist swings at the nearest player close enough.
    void Duel(EntityId duelist, ref Fighter f, float dt)
    {
        if ((f.Timer -= dt) > 0f) return;
        f.Timer = SwingEvery;
        if (!Nearest(duelist, Reach, Brain.Player, out var target)) return;
        long start = Actions.Start(duelist, _setup.Slash);
        if (start != NetTime.None) _blows.Add(new Blow { Source = duelist, Target = target, Contact = start + _slashWindow });
    }

    // The archer shoots at the nearest player in range: aimed where it stands, lifted for the fall.
    void Shoot(EntityId archer, ref Fighter f, float dt)
    {
        if ((f.Timer -= dt) > 0f) return;
        f.Timer = ShootEvery;
        if (!Nearest(archer, 40f, Brain.Player, out var target)) return;
        var from = World.Get<Transform>(archer).Position + new Vector3(0f, 1.5f, 0f);
        var to = World.Get<Transform>(target).Position + new Vector3(0f, 1.2f, 0f);
        var gravity = new Vector3(0f, -9.81f, 0f);
        float time = Vector3.Distance(from, to) / ArrowSpeed;
        var velocity = (to - from) / time - gravity * (time * 0.5f);
        Projectiles.SpawnBallistic(new BallisticSpec
        {
            Origin = from, Velocity = velocity, Gravity = gravity, Radius = 0.08f, MaxLifetime = 3f,
            Owner = archer, Type = (uint)ProjectileTypes.Arrow, Interaction = (uint)InteractionTypes.Arrow,
        });
    }

    // What happened: the score, a staggered attacker, an arrow that flies back.
    [Handler]
    void OnResolved(in InteractionResolved r)
    {
        if (!World.IsAlive(r.Target)) return;
        ref var target = ref World.Get<Fighter>(r.Target);
        switch (r.Outcome)
        {
            case Outcomes.Hit:
                ++target.Hits;
                break;
            case Outcomes.Blocked:
                ++target.Saves;
                Actions.Interrupt(r.Source);  // the attacker reels back
                break;
            case Outcomes.Deflected:
                ++target.Saves;
                break;
        }
        if (r.Type != InteractionTypes.Arrow) return;
        uint arrow = Projectiles.FromPayload(r);
        if (r.Outcome != Outcomes.Deflected)
        {
            Projectiles.Remove(arrow);
            return;
        }
        // back where it came from, faster, now the defender's: from the moment of contact, as the target saw it
        if (Projectiles.TryGetPosition(arrow, out var a, r.Contact - 20 * NetTime.Millisecond) && Projectiles.TryGetPosition(arrow, out var b, r.Contact))
            Projectiles.Redirect(arrow, -(b - a) / 0.02f * 1.2f, newOwner: r.Target, at: r.Contact);
    }

    EntityId Spawn(Vector3 at, Brain brain, Color32 tint)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = at, Rotation = Quaternion.Identity, Scale = new Vector3(0.8f, 1.8f, 0.8f) });
        World.Add(e, new Model { Tint = tint, Layers = 1 });
        World.Add(e, new NetFidelity { Reach = 3f });                    // a group with whoever is close: one view delay
        World.Add(e, new HistoryShape { Radius = 0.4f, Height = 1.8f });  // hit by arrows where it was
        World.Add(e, new Fighter { Brain = brain, Timer = brain == Brain.Archer ? 3f : 1f });
        return e;
    }

    bool Nearest(EntityId self, float range, Brain brain, out EntityId found)
    {
        found = EntityId.None;
        var at = World.Get<Transform>(self).Position;
        float best = range;
        foreach (var e in World.Query<Fighter>())
        {
            if (e == self || World.Get<Fighter>(e).Brain != brain) continue;
            float d = Vector3.Distance(at, World.Get<Transform>(e).Position);
            if (d >= best) continue;
            best = d;
            found = e;
        }
        return found.IsValid;
    }

    bool FindSetup()
    {
        if (_slashWindow > 0) return true;
        foreach (var e in World.Query<SandboxSetup>())
        {
            _setup = World.Get<SandboxSetup>(e);
            if (Actions.NextWindow(_setup.Slash, ActionTags.Attack, 0, out long begin, out _)) _slashWindow = Math.Max(1, begin);
        }
        if (_slashWindow == 0 && !_warned)
        {
            _warned = true;
            Log.Warn("[sandbox] open InteractionSandbox.scene (its Sandbox entity points at Slash.action and Guard.action)");
        }
        return _slashWindow > 0;
    }
}
