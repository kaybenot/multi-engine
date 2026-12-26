using System.Runtime.InteropServices;

namespace MultiEngine.Interop;

// Mirrors packages/me.scripting.dotnet/include/me/scripting/NativeApi.h field for field. Change both together.

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeFieldDesc
{
    public byte* Name;
    public uint Offset;
    public uint Size;
    public byte Kind;
    public byte Mode;
    public byte QuantBits;
    public byte Flags;
    public float QuantMin;
    public float QuantMax;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeApi
{
    public const uint CurrentVersion = 36;  // v33: places in the world are WorldPositions (six floats); v34: ComponentSetNetPriority; v35: loading screens, preloads; v36: OnStart in steps (Start)

    public uint StructSize;
    public uint Version;

    public delegate* unmanaged<int, byte*, void> Log;

    public delegate* unmanaged<void*, byte*, uint, NativeFieldDesc*, uint, void*, int> RegisterComponent;
    public delegate* unmanaged<void*, byte*, uint, int, int> RegisterRpc;

    public delegate* unmanaged<void*, byte*, int> ComponentId;
    public delegate* unmanaged<void*, uint> CreateEntity;
    public delegate* unmanaged<void*, uint, void> DestroyEntity;
    public delegate* unmanaged<void*, uint, int> IsAlive;
    public delegate* unmanaged<void*, uint, int, void*> GetComponent;
    public delegate* unmanaged<void*, uint, int, void*> AddComponent;
    public delegate* unmanaged<void*, uint, int, void> RemoveComponent;
    public delegate* unmanaged<void*, int, uint*, uint, uint> Query;
    public delegate* unmanaged<void*, uint, uint, void> SetOwner;
    public delegate* unmanaged<void*, uint, uint> GetOwner;

    public delegate* unmanaged<void*, uint, uint, byte*, uint, int, void> ServerSend;
    public delegate* unmanaged<void*, uint, uint, byte*, uint, int, void> ServerSendNearby;
    public delegate* unmanaged<void*, uint, byte*, uint, int, void> ServerBroadcast;
    public delegate* unmanaged<void*, uint, uint, void> ServerSetViewer;
    public delegate* unmanaged<void*, uint, uint> ServerViewerOf;
    public delegate* unmanaged<void*, uint> ServerTick;
    public delegate* unmanaged<void*, uint, byte*, void> ServerKick;

    public delegate* unmanaged<void*, uint, byte*, uint, int, void> ClientSend;
    public delegate* unmanaged<void*, uint> ClientId;
    public delegate* unmanaged<void*, uint, float*, float*, int> ClientSampleTransform;

    public delegate* unmanaged<void*, ulong, float*, float*, uint> Instantiate;

    public delegate* unmanaged<void*, void*> ClientInput;

    public delegate* unmanaged<void*, float, float, int, int, float, void> ClientSetMoveIntent;

    public delegate* unmanaged<int> ProfileActive;
    public delegate* unmanaged<byte*, byte*> ProfileName;
    public delegate* unmanaged<byte*, void> ProfileBegin;
    public delegate* unmanaged<void> ProfileEnd;

    public delegate* unmanaged<void*, byte*, uint, NativeFieldDesc*, uint, void*, int> EventRegister;
    public delegate* unmanaged<void*, int, EventChannelView*> EventChannel;
    public delegate* unmanaged<void*, uint*> EventPending;
    public delegate* unmanaged<void*, int, void*, byte*, void> EventEmit;
    // (the handler as void*: .NET in a browser cannot call a function that takes a function pointer)
    public delegate* unmanaged<void*, int, void*, long, byte*, ulong> EventSubscribe;  // handler: delegate* unmanaged<long, void*, void>
    public delegate* unmanaged<void*, int, byte*, ulong> EventAddReader;
    public delegate* unmanaged<void*, ulong, void> EventUnsubscribe;
    public delegate* unmanaged<void*, void> EventDispatch;

    public delegate* unmanaged<byte*> PackageAssemblies;

    public delegate* unmanaged<void*> EditorApi;

    public delegate* unmanaged<void*, float*, uint*, int> ServerSimulationLod;

    public delegate* unmanaged<void*, void*> ServerProcess;
    public delegate* unmanaged<void*, uint*, byte*> ServerMap;
    public delegate* unmanaged<void*, uint, byte*, ulong, uint, byte*, int> MapsTransfer;
    public delegate* unmanaged<void*, NativeInstanceInfo*, uint, uint> MapsInstances;
    public delegate* unmanaged<void*, byte*, uint> MapsOpen;
    public delegate* unmanaged<void*, uint, void> MapsClose;
    public delegate* unmanaged<void*, uint, int, void> MapsSetLocked;
    public delegate* unmanaged<void*, byte*, byte*, float*, int> MapsSpawnPoint;
    public delegate* unmanaged<void*, uint*, uint, uint> ProcessPlayers;
    public delegate* unmanaged<void*, uint, uint, byte*, uint, int, void> ProcessSend;
    public delegate* unmanaged<void*, uint, byte*, void> ProcessKick;
    public delegate* unmanaged<void*, byte**, uint*, uint> ClientMap;

    // v13: accounts and sign-in (me/replication/Auth.h, package me.auth)
    public delegate* unmanaged<void*, uint, byte*, uint, uint> ProcessAccount;
    public delegate* unmanaged<void*, byte*, uint, uint> ClientAccount;
    public delegate* unmanaged<void*, uint, byte*, int> ProcessAuthComplete;
    public delegate* unmanaged<void*, uint, byte*, byte*, byte*, void> ProcessReject;
    public delegate* unmanaged<void*, void> ClientDisconnect;
    // v15: Session (me/runtime/Session.h)
    public delegate* unmanaged<void*, int> SessionGetMode;
    public delegate* unmanaged<int> SessionCaps;
    public delegate* unmanaged<void*, byte*, byte*, byte*, uint, int> SessionStartLocal;
    public delegate* unmanaged<void*, byte*, byte*, uint, int> SessionConnect;
    public delegate* unmanaged<void*, void> SessionLeave;
    public delegate* unmanaged<void*, int> ProcessIsLocal;
    // v16: pause and time scale
    public delegate* unmanaged<void*, int> ProcessPaused;
    public delegate* unmanaged<void*, int, void> ProcessSetPaused;
    public delegate* unmanaged<void*, float> ProcessTimeScale;
    public delegate* unmanaged<void*, float, void> ProcessSetTimeScale;
    public delegate* unmanaged<void*, int, void> ClientRequestPause;
    public delegate* unmanaged<void*, int> ClientServerPaused;
    public delegate* unmanaged<void*, float> ClientServerTimeScale;
    // v17: saved games
    public delegate* unmanaged<byte*, void> SaveGamesSetFolder;
    public delegate* unmanaged<byte*, uint, uint> SaveGamesFolder;
    public delegate* unmanaged<byte*, uint, uint> SaveGamesList;
    public delegate* unmanaged<byte*, byte*, uint, uint> SaveGamesHeader;
    public delegate* unmanaged<byte*, int> SaveGamesDelete;
    public delegate* unmanaged<void*, byte*, byte*, ulong> ProcessSaveGame;
    public delegate* unmanaged<void*, byte*, ulong> ProcessLoadGame;
    public delegate* unmanaged<void*, ulong, byte*, uint, int> ProcessGameStatus;
    public delegate* unmanaged<void*, int> ServerRestored;
    public delegate* unmanaged<void*, byte*, int> ComponentSetTransient;
    // v18
    public delegate* unmanaged<void*, float> ClientRoundTripMs;
    public delegate* unmanaged<void*, uint> ServerAwakeCells;
    public delegate* unmanaged<void*, float> ServerTickMs;
    public delegate* unmanaged<void> SessionQuit;
    // v19
    public delegate* unmanaged<void*, byte*, byte*, int> ComponentSetCategory;
    // v20: profiler zones with their source, arguments and managed allocations
    public delegate* unmanaged<byte*, byte*, int, byte*, void*> ProfileSite;
    public delegate* unmanaged<void*, void> ProfileBeginSite;
    public delegate* unmanaged<byte*, void> ProfileArgText;
    public delegate* unmanaged<double, void> ProfileArgValue;
    public delegate* unmanaged<long, void> ProfileEndAlloc;
    public delegate* unmanaged<byte*, double, void> ProfileCounter;
    // v21: performance statistics (MultiEngine.Performance)
    public delegate* unmanaged<byte*, int, int, byte*, int> PerfMetric;
    public delegate* unmanaged<byte*, int> PerfFind;
    public delegate* unmanaged<int> PerfCount;
    public delegate* unmanaged<int, byte*> PerfName;
    public delegate* unmanaged<int, byte*> PerfGroup;
    public delegate* unmanaged<int, int> PerfInfo;
    public delegate* unmanaged<int, double, void> PerfSet;
    public delegate* unmanaged<int, double, void> PerfAdd;
    public delegate* unmanaged<int, float> PerfValue;
    public delegate* unmanaged<int, double> PerfCurrent;
    public delegate* unmanaged<int, uint, float*, int> PerfStats;
    public delegate* unmanaged<int, float*, uint, uint> PerfHistory;
    public delegate* unmanaged<double, uint> PerfFramesIn;
    public delegate* unmanaged<ulong> PerfFrames;
    public delegate* unmanaged<byte*, int> PerfWatch;
    public delegate* unmanaged<byte*, void> PerfUnwatch;
    public delegate* unmanaged<float, void> PerfSetSpikeThreshold;
    public delegate* unmanaged<float> PerfSpikeThreshold;
    public delegate* unmanaged<ulong> PerfSpikeCount;
    public delegate* unmanaged<NativeSpike*, uint, uint> PerfSpikes;
    public delegate* unmanaged<byte*, uint, uint, uint> PerfSummary;
    public delegate* unmanaged<byte*, uint, int> PerfWriteCsv;
    public delegate* unmanaged<double, byte*, void> PerfStartBenchmark;
    public delegate* unmanaged<int> PerfBenchmarkState;
    public delegate* unmanaged<void*, uint, float, void> ProcessSendServerStats;
    // v22
    public delegate* unmanaged<void*, byte*, int> ComponentSetPredicted;
    // v23
    public delegate* unmanaged<void*, float*, float, uint, byte*, uint, int, void> ServerSendAround;
    // v24: the project's files for game code (MultiEngine.Assets)
    public delegate* unmanaged<int, byte*, ulong*, uint, uint> AssetsList;
    public delegate* unmanaged<ulong, byte*, uint, uint> AssetPath;
    public delegate* unmanaged<byte*, ulong> AssetByPath;
    public delegate* unmanaged<ulong, int> AssetType;
    public delegate* unmanaged<ulong, byte*, long, long> AssetReadText;
    // v25: host co-op (Session.OpenToNetwork)
    public delegate* unmanaged<void*, uint, byte*, uint, int> SessionOpenToNetwork;
    public delegate* unmanaged<void*, void> SessionCloseToNetwork;
    public delegate* unmanaged<void*, int> SessionOpenToNetworkActive;
    // v26: how friends reach a game opened to the network (Session.PublicAddress, Session.JoinCode)
    public delegate* unmanaged<void*, int, byte*, uint, uint> SessionNetworkReach;
    // v27: the host of a local game (Net.IsHost)
    public delegate* unmanaged<void*, uint, int> ProcessIsHost;
    // v29: several people on one screen (LocalPlayers)
    public delegate* unmanaged<void*, NativeLocalPlayer*, int, int> LocalPlayers;
    public delegate* unmanaged<void*, int> LocalPlayerNumber;
    public delegate* unmanaged<void*, int> LocalPlayerFirstIndex;
    public delegate* unmanaged<void*, int, int, byte*, uint, int> LocalPlayerAdd;
    public delegate* unmanaged<void*, int, int> LocalPlayerRemove;
    public delegate* unmanaged<void*, NativeLocalPlayer*, int> LocalPlayerSet;
    public delegate* unmanaged<void*, int, int> LocalPlayerLayout;
    // v31: the keys behind Curve fields (me/core/Curve.h)
    public delegate* unmanaged<CurveKey*, int, int, int, ulong> CurveAdd;
    public delegate* unmanaged<ulong, CurveKey*, int, int*, int*, int> CurveRead;
    // v32: the curve of an entity's Spline (me/world/Spline.h)
    public delegate* unmanaged<void*, uint, float> SplineLength;
    public delegate* unmanaged<void*, uint, float, float*, int> SplinePlace;
    public delegate* unmanaged<void*, uint, float*, float> SplineClosest;
    // v34
    public delegate* unmanaged<void*, byte*, float, int> ComponentSetNetPriority;
    // v35
    public delegate* unmanaged<void*, byte*, ulong> LoadingHold;
    public delegate* unmanaged<void*, ulong, int, float, byte*, void> LoadingChange;
    public delegate* unmanaged<void*, NativeLoadingState*, byte*, uint, uint> LoadingState;
    public delegate* unmanaged<void*, byte*, int, byte*, double, void> LoadingSetVar;
    public delegate* unmanaged<void*, uint, byte*, ulong> ServerLoadingBegin;
    public delegate* unmanaged<void*, ulong, int, float, byte*, void> ServerLoadingChange;
    public delegate* unmanaged<void*, ulong, int> ServerLoadingCovered;
    public delegate* unmanaged<void*, uint, int> ServerIsLoading;
    public delegate* unmanaged<void*, void*, float> WorkBudget;
    public delegate* unmanaged<void*, void*, ulong*, int, ulong> PreloadBegin;
    public delegate* unmanaged<void*, byte*, ulong> PreloadMap;
    public delegate* unmanaged<ulong, float> PreloadProgress;
    public delegate* unmanaged<ulong, void> PreloadEnd;
}

/// <summary>Mirrors me::abi::LoadingChange.</summary>
internal enum LoadingChange { Progress = 0, Text = 1, Release = 2, ReleaseAll = 3 }

/// <summary>Mirrors me::abi::LoadingStateInfo.</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct NativeLoadingState
{
    public int Shown, Covers, Covered, Held, Busy, AnyKey;
    public float Progress, Alpha;
}

/// <summary>Mirrors me::abi::LocalPlayerInfo.</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct NativeLocalPlayer
{
    public int Number, Gamepad, KeyboardAndMouse, CustomView;
    public float X, Y, Width, Height;
    public int State;
    public uint Client;
}

/// <summary>Mirrors me::perf::SpikeZone.</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct NativeSpikeZone
{
    public ushort Metric;
    public float Ms;
}

[System.Runtime.CompilerServices.InlineArray(8)]
internal struct NativeSpikeZones
{
    private NativeSpikeZone _first;
}

/// <summary>Mirrors me::perf::Spike.</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct NativeSpike
{
    public ulong Frame;
    public float FrameMs;
    public float ThresholdMs;
    public uint ZoneCount;
    public NativeSpikeZones Zones;
}

/// <summary>Mirrors me::EventChannelView: the still readable events of one type, oldest first.</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct EventChannelView
{
    public byte* Data;
    public uint Count;
    public uint Stride;
    public ulong FirstSeq;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ManagedExports
{
    public delegate* unmanaged<void*, void*, int> RegisterTypes;
    public delegate* unmanaged<void*, void*, long> CreateServerWorld;
    public delegate* unmanaged<void*, void*, int, long> CreateClientWorld;
    public delegate* unmanaged<long, void> DestroyWorld;
    public delegate* unmanaged<long, double, int> Start;
    public delegate* unmanaged<long, float, void> Tick;
    public delegate* unmanaged<long, uint, void> PlayerConnected;
    public delegate* unmanaged<long, uint, void> PlayerDisconnected;
    public delegate* unmanaged<long, uint, uint, byte*, int, void> Rpc;
    public delegate* unmanaged<long, uint, void> EntitySpawned;
    public delegate* unmanaged<long, uint, void> EntityDespawned;
    public delegate* unmanaged<long, uint, ushort, ulong, void> ComponentChanged;
    public delegate* unmanaged<long, uint, ushort, void> ComponentRemoved;
    public delegate* unmanaged<int, int> Reload;
    public delegate* unmanaged<byte*, void> Configure;
    public delegate* unmanaged<byte*, byte*, byte*> PackageRequest;
    public delegate* unmanaged<byte*, void> FreeString;
    public delegate* unmanaged<int, long, long, byte*, int> EditorCall;
    public delegate* unmanaged<void*, void*, long> CreateGlobalWorld;
    public delegate* unmanaged<long, uint, uint, int, void> PlayerMoved;
    public delegate* unmanaged<long, uint, int, int> PauseRequested;
    public delegate* unmanaged<long, void> Idle;
    public delegate* unmanaged<double*, void> PerfSample;
}

/// <summary>Mirrors me::abi::NativeInstanceInfo: one map instance of a server.</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeInstanceInfo
{
    public uint Id;
    public uint Players;
    public ulong Group;
    public int Locked;
    public fixed byte Map[64];
}

internal static unsafe class Native
{
    public static NativeApi* Api;

    public static void Log(int level, string message)
    {
        if (Api == null) { Console.WriteLine(message); return; }
        using var text = new Utf8String(message);
        Api->Log(level, text.Ptr);
    }
}

/// <summary>
/// Native copies of strings that live until the process ends (event sources, subscriber names).
/// Uses the profiler's string table, so the same pointer also names profiler zones.
/// </summary>
internal static unsafe class Interned
{
    private static readonly Dictionary<string, IntPtr> s_strings = new(StringComparer.Ordinal);

    public static byte* Get(string text)
    {
        lock (s_strings)  // worlds may run on several threads (game code: Profiler.Zone)
        {
            if (s_strings.TryGetValue(text, out var p)) return (byte*)p;
            using var utf8 = new Utf8String(text);
            p = (IntPtr)Native.Api->ProfileName(utf8.Ptr);
            s_strings[text] = p;
            return (byte*)p;
        }
    }
}

/// <summary>Temporary null-terminated UTF-8 copy of a string for passing to native code.</summary>
internal readonly unsafe struct Utf8String : IDisposable
{
    public readonly byte* Ptr;
    public Utf8String(string text) { Ptr = (byte*)Marshal.StringToCoTaskMemUTF8(text); }
    public void Dispose() => Marshal.FreeCoTaskMem((IntPtr)Ptr);
}
