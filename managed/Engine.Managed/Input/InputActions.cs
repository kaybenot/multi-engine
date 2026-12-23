using System.Numerics;
using System.Text.Json.Nodes;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>What an <see cref="InputAction"/> gives: a button, one number or two.</summary>
public enum InputActionType
{
    /// <summary>Pressed or not (jump, attack, open the map). Read <see cref="InputAction.Triggered"/> or <see cref="InputAction.IsPressed"/>.</summary>
    Button,
    /// <summary>One number, e.g. -1..1 (zoom, throttle). Read <see cref="InputAction.Value"/>.</summary>
    Axis,
    /// <summary>Two numbers, e.g. movement or looking around. Read <see cref="InputAction.Vector"/>.</summary>
    Vector2,
}

/// <summary>When a <see cref="InputActionType.Button"/> action counts as <see cref="InputAction.Triggered"/>.</summary>
public enum InputInteraction
{
    /// <summary>In the frame it is pressed (the default).</summary>
    Press,
    /// <summary>In the frame it is let go.</summary>
    Release,
    /// <summary>Once it has been held for <see cref="InputAction.HoldTime"/> seconds (still held).</summary>
    Hold,
    /// <summary>When it is let go within <see cref="InputAction.TapTime"/> seconds of being pressed.</summary>
    Tap,
    /// <summary>On the last of <see cref="InputAction.TapCount"/> quick taps (double tap: 2), each within
    /// <see cref="InputAction.TapTime"/> and no more than <see cref="InputAction.TapGap"/> seconds apart.</summary>
    MultiTap,
}

/// <summary>
/// One binding of an action: a single control (<see cref="Path"/>), or a composite made of several
/// (<see cref="Composite"/> with <see cref="Parts"/>): <c>1DAxis</c> (negative, positive), <c>2DVector</c>
/// (up, down, left, right) or <c>Modifier</c> (modifier, binding: the binding only counts while the
/// modifier is held, e.g. right mouse button + mouse movement).
/// </summary>
public sealed class InputBinding
{
    internal InputBinding(string? path, string? composite, Dictionary<string, string> parts, Vector2 scale)
    {
        Path = path;
        Composite = composite;
        PartsByName = parts;
        Scale = scale;
    }

    internal Dictionary<string, string> PartsByName;

    /// <summary>The control, e.g. <c>Keyboard/Space</c>; null for a composite.</summary>
    public string? Path { get; internal set; }
    /// <summary><c>1DAxis</c>, <c>2DVector</c> or <c>Modifier</c>; null for a single control.</summary>
    public string? Composite { get; }
    /// <summary>The controls of a composite by part name (<c>up</c> → <c>Keyboard/W</c>).</summary>
    public IReadOnlyDictionary<string, string> Parts => PartsByName;
    /// <summary>Multiplier of the value (X, Y); negative inverts, e.g. (1, -1) for an inverted look.</summary>
    public Vector2 Scale { get; }

    /// <summary>Readable text for menus: <c>Space</c>, <c>W/S/A/D</c>, <c>Right Button + Movement</c>.</summary>
    public string DisplayName
    {
        get
        {
            static string Name(string? path) => InputControls.Find(path)?.DisplayName ?? path ?? "?";
            return Composite switch
            {
                null => Name(Path),
                "2DVector" => string.Join("/", new[] { "up", "down", "left", "right" }.Select(p => Name(PartsByName.GetValueOrDefault(p)))),
                "1DAxis" => $"{Name(PartsByName.GetValueOrDefault("negative"))}/{Name(PartsByName.GetValueOrDefault("positive"))}",
                "Modifier" => $"{Name(PartsByName.GetValueOrDefault("modifier"))} + {Name(PartsByName.GetValueOrDefault("binding"))}",
                _ => Composite,
            };
        }
    }

    // resolved controls (null = unknown path, reads as zero)
    internal InputControl? Control;
    internal InputControl?[] PartControls = Array.Empty<InputControl?>();

    internal void Resolve()
    {
        Control = InputControls.Find(Path);
        PartControls = Composite switch
        {
            "2DVector" => new[] { Part("up"), Part("down"), Part("left"), Part("right") },
            "1DAxis" => new[] { Part("negative"), Part("positive") },
            "Modifier" => new[] { Part("modifier"), Part("binding") },
            _ => Array.Empty<InputControl?>(),
        };
        InputControl? Part(string name) => InputControls.Find(PartsByName.GetValueOrDefault(name));
    }
}

