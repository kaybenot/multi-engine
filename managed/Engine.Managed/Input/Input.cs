using System.Numerics;
using System.Text.Json.Nodes;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// Input of this client's player: the game window, or the editor's Game view in play mode.
/// </summary>
/// <remarks>
/// <para>Read <b>actions</b>: named things the player does (Jump, Move, Look), bound to keys, mouse
/// buttons and gamepad sticks in Project Settings > Input, where the bindings are edited
/// graphically (with hold / tap / double tap and composites for 1D axes and 2D vectors).
/// The engine evaluates every action once per frame, before any client system runs, so every
/// system sees the same values in that frame; there are no input callbacks to subscribe to.</para>
/// <para>The device members (<see cref="IsDown(Key)"/>, <see cref="MousePosition"/>, ...) read the
/// hardware directly: for things that are not actions, such as the cursor position for picking,
/// typing or developer shortcuts. Without focus everything reads as not pressed and zero.</para>
/// <para><b>Local players.</b> One client can have several players at one screen (split screen): <see cref="Player(int)"/>
/// gives player <c>i</c>'s own input, whose actions read only gamepad slot <c>i</c> (gamepads keep their slot while they
/// stay connected) and, for player 0, the keyboard, mouse and touch screen. This input itself reads every device:
/// any gamepad plays a one-player game.</para>
/// <para><b>Touch.</b> <see cref="Touches"/> lists the fingers on a touch screen; the first one is the primary touch,
/// which bindings read as <c>Touch/Press</c>, <c>Touch/Position</c> and <c>Touch/Delta</c>. The primary touch also
/// moves and clicks the mouse, so the game's UI and mouse bindings work on a touch screen as they are.</para>
/// </remarks>
/// <example>
/// <code>
/// public sealed class PlayerInput : ClientSystem
/// {
///     public override void OnTick(float dt)
///     {
///         Vector2 move = Input.Action("Move").Vector;         // WASD, arrows or the left stick
///         if (Input.Action("Jump").Triggered) ...              // Space or South (A / Cross)
///         if (Input.Action("Interact").Triggered) ...          // held for 0.5 s (a Hold action)
///     }
/// }
///
/// // split screen: each local player moves with their own gamepad
/// for (int p = 0; p &lt; 2; p++)
///     Move(p, Input.Player(p).Action("Move").Vector);
/// </code>
/// </example>
public sealed unsafe class Input
{
    private readonly void* _client;
    private readonly WorldContext? _context;
    private List<InputActionMap> _maps = new();
    private InputControls.Shaping _shaping = new(0.15f, 0.5f);
    private JsonObject? _settings;
    private bool _settingsRead;
    private bool _hasNetworkActions;
    private readonly HashSet<string> _reportedMissing = new();
    private const string OverridesKey = "input.bindings";
    // local players (Player(i)): theirs are inputs of their own that read a copy of the devices with only their gamepad
    private readonly int _player = -1;
    private readonly NativeInput* _playerState;
    private Input?[]? _players;
    private readonly List<Touch> _touches = new();
    private readonly Input? _parent;  // a local player's: the client's input
    private readonly List<RumbleEffect> _rumbles = new();  // the client's input: the ones that run, of every player

    /// <summary>How many local players <see cref="Player(int)"/> takes: one per gamepad slot.</summary>
    public const int MaxPlayers = NativeInput.MaxGamepads;

    internal Input(void* client, WorldContext? context = null)
    {
        _client = client;
        _context = context;
    }

    private Input(WorldContext? context, int player, Input parent)
    {
        _context = context;
        _parent = parent;
        _player = player;
        _playerState = (NativeInput*)System.Runtime.InteropServices.NativeMemory.AllocZeroed((nuint)sizeof(NativeInput));
        GamepadSlot = player;
        KeyboardAndMouse = player == 0;
    }

    // tests: the client's input on devices filled by hand
    internal Input(NativeInput* devices) => _playerState = devices;

    /// <summary>Frees a local player's copy of the devices.</summary>
    ~Input()
    {
        if (_player >= 0 && _playerState != null) System.Runtime.InteropServices.NativeMemory.Free(_playerState);
    }

