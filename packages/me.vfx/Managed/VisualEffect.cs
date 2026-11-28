using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>Switches of a <see cref="VisualEffect"/>.</summary>
[Flags]
public enum VisualEffectFlags : uint
{
    /// <summary>Playing.</summary>
    None = 0,
    /// <summary>Spawning stopped (the graph's "OnStop" event): the living particles finish their lives. Clear it to
    /// play again ("OnPlay").</summary>
    Stopped = 1u << 0,
    /// <summary>The simulation is frozen.</summary>
    Paused = 1u << 1,
}

/// <summary>
/// Plays a visual effect (a VFX Graph, .vfx) at the entity's <see cref="Transform"/> (C++: me::VisualEffect,
/// package me.vfx). Particles are simulated and drawn on the GPU of each client; the component replicates, so
/// what the server sets (start, stop, play again, property values) every player sees.
/// </summary>
/// <remarks>Game code usually goes through <see cref="VisualEffects"/>: <c>Play</c> / <c>Stop</c> /
/// <c>Restart</c>, <c>SetProperty</c>, <c>SendEvent</c> and <c>PlayOneShot</c> for effects without an entity
/// (explosions, impacts).</remarks>
[Component("MultiEngine.VisualEffect")]
public partial struct VisualEffect : IComponent
{
    /// <summary>The effect (a .vfx asset).</summary>
    [Sync(SyncMode.Reliable)] [AssetType(AssetKind.VisualEffect)] public AssetRef Effect;
    /// <summary>Stopped / paused.</summary>
    [Sync(SyncMode.Reliable)] public VisualEffectFlags Flags;
    /// <summary>Simulation speed (1 = normal, 0.5 = slow motion).</summary>
    [Sync(SyncMode.Reliable)] public float PlayRate;
    /// <summary>0: different particles every play; another value: the same ones every time (and on every client).</summary>
    [Sync(SyncMode.Reliable)] public uint Seed;
    /// <summary>Change it (e.g. +1) to play the effect again from the start; <see cref="VisualEffects.Restart"/> does.</summary>
    [Sync(SyncMode.Reliable)] public uint Restart;
    /// <summary>Values of the effect's exposed properties: <c>"Rate=40;Color=1,0.5,0.2,1"</c> (names as on the graph's
    /// blackboard). <see cref="VisualEffects.SetProperty(EntityId, string, float)"/> edits it.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Properties;

    /// <summary>An effect that plays at normal speed.</summary>
    public VisualEffect()
    {
        Effect = default;
        Flags = VisualEffectFlags.None;
        PlayRate = 1;
        Seed = 0;
        Restart = 0;
        Properties = default;
    }
}

/// <summary>
/// Visual effects from game code, on the server and on clients:
/// <list type="bullet">
/// <item><see cref="Play"/>, <see cref="Stop"/>, <see cref="Restart"/> and <see cref="SetProperty(EntityId, string, float)"/>
/// change the entity's <see cref="VisualEffect"/>: on the server they replicate to every client.</item>
/// <item><see cref="SendEvent"/> sends a named event to an entity's effect (the graph's Spawn contexts that listen to
/// it start or stop, Event contexts of that name spawn particles at the given position). From the server it is sent
/// to the players near the entity.</item>
/// <item><see cref="PlayOneShot"/> plays an effect without an entity (an impact, an explosion); it goes away when it is
/// finished. From the server it is sent to the players in range.</item>
/// <item><see cref="SetLocalProperty(EntityId, string, Vector4)"/> changes a property on this client only (e.g. how
/// strongly the local player's own aura glows), on top of the replicated values.</item>
/// </list>
/// Effects only run on clients: the server never simulates particles.
/// </summary>
/// <example>
/// <code>
/// // the effects: AssetRef fields of a component, set in the inspector (there are no generated constants for .vfx files)
/// // [AssetType(AssetKind.VisualEffect)] public AssetRef TorchFire, Impact;
///
/// // server: a torch that can be lit and put out
/// VisualEffects.Play(torch, fx.TorchFire);
/// VisualEffects.Stop(torch);                       // flames die down, sparks finish flying
///
/// // client or server: an impact where a bullet hit
/// VisualEffects.PlayOneShot(fx.Impact, hit.Position, rotation: new Vector3(0, yaw, 0));
///
/// // a burst from an effect that keeps running
/// VisualEffects.SendEvent(forge, "Hammer", position: anvilTop, count: 40);
/// VisualEffects.SetProperty(forge, "Heat", 0.8f);
/// </code>
/// </example>
public static unsafe class VisualEffects
{
    [DllImport("me.vfx", EntryPoint = "meVfxSendEvent")]
    private static extern void NativeSendEvent(void* host, int isServer, uint entity, byte* name, float* position3, float* color4, float* velocity3, uint count);