/// <summary>
/// A named thing the player does (Jump, Move, Look), bound to keys, buttons and sticks in
/// Project Settings > Input. Get it with <see cref="Input.Action(string)"/> in a client system and
/// read it in <see cref="GameSystem.OnTick"/>: actions are evaluated once per frame, before any system runs.
/// </summary>
/// <example>
/// <code>
/// if (Input.Action("Jump").Triggered) jump = true;
/// Vector2 move = Input.Action("Move").Vector;
/// if (Input.Action("Interact").HoldProgress > 0) ShowProgressBar(Input.Action("Interact").HoldProgress);
/// </code>
/// </example>
public sealed class InputAction
{
    internal InputAction(InputActionMap map, string name, InputActionType type)
    {
        Map = map;
        Name = name;
        Type = type;
    }

    /// <summary>The action's name in its map, e.g. <c>Jump</c>.</summary>
    public string Name { get; }
    /// <summary>The map the action belongs to.</summary>
    public InputActionMap Map { get; }
    /// <summary>Button, Axis or Vector2.</summary>
    public InputActionType Type { get; }
    /// <summary>When a button action is <see cref="Triggered"/>.</summary>
    public InputInteraction Interaction { get; internal set; }
    /// <summary>Hold: seconds it has to be held.</summary>
    public float HoldTime { get; internal set; } = 0.4f;
    /// <summary>Tap / MultiTap: the longest press that still counts as a tap, in seconds.</summary>
    public float TapTime { get; internal set; } = 0.2f;
    /// <summary>MultiTap: the longest pause between taps, in seconds.</summary>
    public float TapGap { get; internal set; } = 0.3f;
    /// <summary>MultiTap: how many taps (2 = double tap).</summary>
    public int TapCount { get; internal set; } = 2;
    /// <summary>Marked Network in Project Settings &gt; Input: every press, release and change of value goes to the server
    /// in the input stream with its exact time (<see cref="Inputs"/>).</summary>
    public bool Network { get; internal set; }
    /// <summary>Its channel in the input stream (<see cref="Inputs.Channel"/>); -1 when it is not a network action.</summary>
    public int NetworkChannel { get; internal set; } = -1;
    internal Vector2 NetworkSent;  // the value the stream last carried
    /// <summary>The bindings (with the player's own changes, see <see cref="SetBinding"/>).</summary>
    public IReadOnlyList<InputBinding> Bindings => BindingList;
    internal readonly List<InputBinding> BindingList = new();
    internal readonly List<InputBinding> Defaults = new();  // as in Project Settings

    /// <summary>
    /// Button: the interaction completed this frame (pressed, released, held long enough, tapped).
    /// Axis / Vector2: the value is not zero this frame.
    /// </summary>
    public bool Triggered { get; private set; }
    /// <summary>Held down now (past the press point), whatever the interaction.</summary>
    public bool IsPressed { get; private set; }
    /// <summary>Went down this frame.</summary>
    public bool WasPressed { get; private set; }
    /// <summary>Went up this frame.</summary>
    public bool WasReleased { get; private set; }
    /// <summary>Axis: the value. Button: 0..1 (a trigger gives values in between). Vector2: the length of <see cref="Vector"/>.</summary>
    public float Value { get; private set; }
    /// <summary>Vector2: the value (X right, Y up). Button / Axis: (<see cref="Value"/>, 0).</summary>
    public Vector2 Vector { get; private set; }
    /// <summary>Hold: how far the hold is, 0..1 while held (1 = triggered); 0 otherwise.</summary>
    public float HoldProgress => Interaction == InputInteraction.Hold && IsPressed ? Math.Clamp(_heldFor / MathF.Max(HoldTime, 1e-4f), 0, 1) : 0;
    /// <summary>False while its map is disabled (then it reads as not pressed and zero).</summary>
    public bool Enabled => Map.Enabled;