    private NativeInput* State => _playerState != null ? _playerState : (NativeInput*)Native.Api->ClientInput(_client);

    // ------------------------------------------------------------------ local players

    /// <summary>
    /// The input of local player <paramref name="index"/> (0..<see cref="MaxPlayers"/> - 1) of a split screen game: the
    /// same actions (Project Settings > Input), read only from that player's devices: gamepad slot
    /// <see cref="GamepadSlot"/> (the player's index unless changed) and, when <see cref="KeyboardAndMouse"/> is on (player
    /// 0's default), the keyboard, mouse and touch screen. Each player's actions have their own state (holds, taps), and
    /// a player can rebind or disable maps without touching the others. A player starts reading from the frame after
    /// the first call. Simulated input (the editor's tools for AI assistants) plays player 0.
    /// </summary>
    /// <param name="index">The local player, from 0.</param>
    /// <example>
    /// <code>
    /// // "press a button to join": the first free gamepad becomes player 1's
    /// if (Input.Gamepad(1).AnyPressed) Join(1);
    /// var move = Input.Player(1).Action("Move").Vector;
    /// </code>
    /// </example>
    public Input Player(int index)
    {
        if (_player >= 0) throw new InvalidOperationException("Input.Player is asked of the client's input (Input.Player(i)), not of a player's");
        if ((uint)index >= MaxPlayers) throw new ArgumentOutOfRangeException(nameof(index), $"a local player is 0..{MaxPlayers - 1}");
        _players ??= new Input?[MaxPlayers];
        return _players[index] ??= new Input(_context, index, this);
    }

    /// <summary>Which local player this input is (<see cref="Player(int)"/>), or -1 for the client's input of every device.</summary>
    public int PlayerIndex => _player;

    /// <summary>
    /// A local player's gamepad: the slot of <see cref="Gamepad(int)"/> its actions read (-1: none). Starts as the player's
    /// index; change it to let players pick their gamepad ("press Start to join"). Ignored on the client's input.
    /// </summary>
    public int GamepadSlot { get; set; } = -1;

    /// <summary>
    /// Whether this local player also plays with the keyboard, mouse and touch screen (on for player 0). Ignored on the
    /// client's input, which reads every device.
    /// </summary>
    public bool KeyboardAndMouse { get; set; } = true;

    /// <summary>
    /// One gamepad by slot (0..<see cref="MaxPlayers"/> - 1), read directly. A gamepad gets the lowest free slot when it
    /// connects and keeps it until it disconnects; with all of them taken one more waits for a free slot.
    /// </summary>
    /// <param name="slot">The slot, from 0.</param>
    public GamepadState Gamepad(int slot)
    {
        var s = State;
        return new GamepadState(NativeInput.Gamepad(s, slot), s->Focused != 0, _parent ?? this, slot);
    }

    /// <summary>How many gamepads are connected (each has a slot of <see cref="Gamepad(int)"/>).</summary>
    public int GamepadCount
    {
        get
        {
            var s = State;
            int count = 0;
            for (int i = 0; i < NativeInput.MaxGamepads; i++)
                if (NativeInput.Gamepad(s, i)->Connected != 0) count++;
            return count;
        }
    }

    /// <summary>
    /// What the player used last: the keyboard or mouse, a gamepad (<see cref="LastGamepad"/>) or the touch screen. For button
    /// prompts, and to show on-screen controls only on a touch screen. Moving the mouse alone does not count.
    /// </summary>
    public InputDeviceKind LastDevice => (InputDeviceKind)State->LastDevice;

    /// <summary>The slot of the gamepad used last (<see cref="Gamepad(int)"/>), also while another device is used.</summary>
    public int LastGamepad => State->LastGamepad;

    // ------------------------------------------------------------------ rumble

    /// <summary>How long a rumble lasts when the call does not say, in seconds.</summary>
    public const float DefaultRumbleSeconds = 0.2f;

    /// <summary>
    /// How strong this player's rumbles are, 0 (off) and up, 1 as asked: a setting in the options menu. It also
    /// applies to rumbles that already run.
    /// </summary>
    public float RumbleScale { get; set; } = 1;