    [DllImport("me.vfx", EntryPoint = "meVfxSetProperty")]
    private static extern void NativeSetProperty(void* host, int isServer, uint entity, byte* name, float* value4);

    [DllImport("me.vfx", EntryPoint = "meVfxClearProperties")]
    private static extern void NativeClearProperties(void* host, int isServer, uint entity);

    [DllImport("me.vfx", EntryPoint = "meVfxPlayOneShot")]
    private static extern ulong NativePlayOneShot(void* host, int isServer, ulong asset, float* position3, float* rotation3, float scale, uint follow, uint seed,
                                                  byte** names, float* values, int count);

    [DllImport("me.vfx", EntryPoint = "meVfxOneShotEvent")]
    private static extern void NativeOneShotEvent(ulong id, byte* name, float* position3, float* color4, float* velocity3, uint count);

    [DllImport("me.vfx", EntryPoint = "meVfxStopOneShot")]
    private static extern void NativeStopOneShot(ulong id);

    [DllImport("me.vfx", EntryPoint = "meVfxAliveCount")]
    private static extern uint NativeAliveCount(void* host, int isServer, uint entity);

    [DllImport("me.vfx", EntryPoint = "meVfxOneShotAliveCount")]
    private static extern uint NativeOneShotAliveCount(ulong id);

    internal static byte* Utf8(string text)
    {
        int n = Encoding.UTF8.GetByteCount(text);
        byte* p = (byte*)Marshal.AllocHGlobal(n + 1);
        Encoding.UTF8.GetBytes(text, new Span<byte>(p, n));
        p[n] = 0;
        return p;
    }

    // ------------------------------------------------------------------ the component

    /// <summary>Plays an entity's effect (adding a <see cref="VisualEffect"/> if needed). Server: it replicates.</summary>
    /// <param name="entity">The entity (its Transform places the effect).</param>
    /// <param name="effect">The effect; none = the component's own.</param>
    public static void Play(EntityId entity, AssetRef effect = default)
    {
        var world = CurrentWorld.World;
        ref var v = ref world.Has<VisualEffect>(entity) ? ref world.Get<VisualEffect>(entity) : ref world.Add(entity, new VisualEffect());
        if (effect.IsValid && v.Effect != effect)
        {
            v.Effect = effect;
            v.Restart++;
        }
        v.Flags &= ~(VisualEffectFlags.Stopped | VisualEffectFlags.Paused);
    }

    /// <summary>Stops spawning (the graph's "OnStop"): living particles finish their lives.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    public static void Stop(EntityId entity)
    {
        var world = CurrentWorld.World;
        if (world.Has<VisualEffect>(entity)) world.Get<VisualEffect>(entity).Flags |= VisualEffectFlags.Stopped;
    }

    /// <summary>Plays the effect again from the start: every particle goes, "OnPlay" is sent.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    public static void Restart(EntityId entity)
    {
        var world = CurrentWorld.World;
        if (!world.Has<VisualEffect>(entity)) return;
        ref var v = ref world.Get<VisualEffect>(entity);
        v.Restart++;
        v.Flags &= ~VisualEffectFlags.Stopped;
    }

    /// <summary>Freezes or resumes the simulation.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="paused">True: frozen.</param>
    public static void SetPaused(EntityId entity, bool paused)
    {
        var world = CurrentWorld.World;
        if (!world.Has<VisualEffect>(entity)) return;
        ref var v = ref world.Get<VisualEffect>(entity);
        v.Flags = paused ? v.Flags | VisualEffectFlags.Paused : v.Flags & ~VisualEffectFlags.Paused;
    }