    /// <summary>
    /// Changes a binding for this player (a key rebinding menu). Saved in the client's Prefs and
    /// restored the next time; <see cref="ResetBinding"/> goes back to Project Settings.
    /// </summary>
    /// <param name="index">Which binding (<see cref="Bindings"/>).</param>
    /// <param name="path">The new control, e.g. <c>Keyboard/E</c> (<see cref="Input.PressedControl"/> gives the one just pressed).</param>
    /// <param name="part">For a composite: which part (<c>up</c>, <c>negative</c>, <c>modifier</c>, ...).</param>
    /// <exception cref="ArgumentException">Unknown control, index or part.</exception>
    public void SetBinding(int index, string path, string? part = null)
    {
        if (InputControls.Find(path) is null) throw new ArgumentException($"unknown control '{path}'", nameof(path));
        if ((uint)index >= (uint)BindingList.Count) throw new ArgumentException($"{Name} has no binding {index}", nameof(index));
        var b = BindingList[index];
        if (part is null)
        {
            if (b.Composite != null) throw new ArgumentException($"binding {index} of {Name} is a {b.Composite}: name the part", nameof(part));
            b.Path = path;
        }
        else
        {
            if (!b.PartsByName.ContainsKey(part)) throw new ArgumentException($"binding {index} of {Name} has no part '{part}'", nameof(part));
            b.PartsByName[part] = path;
        }
        b.Resolve();
        Map.Owner.SaveOverrides();
    }

    /// <summary>Puts one binding back as it is in Project Settings.</summary>
    /// <param name="index">Which binding.</param>
    public void ResetBinding(int index)
    {
        if ((uint)index >= (uint)BindingList.Count || index >= Defaults.Count) return;
        BindingList[index] = InputSettingsReader.Copy(Defaults[index]);
        Map.Owner.SaveOverrides();
    }

    internal string Key => Map.Name + "/" + Name;

    // --- evaluation
    private bool _down;
    private float _heldFor;
    private bool _holdDone;
    private int _taps;
    private float _sinceTap;

    internal void Reset()
    {
        Triggered = IsPressed = WasPressed = WasReleased = false;
        Value = 0;
        Vector = default;
        _down = _holdDone = false;
        _heldFor = _sinceTap = 0;
        _taps = 0;
    }

    // "Map/Action" and "Action" in UTF-8: what simulated input (NativeInput.Simulated) names
    private byte[]? _keyUtf8, _nameUtf8;
    // the same names as the game UI's on-screen controls give them (NativeOnScreenControl.Action)
    private uint _keyHash, _nameHash;

    // FNV-1a of the UTF-8 name: me::inputActionHash (core/include/me/core/Input.h)
    internal static uint Hash(string name)
    {
        uint h = 2166136261;
        foreach (byte b in System.Text.Encoding.UTF8.GetBytes(name)) h = (h ^ b) * 16777619;
        return h;
    }

