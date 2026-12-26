namespace MultiEngine;

/// <summary>Kinds of project files, for <see cref="AssetTypeAttribute"/> (the editor's asset types).</summary>
public enum AssetKind
{
    /// <summary>3D models (.fbx, .obj, .gltf, ...).</summary>
    Model = 2,
    /// <summary>Images (.png, .jpg, .tga, ...).</summary>
    Texture = 3,
    /// <summary>Scenes (.scene).</summary>
    Scene = 4,
    /// <summary>Prefabs (.prefab).</summary>
    Prefab = 5,
    /// <summary>Sounds (.wav, .ogg, .mp3, .flac).</summary>
    Audio = 7,
    /// <summary>Text and data files (.txt, .json, .csv, .xml, .md).</summary>
    Text = 8,
    /// <summary>Shader graphs (.shadergraph).</summary>
    ShaderGraph = 9,
    /// <summary>Materials (.mat).</summary>
    Material = 10,
    /// <summary>Animation assets (.clip, .animator, .blendtree, .retarget, .poselib, .rig).</summary>
    Animation = 11,
    /// <summary>Audio events (.audioevent, in the project's Audio/ folder; package me.audio).</summary>
    AudioEvent = 12,
    /// <summary>UI documents (.meui: screens, HUDs, widget templates; package me.ui).</summary>
    UiDocument = 13,
    /// <summary>UI style sheets (.meuss: shared classes and color tokens; package me.ui).</summary>
    UiStyleSheet = 14,
    /// <summary>Fonts (.ttf, .otf).</summary>
    Font = 15,
    /// <summary>Volume profiles (.volume: post-processing, sky, fog and clouds of a Volume).</summary>
    VolumeProfile = 16,
    /// <summary>Visual effects (.vfx: VFX Graphs, GPU particles; package me.vfx).</summary>
    VisualEffect = 17,
    /// <summary>Terrain data (.terrain: heights, painted layers, holes; package me.terrain).</summary>
    Terrain = 18,
    /// <summary>Terrain materials (.terrainmat: layers and their rules; package me.terrain).</summary>
    TerrainMaterial = 19,
    /// <summary>Maps (.map: scenes and how the server runs copies of them; package me.netcode).</summary>
    Map = 20,
    /// <summary>Foliage (.foliage: instances of one mesh drawn without entities; package me.rendering).</summary>
    Foliage = 21,
    /// <summary>Timed action (.action: ranges, events, root motion, volumes; package me.actions).</summary>
    Action = 22,
    /// <summary>Render textures (.rendertexture: what a camera with a target texture draws into; package me.rendering).</summary>
    RenderTexture = 23,
    /// <summary>Soft body painting (.softbody: which points of a model are held, how far others may move; package me.softbody).</summary>
    SoftBody = 24,
    /// <summary>Vegetation (.vegetation: the plants that cover terrains and their rules; package me.vegetation).</summary>
    Vegetation = 25,
    /// <summary>Vegetation maps (.vegmap: what was painted onto the vegetation of one terrain; package me.vegetation).</summary>
    VegetationMap = 26,
    /// <summary>Baked reflection probes (.reflectionprobe: what a ReflectionProbe saw when it was baked; package me.rendering).</summary>
    ReflectionProbe = 27,
    /// <summary>Light probes (.lightprobes: the baked light of a volume of probes; package me.lightprobes).</summary>
    LightProbes = 28,
    /// <summary>What a lens makes of a bright light (.lensflare).</summary>
    LensFlare = 29,
}

/// <summary>
/// Which kinds of files an <see cref="AssetRef"/> field of a component takes. The inspector's
/// picker lists only those (with previews) and refuses other files dropped on the field.
/// </summary>
/// <remarks>Without it the editor guesses from the field's name ("enemyPrefab" = a prefab).</remarks>
/// <example><code>[AssetType(AssetKind.Prefab)] public AssetRef Enemy;</code></example>
[AttributeUsage(AttributeTargets.Field)]
public sealed class AssetTypeAttribute : Attribute
{
    /// <summary>The kinds of files the field takes.</summary>
    public AssetTypeAttribute(params AssetKind[] kinds) => Kinds = kinds;
    /// <summary>The kinds of files the field takes.</summary>
    public AssetKind[] Kinds { get; }
}

/// <summary>A number field with a slider between <c>min</c> and <c>max</c> in the inspector (values stay in the range).</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class RangeAttribute : Attribute
{
    /// <summary>The range of the value.</summary>
    public RangeAttribute(float min, float max) { Min = min; Max = max; }
    /// <summary>Smallest value.</summary>
    public float Min { get; }
    /// <summary>Largest value.</summary>
    public float Max { get; }
    /// <summary>False: a number field limited to the range, without a slider.</summary>
    public bool Slider { get; set; } = true;
}

/// <summary>A description shown when the mouse is over the field in the inspector.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class TooltipAttribute : Attribute
{
    /// <summary>The description.</summary>
    public TooltipAttribute(string text) => Text = text;
    /// <summary>The description.</summary>
    public string Text { get; }
}

/// <summary>A group title drawn above this field in the inspector.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class HeaderAttribute : Attribute
{
    /// <summary>The title.</summary>
    public HeaderAttribute(string title) => Title = title;
    /// <summary>The title.</summary>
    public string Title { get; }
}

/// <summary>The name the inspector shows for the field (instead of "maxHealth" -> "Max Health").</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class LabelAttribute : Attribute
{
    /// <summary>The shown name.</summary>
    public LabelAttribute(string text) => Text = text;
    /// <summary>The shown name.</summary>
    public string Text { get; }
}

/// <summary>The field is not shown in the inspector (it is still saved and synchronized).</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class HideInInspectorAttribute : Attribute { }

/// <summary>The inspector shows the field but does not let it be changed.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class InspectorReadOnlyAttribute : Attribute { }

/// <summary>A <c>uint</c> (RGBA, 8 bits each, red in the lowest byte) or <c>Vector3</c> (RGB 0..1) field edited as a color.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class ColorFieldAttribute : Attribute { }

/// <summary>A <c>float</c> angle in radians, shown and edited in degrees.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class DegreesAttribute : Attribute { }