    /// <summary>Sets an exposed property of an entity's effect (in the component: on the server it replicates).
    /// Colors are sRGB like in the inspector. The component holds 64 characters of values: for many or fast-changing
    /// values on one client use <see cref="SetLocalProperty(EntityId, string, Vector4)"/>.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="name">The property's name on the graph's blackboard ("Rate").</param>
    /// <param name="value">x, y, z, w (unused components: 0).</param>
    /// <exception cref="InvalidOperationException">The values do not fit into the component any more.</exception>
    public static void SetProperty(EntityId entity, string name, Vector4 value)
    {
        var world = CurrentWorld.World;
        if (!world.Has<VisualEffect>(entity)) return;
        ref var v = ref world.Get<VisualEffect>(entity);
        string text = Format(Parse(v.Properties.ToString()), name, value);
        if (Encoding.UTF8.GetByteCount(text) >= FixedString64.Capacity)
            throw new InvalidOperationException($"the property values of entity {entity.Value} do not fit into 63 characters: '{text}'");
        v.Properties = text;
    }

    /// <summary>Sets a float property (see <see cref="SetProperty(EntityId, string, Vector4)"/>).</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="name">The property's name.</param>
    /// <param name="value">The value.</param>
    public static void SetProperty(EntityId entity, string name, float value) => SetProperty(entity, name, new Vector4(value, 0, 0, 0));

    /// <summary>Sets a vector property (see <see cref="SetProperty(EntityId, string, Vector4)"/>).</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="name">The property's name.</param>
    /// <param name="value">The value.</param>
    public static void SetProperty(EntityId entity, string name, Vector3 value) => SetProperty(entity, name, new Vector4(value, 0));

    /// <summary>Sets a property on this client only (not replicated; wins over the component's value). No-op on the server.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="name">The property's name.</param>
    /// <param name="value">x, y, z, w (colors: sRGB r, g, b, a).</param>
    public static void SetLocalProperty(EntityId entity, string name, Vector4 value)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* n = Utf8(name);
        float* v = stackalloc float[4] { value.X, value.Y, value.Z, value.W };
        try { NativeSetProperty((void*)CurrentWorld.NativeHost, 0, entity.Value, n, v); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>Sets a float property on this client only.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="name">The property's name.</param>
    /// <param name="value">The value.</param>
    public static void SetLocalProperty(EntityId entity, string name, float value) => SetLocalProperty(entity, name, new Vector4(value, 0, 0, 0));

    /// <summary>Forgets every property set with <see cref="SetLocalProperty(EntityId, string, Vector4)"/> on this client.</summary>
    /// <param name="entity">The entity.</param>
    public static void ClearLocalProperties(EntityId entity)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        NativeClearProperties((void*)CurrentWorld.NativeHost, 0, entity.Value);
    }

    // ------------------------------------------------------------------ events

    /// <summary>Sends an event to an entity's effect: Spawn contexts listening to <paramref name="name"/> start (or stop),
    /// Event contexts named <paramref name="name"/> spawn <paramref name="count"/> particles with the event's position,
    /// color and velocity as their source attributes. On the server it goes to the players near the entity.</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <param name="name">The event ("OnPlay", "OnStop" or one of the graph's own).</param>
    /// <param name="position">Where (world space; null: the effect's position).</param>
    /// <param name="color">The particles' source color (linear; null: white).</param>
    /// <param name="velocity">Their source velocity.</param>
    /// <param name="count">Particles to spawn (0: the Event context's own count).</param>
    public static void SendEvent(EntityId entity, string name, Vector3? position = null, Vector4? color = null, Vector3? velocity = null, uint count = 0)
    {
        if (!CurrentWorld.Exists) return;
        if (CurrentWorld.IsServer)
        {
            var net = CurrentWorld.Service<VfxServerState>().Net;
            net?.SendNearby(entity, new VfxEventMessage(entity, name, position ?? Vector3.Zero, position.HasValue, color ?? Vector4.One,
                                                        velocity ?? Vector3.Zero, count));
            return;
        }
        SendNative(entity, 0, name, position, color, velocity, count);
    }

