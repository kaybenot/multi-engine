using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine.Editor;

/// <summary>
/// A 3D preview inside an editor window written in C#: models posed by an animation clip at a time, other models
/// hung on their bones (a weapon in a hand), and lines and capsules drawn over the picture (hit volumes, paths).
/// The window draws it with one call in <see cref="EditorWindow.OnGui"/>; the mouse orbits (drag) and zooms (wheel).
/// It is the picture the editor's Animation Preview window shows, rendered only in the frames it is drawn. Editor only.
/// </summary>
/// <remarks>
/// <para>Create it once and keep it in a field of the window; build its content with <see cref="AddFigure"/> and
/// <see cref="Attach"/> when what is shown changes (<see cref="Clear"/> first), pose the figures every frame with
/// <see cref="SetMotion"/>, add this frame's lines, then call <see cref="Draw"/>. Call <see cref="Dispose"/> in
/// <see cref="EditorWindow.OnClose"/>; a script build re-creates the window and its preview.</para>
/// <para>Everything is in meters in the preview's own space: a figure stands at its offset (the origin by default)
/// facing where its model faces. Lines live for one frame: add them again before every <see cref="Draw"/>.</para>
/// </remarks>
/// <example>
/// <code>
/// [EditorWindow("Tools/Attack Preview")]
/// public sealed class AttackPreview : EditorWindow
/// {
///     AnimationPreview? _preview;
///     AssetRef _character, _sword, _clips;
///     float _time;
///
///     protected override WindowUndo UndoMode =&gt; WindowUndo.None;
///     protected override void OnClose() =&gt; _preview?.Dispose();
///
///     protected override void OnGui()
///     {
///         if (_preview is null)
///         {
///             _preview = new AnimationPreview();
///             int hero = _preview.AddFigure(_character);
///             _preview.Attach(_sword, hero, "RightHand", new Vector3(-0.12f, 0.08f, 0.02f), Quaternion.Identity);
///             _preview.Frame(new Vector3(0, 1, 0), 1.5f);
///         }
///         Gui.Slider("Time", ref _time, 0, 1);
///         _preview.SetMotion(0, _clips, "slash", _time);
///         if (_preview.TryGetBone(0, "RightHand", out var hand, out var turn))
///             _preview.Capsule(hand, hand + Vector3.Transform(new Vector3(1.2f, 0, 0), turn), 0.08f, new Vector4(1, 0.4f, 0.3f, 1));
///         _preview.Draw(Gui.AvailableWidth, 360);
///     }
/// }
/// </code>
/// </example>
public sealed unsafe class AnimationPreview : IDisposable
{
    private const string Lib = "me.animation.editor";

    [DllImport(Lib, EntryPoint = "meAnimPreviewCreate")] private static extern int NativeCreate();
    [DllImport(Lib, EntryPoint = "meAnimPreviewDestroy")] private static extern void NativeDestroy(int handle);
    [DllImport(Lib, EntryPoint = "meAnimPreviewClear")] private static extern void NativeClear(int handle);
    [DllImport(Lib, EntryPoint = "meAnimPreviewAddFigure")] private static extern int NativeAddFigure(int handle, ulong model);
    [DllImport(Lib, EntryPoint = "meAnimPreviewSetMotion")] private static extern void NativeSetMotion(int handle, int figure, ulong motion, byte* clip, float time);
    [DllImport(Lib, EntryPoint = "meAnimPreviewSetOffset")] private static extern void NativeSetOffset(int handle, int figure, float x, float y, float z);
    [DllImport(Lib, EntryPoint = "meAnimPreviewAttach")] private static extern int NativeAttach(int handle, ulong model, ulong material, int figure, byte* bone, float* position3, float* rotation4);
    [DllImport(Lib, EntryPoint = "meAnimPreviewBone")] private static extern int NativeBone(int handle, int figure, byte* bone, float* position3, float* rotation4);
    [DllImport(Lib, EntryPoint = "meAnimPreviewLine")] private static extern void NativeLine(int handle, float* a3, float* b3, uint rgba, float width);
    [DllImport(Lib, EntryPoint = "meAnimPreviewCapsule")] private static extern void NativeCapsule(int handle, float* a3, float* b3, float radius, uint rgba, float width);
    [DllImport(Lib, EntryPoint = "meAnimPreviewFrame")] private static extern void NativeFrame(int handle, float* center3, float radius);
    [DllImport(Lib, EntryPoint = "meAnimPreviewFrameAll")] private static extern void NativeFrameAll(int handle);
    [DllImport(Lib, EntryPoint = "meAnimPreviewOptions")] private static extern void NativeOptions(int handle, int ground, int grid);
    [DllImport(Lib, EntryPoint = "meAnimPreviewDraw")] private static extern void NativeDraw(int handle, float width, float height);
    [DllImport(Lib, EntryPoint = "meAnimPreviewSave")] private static extern int NativeSave(int handle, byte* path, int size, int transparent);

