using System.Numerics;
using MultiEngine;

namespace Samples.OrbitingLights;

// Orbiting Lights - the sample of package me.rendering.
//
// Everything visible is a component: Model (mesh, material, tint, rendering layers) and the
// lights (DirectionalLight, PointLight, SpotLight, AreaLight, AmbientLight). The server creates
// and changes them like any other data, they replicate to clients, and the render pipeline
// (me.render.universal) draws whatever the world contains - no rendering calls in game code.
//
// Press Play: a ring of pillars and six colored point lights circling around them.
public sealed class OrbitingLightsSystem : ServerSystem
{
    static readonly uint[] s_colors =
    {
        Rgb(255, 80, 60), Rgb(255, 190, 60), Rgb(120, 255, 90), Rgb(60, 220, 255), Rgb(90, 110, 255), Rgb(230, 90, 255),
    };

    public override void OnStart()
    {
        if (World.Query<Orbit>().Length > 0) return;  // already created (the world outlives a hot reload)

        // a dark floor and a ring of white pillars for the lights to shine on
        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -0.2f, 0), Scale = new Vector3(14, 0.2f, 14) });
        World.Add(floor, new Model { Tint = Rgb(40, 42, 48) });
        for (int i = 0; i < 8; i++)
        {
            float a = i * MathF.Tau / 8;
            var pillar = World.Create();
            World.Add(pillar, new Transform { Position = new Vector3(MathF.Cos(a) * 3, 0, MathF.Sin(a) * 3), Scale = new Vector3(0.6f, 2.5f, 0.6f) });
            World.Add(pillar, new Model());  // white placeholder cube, default material
        }

        // the lights: a PointLight on an entity that orbits; a small glowing cube shows where it is
        for (int i = 0; i < s_colors.Length; i++)
        {
            var light = World.Create();
            World.Add(light, new Transform { Scale = new Vector3(0.15f) });
            World.Add(light, new PointLight { Color = s_colors[i], Intensity = 5e6f /* lumens: bright enough for daylight exposure */, Range = 6f });
            World.Add(light, new Model { Tint = s_colors[i], Flags = Model.FlagNoShadowCasting });
            World.Add(light, new Orbit { Angle = i * MathF.Tau / s_colors.Length, Radius = 4.5f, Speed = i % 2 == 0 ? 0.6f : -0.4f, Height = 0.8f + i % 3 * 0.5f });
        }
        Log.Info("[rendering sample] 8 pillars, 6 orbiting point lights");
    }

    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Orbit>())
        {
            ref var orbit = ref World.Get<Orbit>(e);
            orbit.Angle += orbit.Speed * dt;
            ref var t = ref World.Get<Transform>(e);
            t.Position = new Vector3(MathF.Cos(orbit.Angle) * orbit.Radius, orbit.Height, MathF.Sin(orbit.Angle) * orbit.Radius);
        }
    }

    // colors are packed sRGB 0xAABBGGRR (red in the lowest byte)
    static uint Rgb(byte r, byte g, byte b) => 0xFF000000u | (uint)b << 16 | (uint)g << 8 | r;
}