    /// <summary>
    /// Rumbles the player's gamepad: a hit, an explosion, an engine. A local player's input (<see cref="Player(int)"/>)
    /// rumbles that player's gamepad (<see cref="GamepadSlot"/>); the client's input the gamepad used last, and none while the
    /// player plays with the keyboard, mouse or touch screen (<see cref="LastDevice"/>). Rumbles run at the same time: each
    /// motor takes the strongest. For one that changes (an engine), call it every frame with a short time. The motors stop
    /// while the game has no focus.
    /// </summary>
    /// <param name="low">The heavy motor, a deep shake: 0..1.</param>
    /// <param name="high">The light motor, a fine buzz: 0..1.</param>
    /// <param name="seconds">How long; <see cref="float.PositiveInfinity"/>: until <see cref="StopRumble"/>.</param>
    /// <example>
    /// <code>
    /// Input.Rumble(0.8f, 0.3f, 0.25f);              // a hit
    /// Input.Player(1).Rumble(0, 0.4f);              // the second player's gamepad
    /// Input.Gamepad(2).RumbleTriggers(0.5f, 0.5f);  // a certain gamepad, its triggers
    /// </code>
    /// </example>
    public void Rumble(float low, float high, float seconds = DefaultRumbleSeconds) => (_parent ?? this).AddRumble(this, RumbleSlotNow, low, high, 0, 0, seconds);

    /// <summary>Rumbles in the triggers of the player's gamepad, which Xbox gamepads (One and later) have; others ignore it.</summary>
    /// <param name="left">The left trigger's motor, 0..1.</param>
    /// <param name="right">The right trigger's motor, 0..1.</param>
    /// <param name="seconds">How long.</param>
    public void RumbleTriggers(float left, float right, float seconds = DefaultRumbleSeconds) =>
        (_parent ?? this).AddRumble(this, RumbleSlotNow, 0, 0, left, right, seconds);

    /// <summary>Stops this player's rumbles; the client's input stops every gamepad's.</summary>
    public void StopRumble()
    {
        if (_parent is null) _rumbles.Clear();
        else _parent._rumbles.RemoveAll(r => r.Owner == this || r.Slot == GamepadSlot);
        (_parent ?? this).WriteRumble();
    }

    // The gamepad Rumble goes to, -1: none.
    private int RumbleSlotNow => _parent != null ? GamepadSlot : LastDevice == InputDeviceKind.Gamepad ? LastGamepad : -1;

    private struct RumbleEffect
    {
        public Input Owner;  // whose RumbleScale counts
        public int Slot;
        public Vector4 Motors;  // low, high, left trigger, right trigger
        public float Left;      // seconds
    }

    internal void RumbleSlot(int slot, float low, float high, float left, float right, float seconds) => AddRumble(this, slot, low, high, left, right, seconds);

    internal void StopRumbleSlot(int slot)
    {
        _rumbles.RemoveAll(r => r.Slot == slot);
        WriteRumble();
    }

    private void AddRumble(Input owner, int slot, float low, float high, float left, float right, float seconds)
    {
        if ((uint)slot >= NativeInput.MaxGamepads || !(seconds > 0)) return;
        static float Strength(float v) => v > 0 ? MathF.Min(v, 1) : 0;
        var motors = new Vector4(Strength(low), Strength(high), Strength(left), Strength(right));
        if (motors == Vector4.Zero) return;
        // the ones this one covers would not be felt any more: a rumble asked for every frame stays one or two entries
        for (int i = _rumbles.Count - 1; i >= 0; i--)
        {
            var r = _rumbles[i];
            if (r.Owner == owner && r.Slot == slot && r.Left <= seconds && Vector4.Max(r.Motors, motors) == motors) _rumbles.RemoveAt(i);
        }
        _rumbles.Add(new RumbleEffect { Owner = owner, Slot = slot, Motors = motors, Left = seconds });
        WriteRumble();  // from this frame on
    }