    internal static void SendNative(EntityId entity, ulong oneShot, string name, Vector3? position, Vector4? color, Vector3? velocity, uint count)
    {
        byte* n = Utf8(name);
        float* p = stackalloc float[3];
        float* c = stackalloc float[4];
        float* v = stackalloc float[3];
        if (position is Vector3 pp) { p[0] = pp.X; p[1] = pp.Y; p[2] = pp.Z; }
        if (color is Vector4 cc) { c[0] = cc.X; c[1] = cc.Y; c[2] = cc.Z; c[3] = cc.W; }
        if (velocity is Vector3 vv) { v[0] = vv.X; v[1] = vv.Y; v[2] = vv.Z; }
        try
        {
            if (oneShot != 0)
                NativeOneShotEvent(oneShot, n, position.HasValue ? p : null, color.HasValue ? c : null, velocity.HasValue ? v : null, count);
            else
                NativeSendEvent((void*)CurrentWorld.NativeHost, 0, entity.Value, n, position.HasValue ? p : null, color.HasValue ? c : null,
                                velocity.HasValue ? v : null, count);
        }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    // ------------------------------------------------------------------ one-shots

    /// <summary>Plays an effect without an entity. It goes away when it is finished (nothing spawns any more and no
    /// particle is left), so give one-shots finite Spawn contexts (bursts, or a loop count). On the server it is sent
    /// to the players within <paramref name="range"/>; each of them plays it.</summary>
    /// <param name="effect">The effect (.vfx).</param>
    /// <param name="position">Where (world space).</param>
    /// <param name="rotation">Yaw, pitch, roll in radians (like <see cref="Transform"/>).</param>
    /// <param name="scale">Uniform scale.</param>
    /// <param name="follow">An entity it moves with (position is then an offset from it); none = stays.</param>
    /// <param name="range">Server only: meters around the position within which players get it.</param>
    /// <param name="seed">0: random; another value: the same particles on every client.</param>
    /// <param name="properties">Values of exposed properties: <c>("Color", new Vector4(1, 0, 0, 1))</c>.</param>
    /// <returns>The effect on this client (invalid on the server).</returns>
    public static VisualEffectInstance PlayOneShot(AssetRef effect, Vector3 position, Vector3 rotation = default, float scale = 1f, EntityId follow = default,
                                                   float range = 80f, uint seed = 0, params (string Name, Vector4 Value)[] properties)
    {
        if (!CurrentWorld.Exists || !effect.IsValid) return default;
        if (CurrentWorld.IsServer)
        {
            var state = CurrentWorld.Service<VfxServerState>();
            if (state.Net is not { } net) return default;
            var message = new VfxOneShotMessage(effect, position, rotation, scale, follow, seed, properties.Length > 0 ? Format(properties) : "");
            var world = CurrentWorld.World;
            float range2 = range * range;
            Vector3 at = follow.IsValid && world.IsAlive(follow) && world.Has<Transform>(follow) ? world.Get<Transform>(follow).Position + position : position;
            foreach (var player in state.Players)
            {
                var viewer = net.ViewerOf(player);
                if (viewer.IsValid && world.IsAlive(viewer) && world.Has<Transform>(viewer) &&
                    Vector3.DistanceSquared(world.Get<Transform>(viewer).Position, at) > range2)
                    continue;
                net.Send(player, message);
            }
            return default;
        }
        return PlayNative(effect, position, rotation, scale, follow, seed, properties);
    }

    internal static VisualEffectInstance PlayNative(AssetRef effect, Vector3 position, Vector3 rotation, float scale, EntityId follow, uint seed,
                                                    (string Name, Vector4 Value)[] properties)
    {
        int count = properties.Length;
        byte** names = stackalloc byte*[Math.Max(1, count)];
        float* values = stackalloc float[Math.Max(1, count) * 4];
        try
        {
            for (int i = 0; i < count; i++)
            {
                names[i] = Utf8(properties[i].Name);
                values[i * 4] = properties[i].Value.X;
                values[i * 4 + 1] = properties[i].Value.Y;
                values[i * 4 + 2] = properties[i].Value.Z;
                values[i * 4 + 3] = properties[i].Value.W;
            }
            float* p = stackalloc float[3] { position.X, position.Y, position.Z };
            float* r = stackalloc float[3] { rotation.X, rotation.Y, rotation.Z };
            return new VisualEffectInstance(NativePlayOneShot((void*)CurrentWorld.NativeHost, 0, effect.Id, p, r, scale, follow.Value, seed, names, values, count));
        }
        finally
        {
            for (int i = 0; i < count; i++) Marshal.FreeHGlobal((nint)names[i]);
        }
    }

    /// <summary>Living particles of an entity's effect on this client (a few frames old; 0 on the server).</summary>
    /// <param name="entity">An entity with a <see cref="VisualEffect"/>.</param>
    /// <returns>The sum over the effect's systems.</returns>
    public static uint AliveParticles(EntityId entity) =>
        CurrentWorld.Exists && !CurrentWorld.IsServer ? NativeAliveCount((void*)CurrentWorld.NativeHost, 0, entity.Value) : 0;

    internal static uint OneShotAlive(ulong id) => NativeOneShotAliveCount(id);
    internal static void StopOneShot(ulong id) => NativeStopOneShot(id);

    // ------------------------------------------------------------------ "Name=1,2,3;Other=4"

    internal static List<(string Name, Vector4 Value)> Parse(string text)
    {
        var list = new List<(string, Vector4)>();
        foreach (var item in text.Split(';', StringSplitOptions.RemoveEmptyEntries))
        {
            int eq = item.IndexOf('=');
            if (eq <= 0) continue;
            var parts = item[(eq + 1)..].Split(',');
            float Get(int i) => i < parts.Length && float.TryParse(parts[i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var f) ? f : 0f;
            list.Add((item[..eq].Trim(), new Vector4(Get(0), Get(1), Get(2), Get(3))));
        }
        return list;
    }

    private static string Format(List<(string Name, Vector4 Value)> list, string name, Vector4 value)
    {
        int at = list.FindIndex(p => p.Name == name);
        if (at >= 0) list[at] = (name, value);
        else list.Add((name, value));
        return Format(list.ToArray());
    }

    internal static string Format((string Name, Vector4 Value)[] list)
    {
        var sb = new StringBuilder();
        foreach (var (n, v) in list)
        {
            if (sb.Length > 0) sb.Append(';');
            sb.Append(n).Append('=');
            float[] c = { v.X, v.Y, v.Z, v.W };
            int last = 3;
            while (last > 0 && c[last] == 0) last--;
            for (int i = 0; i <= last; i++)
            {
                if (i > 0) sb.Append(',');
                sb.Append(c[i].ToString("R", System.Globalization.CultureInfo.InvariantCulture));
            }
        }
        return sb.ToString();
    }
}

/// <summary>A one-shot effect playing on this client (<see cref="VisualEffects.PlayOneShot"/>).</summary>
/// <param name="Id">The effect (0: none).</param>
public readonly record struct VisualEffectInstance(ulong Id)
{
    /// <summary>A real effect (not what the server or a failed call returned).</summary>
    public bool IsValid => Id != 0;
    /// <summary>Living particles (a few frames old).</summary>
    public uint AliveParticles => IsValid ? VisualEffects.OneShotAlive(Id) : 0;
    /// <summary>Stops spawning ("OnStop"); it goes away when its particles are gone.</summary>
    public void Stop()
    {
        if (IsValid) VisualEffects.StopOneShot(Id);
    }
    /// <summary>Sends an event to it (see <see cref="VisualEffects.SendEvent"/>).</summary>
    /// <param name="name">The event.</param>
    /// <param name="position">Where (null: the effect's position).</param>
    /// <param name="count">Particles to spawn (0: the Event context's count).</param>
    public void SendEvent(string name, Vector3? position = null, uint count = 0)
    {
        if (IsValid) VisualEffects.SendNative(default, Id, name, position, null, null, count);
    }
}