    // devices = false: the view has no focus, only simulated input counts
    internal unsafe void Update(NativeInput* s, float dt, in InputControls.Shaping shaping, bool devices = true)
    {
        Vector2 best = default;
        bool pressedFlag = false;
        if (devices)
            foreach (var b in BindingList)
            {
                var v = ReadBinding(b, s, shaping, out bool p);
                pressedFlag |= p;
                if (v.LengthSquared() > best.LengthSquared()) best = v;
            }
        if (s->SimulatedCount > 0)
        {
            _keyUtf8 ??= System.Text.Encoding.UTF8.GetBytes(Key);
            _nameUtf8 ??= System.Text.Encoding.UTF8.GetBytes(Name);
            uint count = Math.Min(s->SimulatedCount, NativeInput.SimulatedSlots);
            for (int i = 0; i < count; i++)
            {
                var slot = NativeInput.Slot(s, i);
                if (!slot.Name.SequenceEqual(_keyUtf8) && !slot.Name.SequenceEqual(_nameUtf8)) continue;
                var v = new Vector2(slot.X, slot.Y);
                if (v.LengthSquared() > best.LengthSquared()) best = v;
            }
        }
        if (s->OnScreenCount > 0)
        {
            if (_keyHash == 0) (_keyHash, _nameHash) = (Hash(Key), Hash(Name));
            uint count = Math.Min(s->OnScreenCount, NativeInput.MaxOnScreen);
            Vector2 sum = default;  // buttons of one action together: up and right of a d-pad made of buttons
            for (int i = 0; i < count; i++)
            {
                var c = *NativeInput.OnScreen(s, i);
                if (c.Action == _keyHash || c.Action == _nameHash) sum += new Vector2(c.X, c.Y);
            }
            if (sum.LengthSquared() > 1) sum = Vector2.Normalize(sum);
            if (sum.LengthSquared() > best.LengthSquared()) best = sum;
        }
        Vector = Type == InputActionType.Vector2 ? best : new Vector2(best.X, 0);
        Value = Type == InputActionType.Vector2 ? best.Length() : best.X;
        float magnitude = MathF.Abs(Type == InputActionType.Vector2 ? Value : best.X);
        bool down = magnitude >= shaping.PressPoint && magnitude > 0;

        // a press and release inside one frame (a quick tap on a slow frame) still counts as both
        WasPressed = !_down && (down || pressedFlag);
        WasReleased = (_down || WasPressed) && !down;
        IsPressed = down;
        bool wasDown = _down;
        _down = down;

        if (Type != InputActionType.Button)
        {
            Triggered = magnitude > 0;
            return;
        }
        Triggered = false;
        if (WasPressed) _heldFor = 0;
        else if (wasDown) _heldFor += dt;
        switch (Interaction)
        {
            case InputInteraction.Press:
                Triggered = WasPressed;
                break;
            case InputInteraction.Release:
                Triggered = WasReleased;
                break;
            case InputInteraction.Hold:
                if (WasPressed) _holdDone = false;
                if (down && !_holdDone && _heldFor >= HoldTime)
                {
                    _holdDone = true;
                    Triggered = true;
                }
                if (!down) _holdDone = false;
                break;
            case InputInteraction.Tap:
                Triggered = WasReleased && _heldFor <= TapTime;
                break;
            case InputInteraction.MultiTap:
                _sinceTap += dt;
                if (WasPressed && _taps > 0 && _sinceTap > TapGap) _taps = 0;  // too slow: a new series
                if (WasReleased)
                {
                    if (_heldFor <= TapTime)
                    {
                        _taps++;
                        _sinceTap = 0;
                        if (_taps >= Math.Max(1, TapCount))
                        {
                            Triggered = true;
                            _taps = 0;
                        }
                    }
                    else _taps = 0;
                }
                if (!down && _taps > 0 && _sinceTap > TapGap) _taps = 0;
                break;
        }
    }

    private static unsafe Vector2 ReadBinding(InputBinding b, NativeInput* s, InputControls.Shaping shaping, out bool pressed)
    {
        pressed = false;
        Vector2 value;
        if (b.Composite is null)
        {
            if (b.Control is null) return default;
            value = InputControls.Read(b.Control, s, shaping, out pressed, out _);
        }
        else
        {
            var parts = b.PartControls;
            float Part(int i, ref bool anyPressed)
            {
                if (i >= parts.Length || parts[i] is not { } c) return 0;
                var v = InputControls.Read(c, s, shaping, out bool p, out _);
                anyPressed |= p;
                return c.Kind == InputControlKind.Vector2 ? v.Length() : MathF.Abs(v.X);
            }
            switch (b.Composite)
            {
                case "2DVector":
                {
                    bool p = false;
                    value = new Vector2(Part(3, ref p) - Part(2, ref p), Part(0, ref p) - Part(1, ref p));
                    if (value.LengthSquared() > 1) value = Vector2.Normalize(value);
                    pressed = p;
                    break;
                }
                case "1DAxis":
                {
                    bool p = false;
                    value = new Vector2(Part(1, ref p) - Part(0, ref p), 0);
                    pressed = p;
                    break;
                }
                case "Modifier":
                {
                    bool ignored = false;
                    if (parts.Length < 2 || parts[1] is not { } inner || Part(0, ref ignored) < shaping.PressPoint) return default;
                    value = InputControls.Read(inner, s, shaping, out pressed, out _);
                    break;
                }
                default:
                    return default;
            }
        }
        return value * b.Scale;
    }
}

/// <summary>
/// A group of actions that is switched on and off together, e.g. <c>Player</c> while walking around
/// and <c>UI</c> while a menu is open. Every map starts enabled.
/// </summary>
public sealed class InputActionMap
{
    internal InputActionMap(Input owner, string name)
    {
        Owner = owner;
        Name = name;
    }

    internal readonly Input Owner;
    internal readonly List<InputAction> ActionList = new();
    private bool _enabled = true;

    /// <summary>The map's name.</summary>
    public string Name { get; }
    /// <summary>Its actions.</summary>
    public IReadOnlyList<InputAction> Actions => ActionList;