    // Once per frame: the ones that ended go, the others ask for their motors again.
    internal void UpdateRumble(float dt)
    {
        for (int i = _rumbles.Count - 1; i >= 0; i--)
        {
            var r = _rumbles[i];
            r.Left -= dt;
            if (r.Left <= 0) _rumbles.RemoveAt(i);
            else _rumbles[i] = r;
        }
        WriteRumble();
    }

    // The motors of every gamepad this frame: the strongest of what runs.
    private void WriteRumble()
    {
        var s = State;
        for (int slot = 0; slot < NativeInput.MaxGamepads; slot++)
        {
            var motors = Vector4.Zero;
            foreach (var r in _rumbles)
                if (r.Slot == slot) motors = Vector4.Max(motors, r.Motors * MathF.Max(r.Owner.RumbleScale, 0));
            motors = Vector4.Min(motors, Vector4.One);
            float* to = NativeInput.Gamepad(s, slot)->Rumble;
            for (int m = 0; m < NativeGamepad.Motors; m++) to[m] = motors[m];
        }
    }

    // ------------------------------------------------------------------ touch

    /// <summary>
    /// Fingers on a touch screen this frame, in the order they touched it (the first is the primary touch). A finger that
    /// left the screen is listed once more with <see cref="TouchPhase.Ended"/>. Empty without focus, and for a local
    /// player without <see cref="KeyboardAndMouse"/>. The list is reused: read it in the frame.
    /// </summary>
    public IReadOnlyList<Touch> Touches
    {
        get
        {
            _touches.Clear();
            var s = State;
            if (s->Focused == 0 && (s->SimulatedDevices & 1) == 0) return _touches;
            uint count = Math.Min(s->TouchCount, (uint)NativeInput.MaxTouches);
            for (int i = 0; i < count; i++) _touches.Add(NativeInput.Touch(s, i)->ToTouch());
            return _touches;
        }
    }

    // ------------------------------------------------------------------ actions

    /// <summary>
    /// An action by name: <c>"Jump"</c> (the first map that has it) or <c>"Player/Jump"</c>.
    /// An unknown name logs an error once and gives an action that is never pressed, so a typo
    /// does not stop the game.
    /// </summary>
    /// <param name="name">The action's name, optionally with its map: <c>Map/Action</c>.</param>
    public InputAction Action(string name)
    {
        EnsureSettings();
        int slash = name.IndexOf('/');
        if (slash >= 0)
        {
            if (Map(name[..slash])?.Find(name[(slash + 1)..]) is { } found) return found;
        }
        else
        {
            foreach (var map in _maps)
                if (map.Find(name) is { } found) return found;
        }
        if (_reportedMissing.Add(name))
            Log.Error($"Input.Action(\"{name}\"): no such action - add it in Project Settings > Input " +
                      $"(actions: {string.Join(", ", _maps.SelectMany(m => m.Actions).Select(a => a.Key).DefaultIfEmpty("none"))})");
        return Missing;
    }

    /// <summary>An action map by name (enable / disable a group of actions), or null.</summary>
    /// <param name="name">The map's name, e.g. <c>Player</c>.</param>
    public InputActionMap? Map(string name)
    {
        EnsureSettings();
        return _maps.FirstOrDefault(m => m.Name == name);
    }

    /// <summary>Every action map of the project.</summary>
    public IReadOnlyList<InputActionMap> Maps
    {
        get
        {
            EnsureSettings();
            return _maps;
        }
    }

    /// <summary>
    /// The control that went down this frame as a binding path (<c>Keyboard/E</c>, <c>Mouse/Right</c>,
    /// <c>Gamepad/South</c>, a stick pushed far), or null. For key rebinding menus:
    /// <c>if (Input.PressedControl is { } c) action.SetBinding(0, c);</c>
    /// </summary>
    public string? PressedControl { get; private set; }

    /// <summary>Puts every binding back as it is in Project Settings (forgets the player's changes).</summary>
    public void ResetBindings()
    {
        _context?.Prefs.Delete(OverridesKey);
        _settingsRead = false;
        EnsureSettings();
    }

    // ------------------------------------------------------------------ devices

    /// <summary>
    /// True while this client's window (or, in play mode, the editor's Game view showing this
    /// client) has the keyboard and mouse. Without focus every other member reads as zero.
    /// </summary>
    public bool HasFocus => State->Focused != 0;

