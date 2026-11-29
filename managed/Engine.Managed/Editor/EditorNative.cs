using System.Runtime.InteropServices;
using MultiEngine.Interop;

namespace MultiEngine.Editor;

/// <summary>
/// The editor's functions for C# editor extensions. Mirrors me::editor::EditorGuiApi
/// (editor/src/ManagedEditor.cpp) field for field: change both together.
/// </summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct EditorGuiApi
{
    public const uint CurrentVersion = 3;

    public uint StructSize;
    public uint Version;

    // windows
    public delegate* unmanaged<byte*, byte*, int*, float, float, int> BeginWindow;
    public delegate* unmanaged<int, void> EndWindow;
    // text and layout
    public delegate* unmanaged<byte*, int, void> Text;
    public delegate* unmanaged<byte*, int, void> HelpBox;
    public delegate* unmanaged<void> Separator;
    public delegate* unmanaged<float, void> Space;
    public delegate* unmanaged<void> SameLine;
    public delegate* unmanaged<void> BeginHorizontal;
    public delegate* unmanaged<void> EndHorizontal;
    public delegate* unmanaged<float, void> Indent;
    public delegate* unmanaged<int, void> BeginDisabled;
    public delegate* unmanaged<void> EndDisabled;
    public delegate* unmanaged<byte*, float, int, int> BeginChild;
    public delegate* unmanaged<void> EndChild;
    public delegate* unmanaged<float> AvailableWidth;
    public delegate* unmanaged<byte*, void> PushId;
    public delegate* unmanaged<void> PopId;
    public delegate* unmanaged<byte*, void> Tooltip;
    // buttons
    public delegate* unmanaged<byte*, int, float, int, byte*, int> Button;
    public delegate* unmanaged<byte*, int, byte*, int, int> IconButton;
    public delegate* unmanaged<byte*, int, int> Selectable;
    public delegate* unmanaged<byte*, int, int, int> Foldout;
    // fields
    public delegate* unmanaged<byte*, int*, int> Toggle;
    public delegate* unmanaged<byte*, float*, float, float, int, int> FloatField;
    public delegate* unmanaged<byte*, int*, int, int, int, int> IntField;
    public delegate* unmanaged<byte*, float*, int> Vector3Field;
    public delegate* unmanaged<byte*, float*, int, int> ColorField;
    public delegate* unmanaged<byte*, byte*, int, byte**, int> TextField;
    public delegate* unmanaged<byte*, int*, byte*, int> Dropdown;
    public delegate* unmanaged<byte*, ulong*, uint, int> AssetField;
    public delegate* unmanaged<byte*, uint*, int> EntityField;
    public delegate* unmanaged<ulong, float, void> AssetPreview;
    public delegate* unmanaged<float, byte*, void> ProgressBar;
    // the editor
    public delegate* unmanaged<void*> EditWorld;
    public delegate* unmanaged<void*> ViewedWorld;
    public delegate* unmanaged<int> IsPlaying;
    public delegate* unmanaged<uint*, uint, uint> Selection;
    public delegate* unmanaged<uint*, uint, void> Select;
    public delegate* unmanaged<void> MarkSceneChanged;
    public delegate* unmanaged<byte*, uint> CreateEntity;
    public delegate* unmanaged<ulong, byte*> AssetPath;
    public delegate* unmanaged<byte*, ulong> AssetByPath;
    public delegate* unmanaged<byte*> SelectedAsset;
    public delegate* unmanaged<byte*> ProjectFolder;
    public delegate* unmanaged<byte*, void> FocusWindow;
    public delegate* unmanaged<uint, ulong*, uint, uint> ListAssets;
    // undo (version 2)
    public delegate* unmanaged<int, void> UndoWindow;
    public delegate* unmanaged<int, void> UndoIgnore;
    public delegate* unmanaged<byte*, void> UndoChanged;
    // files of the project's content (version 3)
    public delegate* unmanaged<byte*, byte*, byte**, ulong> WriteAsset;
    public delegate* unmanaged<byte*, byte**, int> DeleteAsset;
    public delegate* unmanaged<byte*, byte*, byte**, int> MoveAsset;
    public delegate* unmanaged<void> RefreshAssets;
    public delegate* unmanaged<byte*, int> OpenAsset;
    public delegate* unmanaged<byte*, int> SelectAsset;
}

internal static unsafe class EditorNative
{
    private static EditorGuiApi* s_api;
    private static bool s_checked;

    /// <summary>The editor's functions, or null outside the editor (games, servers, tests).</summary>
    public static EditorGuiApi* Api
    {
        get
        {
            if (s_checked) return s_api;
            s_checked = true;
            if (Native.Api == null || Native.Api->EditorApi == null) return null;
            var api = (EditorGuiApi*)Native.Api->EditorApi();
            if (api != null && (api->StructSize != (uint)sizeof(EditorGuiApi) || api->Version != EditorGuiApi.CurrentVersion))
            {
                Log.Error("Editor API mismatch: rebuild the engine and the C# projects together");
                api = null;
            }
            s_api = api;
            return s_api;
        }
    }

    /// <summary>The functions, or an exception explaining that this only works in the editor.</summary>
    public static EditorGuiApi* Require()
    {
        var api = Api;
        if (api == null) throw new InvalidOperationException("MultiEngine.Editor works only inside the Multi Engine editor (Scripts/Editor code).");
        return api;
    }

    public static string? String(byte* utf8) => utf8 == null ? null : Marshal.PtrToStringUTF8((IntPtr)utf8);
}

/// <summary>A UTF-8 copy of a string for one native call (null stays null).</summary>
internal readonly unsafe ref struct U8
{
    public readonly byte* Ptr;
    public U8(string? text) { Ptr = text is null ? null : (byte*)Marshal.StringToCoTaskMemUTF8(text); }
    public void Dispose() { if (Ptr != null) Marshal.FreeCoTaskMem((IntPtr)Ptr); }
}