    private int _handle;
    private bool _ground = true, _grid = true;

    /// <summary>Creates an empty preview.</summary>
    /// <exception cref="InvalidOperationException">Outside the editor, or the Animation package is off.</exception>
    public AnimationPreview()
    {
        if (!EditorApplication.IsEditor) throw new InvalidOperationException("AnimationPreview works in the Multi Engine editor only.");
        _handle = NativeCreate();
        if (_handle == 0) throw new InvalidOperationException("AnimationPreview needs the Animation package (me.animation) in the editor.");
    }

    /// <summary>Whether the floor is drawn (default: yes). Turn it off for a picture of a thing alone (an icon).</summary>
    public bool Ground
    {
        get => _ground;
        set { _ground = value; if (_handle != 0) NativeOptions(_handle, _ground ? 1 : 0, _grid ? 1 : 0); }
    }

    /// <summary>Whether the grid lines are drawn (default: yes).</summary>
    public bool Grid
    {
        get => _grid;
        set { _grid = value; if (_handle != 0) NativeOptions(_handle, _ground ? 1 : 0, _grid ? 1 : 0); }
    }

    /// <summary>Removes every figure and everything hung on them.</summary>
    public void Clear()
    {
        if (_handle != 0) NativeClear(_handle);
    }

    /// <summary>
    /// Adds a model: a skinned one stands in its rest pose until <see cref="SetMotion"/> poses it, a static one is drawn
    /// as it is. Returns its index (0, 1, ...), or -1 when there is no such model.
    /// </summary>
    /// <param name="model">A model file (or its imported mesh).</param>
    public int AddFigure(AssetRef model) => _handle == 0 ? -1 : NativeAddFigure(_handle, model.Id);

    /// <summary>
    /// Poses a figure by a clip at a time. <paramref name="motion"/> is a model file with clips (then
    /// <paramref name="clip"/> names one; empty: its first), a <c>.clip</c> or a <c>.blendtree</c>; none: the rest pose.
    /// </summary>
    /// <param name="figure">The figure's index.</param>
    /// <param name="motion">The file with the animation.</param>
    /// <param name="clip">The clip's name in a model file.</param>
    /// <param name="time">Seconds from the clip's start.</param>
    public void SetMotion(int figure, AssetRef motion, string? clip, float time)
    {
        if (_handle == 0) return;
        fixed (byte* c = Utf8(clip)) NativeSetMotion(_handle, figure, motion.Id, c, time);
    }

    /// <summary>Where a figure stands (default: the origin).</summary>
    /// <param name="figure">The figure's index.</param>
    /// <param name="offset">Its place, in meters.</param>
    public void SetOffset(int figure, Vector3 offset)
    {
        if (_handle != 0) NativeSetOffset(_handle, figure, offset.X, offset.Y, offset.Z);
    }

    /// <summary>
    /// Hangs a model on a bone of a figure, the way an <see cref="Attachment"/> with that bone does in the game: at the
    /// bone's place and rotation (without the bone's scale), moved by the local offset. With <paramref name="figure"/>
    /// -1 the model stands on its own at that place. Returns its index, or -1 (no such figure or bone).
    /// </summary>
    /// <param name="model">The model to draw.</param>
    /// <param name="figure">The figure it hangs on, or -1.</param>
    /// <param name="bone">The bone's name (empty: the figure itself).</param>
    /// <param name="localPosition">Its place in the bone's space, in meters.</param>
    /// <param name="localRotation">Its rotation relative to the bone.</param>
    /// <param name="material">Its material; none: the materials the importer made.</param>
    public int Attach(AssetRef model, int figure, string? bone, Vector3 localPosition, Quaternion localRotation, AssetRef material = default)
    {
        if (_handle == 0) return -1;
        float* p = stackalloc float[3] { localPosition.X, localPosition.Y, localPosition.Z };
        float* r = stackalloc float[4] { localRotation.X, localRotation.Y, localRotation.Z, localRotation.W };
        fixed (byte* b = Utf8(bone)) return NativeAttach(_handle, model.Id, material.Id, figure, b, p, r);
    }

    /// <summary>Where a bone of a figure is in its current pose (the rotation without the bone's scale). False: no such bone.</summary>
    /// <param name="figure">The figure's index.</param>
    /// <param name="bone">The bone's name.</param>
    /// <param name="position">Its place in the preview's space.</param>
    /// <param name="rotation">Its rotation.</param>
    public bool TryGetBone(int figure, string bone, out Vector3 position, out Quaternion rotation)
    {
        position = default;
        rotation = Quaternion.Identity;
        if (_handle == 0) return false;
        float* p = stackalloc float[3];
        float* r = stackalloc float[4];
        fixed (byte* b = Utf8(bone))
            if (NativeBone(_handle, figure, b, p, r) == 0) return false;
        position = new Vector3(p[0], p[1], p[2]);
        rotation = new Quaternion(r[0], r[1], r[2], r[3]);
        return true;
    }