    /// <summary>Disabled maps read as not pressed and zero (e.g. the Player map while chat has the keyboard).</summary>
    public bool Enabled
    {
        get => _enabled;
        set
        {
            if (_enabled == value) return;
            _enabled = value;
            foreach (var a in ActionList) a.Reset();
        }
    }

    /// <summary>An action of this map by name, or null.</summary>
    /// <param name="name">The action's name.</param>
    public InputAction? Find(string name) => ActionList.FirstOrDefault(a => a.Name == name);
}

/// <summary>Reads the Input section of the project settings (ProjectSettings/Input.json).</summary>
internal static class InputSettingsReader
{
    public static InputControls.Shaping Shaping(JsonObject? section) => new(
        Math.Clamp((float)(EngineEnvironment.Number(section?["stickDeadzone"]) ?? 0.15), 0f, 0.9f),
        Math.Clamp((float)(EngineEnvironment.Number(section?["pressPoint"]) ?? 0.5), 0.01f, 1f));

    public static List<InputActionMap> Maps(Input owner, JsonObject? section)
    {
        var maps = new List<InputActionMap>();
        if (section?["maps"] is not JsonArray mapList) return maps;
        foreach (var mapNode in mapList.OfType<JsonObject>())
        {
            string mapName = EngineEnvironment.Text(mapNode["name"]) ?? "";
            if (mapName.Length == 0 || maps.Any(m => m.Name == mapName)) continue;
            var map = new InputActionMap(owner, mapName);
            maps.Add(map);
            if (mapNode["actions"] is not JsonArray actions) continue;
            foreach (var actionNode in actions.OfType<JsonObject>())
            {
                string name = EngineEnvironment.Text(actionNode["name"]) ?? "";
                if (name.Length == 0 || map.Find(name) != null) continue;
                var type = (EngineEnvironment.Text(actionNode["type"]) ?? "button").ToLowerInvariant() switch
                {
                    "axis" => InputActionType.Axis,
                    "vector2" => InputActionType.Vector2,
                    _ => InputActionType.Button,
                };
                var action = new InputAction(map, name, type)
                {
                    Interaction = (EngineEnvironment.Text(actionNode["interaction"]) ?? "press").ToLowerInvariant() switch
                    {
                        "release" => InputInteraction.Release,
                        "hold" => InputInteraction.Hold,
                        "tap" => InputInteraction.Tap,
                        "multitap" => InputInteraction.MultiTap,
                        _ => InputInteraction.Press,
                    },
                };
                if (actionNode["network"] is System.Text.Json.Nodes.JsonValue net && net.TryGetValue(out bool isNetwork)) action.Network = isNetwork;
                if (EngineEnvironment.Number(actionNode["holdTime"]) is { } hold) action.HoldTime = Math.Max(0, (float)hold);
                if (EngineEnvironment.Number(actionNode["tapTime"]) is { } tap) action.TapTime = Math.Max(0, (float)tap);
                if (EngineEnvironment.Number(actionNode["tapGap"]) is { } gap) action.TapGap = Math.Max(0, (float)gap);
                if (EngineEnvironment.Number(actionNode["tapCount"]) is { } count) action.TapCount = Math.Clamp((int)count, 1, 10);
                if (actionNode["bindings"] is JsonArray bindings)
                    foreach (var b in bindings.OfType<JsonObject>())
                    {
                        var binding = Binding(b);
                        action.Defaults.Add(binding);
                        action.BindingList.Add(Copy(binding));
                    }
                map.ActionList.Add(action);
            }
        }
        return maps;
    }

    private static InputBinding Binding(JsonObject b)
    {
        var parts = new Dictionary<string, string>(StringComparer.Ordinal);
        if (b["parts"] is JsonObject partNodes)
            foreach (var (part, node) in partNodes)
                if (EngineEnvironment.Text(node) is { } path) parts[part] = path;
        var scale = new Vector2((float)(EngineEnvironment.Number(b["scaleX"]) ?? 1), (float)(EngineEnvironment.Number(b["scaleY"]) ?? 1));
        string? composite = EngineEnvironment.Text(b["composite"]);
        return new InputBinding(composite is null ? EngineEnvironment.Text(b["path"]) : null, composite, parts, scale);
    }

    public static InputBinding Copy(InputBinding b)
    {
        var copy = new InputBinding(b.Path, b.Composite, new Dictionary<string, string>(b.PartsByName, StringComparer.Ordinal), b.Scale);
        copy.Resolve();
        return copy;
    }
}