    /// <summary>True while the key is held down.</summary>
    /// <param name="key">The physical key.</param>
    public bool IsDown(Key key) => (uint)key < NativeInput.KeyCount && State->Keys[(int)key] != 0;

    /// <summary>True only in the frame the key went down.</summary>
    /// <param name="key">The physical key.</param>
    public bool WasPressed(Key key) => (uint)key < NativeInput.KeyCount && State->Pressed[(int)key] != 0;

    /// <summary>True only in the frame the key went up.</summary>
    /// <param name="key">The physical key.</param>
    public bool WasReleased(Key key) => (uint)key < NativeInput.KeyCount && State->Released[(int)key] != 0;

    /// <summary>True while the mouse button is held down.</summary>
    /// <param name="button">Which button.</param>
    public bool IsDown(MouseButton button) => (State->MouseButtons & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the mouse button went down.</summary>
    /// <param name="button">Which button.</param>
    public bool WasPressed(MouseButton button) => (State->MousePressed & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the mouse button went up.</summary>
    /// <param name="button">Which button.</param>
    public bool WasReleased(MouseButton button) => (State->MouseReleased & (1u << (int)button)) != 0;

    /// <summary>True while the gamepad button is held down.</summary>
    /// <param name="button">Which button.</param>
    public bool IsDown(GamepadButton button) => (State->GamepadButtons & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the gamepad button went down.</summary>
    /// <param name="button">Which button.</param>
    public bool WasPressed(GamepadButton button) => (State->GamepadPressed & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the gamepad button went up.</summary>
    /// <param name="button">Which button.</param>
    public bool WasReleased(GamepadButton button) => (State->GamepadReleased & (1u << (int)button)) != 0;

    /// <summary>The cursor in the game view, in pixels from its top-left corner.</summary>
    public Vector2 MousePosition => new(State->MouseX, State->MouseY);

    /// <summary>How far the mouse moved since the last frame, in pixels (X right, Y down).</summary>
    public Vector2 MouseDelta => new(State->MouseDeltaX, State->MouseDeltaY);

    /// <summary>Mouse wheel movement since the last frame: positive away from the user (scroll up), negative towards.</summary>
    public float Wheel => State->Wheel;

    /// <summary>Size of the game view in pixels (the window, or the editor's Game view).</summary>
    public Vector2 ViewSize => new(State->ViewWidth, State->ViewHeight);

    /// <summary>True while a gamepad is connected (a local player's input: while its gamepad is).</summary>
    public bool GamepadConnected => State->GamepadConnected != 0;

    /// <summary>
    /// What the cursor does while this client has the keyboard and mouse (<see cref="HasFocus"/>): free,
    /// locked for mouse look, or confined to the view. Set it whenever the game's state changes (a menu
    /// opens: <c>Free</c>; back to the game: <c>Locked</c>); the value is kept. Without focus the cursor
    /// is always free, and the mode comes back with the focus. In the editor the Game view gets focus by
    /// a click into it and Shift+Esc gives the keyboard and mouse back to the editor.
    /// </summary>
    public CursorMode CursorMode
    {
        get => (CursorMode)State->CursorMode;
        set => State->CursorMode = (int)value;
    }

    /// <summary>
    /// Mouse look: the same as <see cref="CursorMode"/> = <c>Locked</c> (true) or <c>Free</c> (false).
    /// Hides the cursor and holds it in place, so moving the mouse only turns the camera.
    /// </summary>
    public bool CursorLocked
    {
        get => State->CursorMode == (int)CursorMode.Locked;
        set => State->CursorMode = (int)(value ? CursorMode.Locked : CursorMode.Free);
    }

    // ------------------------------------------------------------------ engine side

    internal static readonly InputAction Missing = new(new InputActionMap(null!, "(missing)"), "(missing)", InputActionType.Button);

    /// <summary>Once per frame before the client systems: evaluates every action.</summary>
    internal void Update(float dt)
    {
        EnsureSettings();
        var s = State;
        // a tool playing the mouse or keyboard (the editor's play_pointer / ui_interact) counts like a focused view: the
        // device fields then hold only what it plays
        bool focused = s->Focused != 0 || s->SimulatedDevices != 0;
        PressedControl = focused ? InputControls.FirstPressed(s) : null;
        Evaluate(s, dt, focused);
        if (_hasNetworkActions) StreamNetworkActions();
        EvaluatePlayers(s, dt, focused);
        UpdateRumble(dt);
    }

    /// <summary>The local players' inputs (<see cref="Player(int)"/>) from the client's devices.</summary>
    internal void EvaluatePlayers(NativeInput* s, float dt, bool focused)
    {
        if (_players is null) return;
        foreach (var player in _players)
        {
            if (player is null) continue;
            player.EnsureSettings();
            NativeInput* own = player._playerState;
            CopyForPlayer(s, own, player._player, player.GamepadSlot, player.KeyboardAndMouse);
            player.PressedControl = focused ? InputControls.FirstPressed(own) : null;
            player.Evaluate(own, dt, focused);
        }
    }

    /// <summary>
    /// What one local player reads: the client's devices with the single gamepad fields taken from the player's slot
    /// (none: zero), and without the keyboard, mouse and touches unless the player has them. Simulated actions play
    /// player 0.
    /// </summary>
    internal static void CopyForPlayer(NativeInput* from, NativeInput* to, int player, int gamepadSlot, bool keyboardAndMouse)
    {
        int cursorMode = to->CursorMode, lastDevice = to->LastDevice;
        *to = *from;
        to->CursorMode = cursorMode;  // (a player's own; the client's window follows the client's input)
        NativeGamepad* pad = NativeInput.Gamepad(from, gamepadSlot);
        to->GamepadButtons = pad != null ? pad->Buttons : 0;
        to->GamepadPressed = pad != null ? pad->Pressed : 0;
        to->GamepadReleased = pad != null ? pad->Released : 0;
        to->GamepadConnected = pad != null ? pad->Connected : 0;
        for (int a = 0; a < 6; a++) to->GamepadAxes[a] = pad != null ? pad->Axes[a] : 0;
        if (!keyboardAndMouse)
        {
            new Span<byte>(to->Keys, NativeInput.KeyCount).Clear();
            new Span<byte>(to->Pressed, NativeInput.KeyCount).Clear();
            new Span<byte>(to->Released, NativeInput.KeyCount).Clear();
            to->MouseButtons = to->MousePressed = to->MouseReleased = 0;
            to->MouseDeltaX = to->MouseDeltaY = to->Wheel = to->WheelX = 0;
            to->TextLength = 0;
            to->Text[0] = 0;
            to->RepeatedCount = 0;
            to->TouchCount = 0;
            to->SimulatedDevices = 0;
        }
        // controls on the screen: the player's own, and those of nobody in particular for whoever has the touch screen
        uint count = Math.Min(from->OnScreenCount, (uint)NativeInput.MaxOnScreen), kept = 0;
        for (int i = 0; i < count; i++)
        {
            var c = *NativeInput.OnScreen(from, i);
            if (c.Player == player || (c.Player < 0 && keyboardAndMouse)) *NativeInput.OnScreen(to, (int)kept++) = c;
        }
        to->OnScreenCount = kept;
        // what the player used last: somebody else's gamepad does not count
        bool ownPad = gamepadSlot >= 0 && from->LastGamepad == gamepadSlot;
        bool counts = from->LastDevice == (int)InputDeviceKind.Gamepad ? ownPad : keyboardAndMouse;
        to->LastDevice = counts ? from->LastDevice : keyboardAndMouse ? lastDevice : (int)InputDeviceKind.Gamepad;
        to->LastGamepad = gamepadSlot >= 0 ? gamepadSlot : 0;
        if (player != 0) to->SimulatedCount = 0;
    }

    // Input actions marked Network: every press, release and change of value into the input stream, at the moment
    // the devices were read (this frame's network time).
    private void StreamNetworkActions()
    {
        foreach (var map in _maps)
            foreach (var action in map.ActionList)
            {
                if (action.NetworkChannel < 0) continue;
                byte edges = (byte)((action.WasPressed ? 1 : 0) | (action.WasReleased ? 2 : 0));
                var value = action.Type == InputActionType.Vector2 ? action.Vector : new Vector2(action.Value, 0);
                if (edges == 0 && value == action.NetworkSent) continue;
                action.NetworkSent = value;
                Inputs.RecordNative((nint)_client, action.NetworkChannel, value.X, value.Y, edges);
            }
    }

    internal void Evaluate(NativeInput* s, float dt, bool focused)
    {
        foreach (var map in _maps)
            foreach (var action in map.ActionList)
            {
                if (!map.Enabled) action.Reset();
                // without focus the devices read as nothing, but simulated input (MCP play_input) still counts,
                // and whatever was down goes up with a proper release
                else action.Update(s, dt, _shaping, devices: focused);
            }
    }

    /// <summary>Reads the Input settings again when they changed (the editor sends them after every change).</summary>
    private void EnsureSettings()
    {
        var section = EngineEnvironment.Section("Input");
        if (_settingsRead && ReferenceEquals(section, _settings)) return;
        LoadSettings(section);
    }

    internal void LoadSettings(JsonObject? section)
    {
        var enabled = _maps.ToDictionary(m => m.Name, m => m.Enabled);
        _settings = section;
        _settingsRead = true;
        _shaping = InputSettingsReader.Shaping(section);
        _maps = InputSettingsReader.Maps(this, section);
        _hasNetworkActions = false;
        foreach (var map in _maps)
            foreach (var action in map.ActionList)
                if (action.Network)
                {
                    action.NetworkChannel = NetworkActions.ChannelOf($"{map.Name}/{action.Name}");
                    _hasNetworkActions |= action.NetworkChannel >= 0 && _client != null;
                }
        foreach (var map in _maps)
        {
            if (enabled.TryGetValue(map.Name, out bool on)) map.Enabled = on;
            foreach (var action in map.ActionList)
                foreach (var b in action.BindingList)
                    b.Resolve();
        }
        ApplyOverrides();
    }

    // The player's own bindings: Prefs "input.bindings" = { "Player/Jump#0": "Keyboard/E", "Player/Move#0.up": "Keyboard/I" }
    private void ApplyOverrides()
    {
        if (_context is null || !_context.Prefs.TryGet(OverridesKey, out Dictionary<string, string>? overrides) || overrides is null) return;
        foreach (var (key, path) in overrides)
        {
            int hash = key.LastIndexOf('#');
            if (hash < 0 || InputControls.Find(path) is null) continue;
            string rest = key[(hash + 1)..];
            string? part = null;
            int dot = rest.IndexOf('.');
            if (dot >= 0)
            {
                part = rest[(dot + 1)..];
                rest = rest[..dot];
            }
            int slash = key.IndexOf('/');
            if (slash < 0 || slash > hash || !int.TryParse(rest, out int index)) continue;
            var action = Map(key[..slash])?.Find(key[(slash + 1)..hash]);
            if (action is null || (uint)index >= (uint)action.BindingList.Count) continue;
            var b = action.BindingList[index];
            if (part is null && b.Composite is null) b.Path = path;
            else if (part is not null && b.PartsByName.ContainsKey(part)) b.PartsByName[part] = path;
            b.Resolve();
        }
    }

    internal void SaveOverrides()
    {
        if (_context is null) return;
        var overrides = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var map in _maps)
            foreach (var action in map.ActionList)
                for (int i = 0; i < action.BindingList.Count && i < action.Defaults.Count; i++)
                {
                    var now = action.BindingList[i];
                    var was = action.Defaults[i];
                    if (now.Composite is null && now.Path != was.Path && now.Path != null) overrides[$"{action.Key}#{i}"] = now.Path;
                    foreach (var (part, path) in now.PartsByName)
                        if (was.PartsByName.GetValueOrDefault(part) != path) overrides[$"{action.Key}#{i}.{part}"] = path;
                }
        if (overrides.Count == 0) _context.Prefs.Delete(OverridesKey);
        else _context.Prefs.Set(OverridesKey, overrides);
    }
}