    /// <summary>A line over the picture, for this frame.</summary>
    /// <param name="a">One end, in the preview's space.</param>
    /// <param name="b">The other end.</param>
    /// <param name="color">Red, green, blue, alpha (0..1).</param>
    /// <param name="width">Pixels.</param>
    public void Line(Vector3 a, Vector3 b, Vector4 color, float width = 1.5f)
    {
        if (_handle == 0) return;
        float* pa = stackalloc float[3] { a.X, a.Y, a.Z };
        float* pb = stackalloc float[3] { b.X, b.Y, b.Z };
        NativeLine(_handle, pa, pb, Pack(color), width);
    }

    /// <summary>The outline of a capsule over the picture, for this frame: a segment and a radius (a hit volume).</summary>
    /// <param name="a">One end of the segment.</param>
    /// <param name="b">The other end.</param>
    /// <param name="radius">Meters.</param>
    /// <param name="color">Red, green, blue, alpha (0..1).</param>
    /// <param name="width">Pixels.</param>
    public void Capsule(Vector3 a, Vector3 b, float radius, Vector4 color, float width = 1.5f)
    {
        if (_handle == 0) return;
        float* pa = stackalloc float[3] { a.X, a.Y, a.Z };
        float* pb = stackalloc float[3] { b.X, b.Y, b.Z };
        NativeCapsule(_handle, pa, pb, radius, Pack(color), width);
    }

    /// <summary>Points the camera at a place from far enough to see a ball of that radius (the mouse changes it afterwards).</summary>
    /// <param name="center">What to look at.</param>
    /// <param name="radius">Meters.</param>
    public void Frame(Vector3 center, float radius)
    {
        if (_handle == 0) return;
        float* c = stackalloc float[3] { center.X, center.Y, center.Z };
        NativeFrame(_handle, c, radius);
    }

    /// <summary>
    /// Points the camera at everything the preview holds, close enough to fill the picture: for a thing whose size the
    /// window does not know (an item's model for its icon). It takes effect at the first <see cref="Draw"/> after the
    /// models are loaded.
    /// </summary>
    public void FrameAll()
    {
        if (_handle != 0) NativeFrameAll(_handle);
    }

    /// <summary>Draws the preview at this place of the window (like a <see cref="Gui"/> item), with this frame's lines over it.</summary>
    /// <param name="width">Pixels (e.g. <see cref="Gui.AvailableWidth"/>).</param>
    /// <param name="height">Pixels.</param>
    public void Draw(float width, float height)
    {
        if (_handle != 0) NativeDraw(_handle, width, height);
    }

    /// <summary>
    /// Saves the picture rendered last as a PNG (without the lines): its middle square scaled to
    /// <paramref name="size"/> pixels, or the whole picture with size 0. For icons of items: hide the floor and the
    /// grid, frame the model, draw a frame or two, then save with <paramref name="transparent"/>. False: nothing was
    /// rendered yet or the file cannot be written. Under <c>Assets/</c> call <see cref="EditorAssets.Refresh"/> afterwards.
    /// </summary>
    /// <param name="path">The file, relative to the project ("Assets/Items/Icons/Sword.png") or absolute.</param>
    /// <param name="size">The picture's side in pixels (0: as rendered).</param>
    /// <param name="transparent">Where nothing was drawn the picture is transparent (the background color is left
    /// out; the floor and the grid count as drawn while they are shown); false: opaque, with the background.</param>
    public bool SaveImage(string path, int size = 128, bool transparent = false)
    {
        if (_handle == 0 || string.IsNullOrEmpty(path)) return false;
        string full = Path.IsPathRooted(path) ? path : Path.Combine(EditorAssets.ProjectFolder, path);
        string? folder = Path.GetDirectoryName(full);
        if (!string.IsNullOrEmpty(folder)) Directory.CreateDirectory(folder);
        fixed (byte* p = Utf8(full)) return NativeSave(_handle, p, size, transparent ? 1 : 0) != 0;
    }

    /// <summary>Frees the preview (its renderer and pictures). Call it when the window closes.</summary>
    public void Dispose()
    {
        if (_handle == 0) return;
        NativeDestroy(_handle);
        _handle = 0;
    }

    private static byte[] Utf8(string? text) => Encoding.UTF8.GetBytes((text ?? "") + "\0");

    private static uint Pack(Vector4 color)
    {
        static uint Channel(float v) => (uint)Math.Clamp((int)MathF.Round(v * 255f), 0, 255);
        return (Channel(color.X) << 24) | (Channel(color.Y) << 16) | (Channel(color.Z) << 8) | Channel(color.W);
    }
}
