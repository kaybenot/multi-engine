using System.Runtime.InteropServices;

namespace MultiEngine.Rendering;

/// <summary>The C functions of me.render.universal (src/ManagedFeatures.cpp).</summary>
internal static unsafe class Native
{
    private const string Lib = "me.render.universal";

    [StructLayout(LayoutKind.Sequential)]
    public struct Callbacks
    {
        public delegate* unmanaged<byte*, long> Create;
        public delegate* unmanaged<long, byte*, void> Configure;
        public delegate* unmanaged<long, void*, void> Setup;
        public delegate* unmanaged<long, void*, void> Record;
        public delegate* unmanaged<long, void> Destroy;
        public delegate* unmanaged<long, void*, void> Prewarm;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct DrawRenderers
    {
        public int Queue;
        public uint LayerMask;
        public uint OverrideMaterial;
        public uint Color, Depth;
        public int NoDepth;
        public int DepthTest, DepthWrite, Cull;
    }

    [DllImport(Lib)] public static extern void meRenderSetManagedCallbacks(Callbacks* callbacks);
    [DllImport(Lib)] public static extern void meRenderRegisterManagedFeature(byte* id, byte* displayName, byte* description, int injection, byte* fieldsJson);
    [DllImport(Lib)] public static extern void meRenderUnregisterManagedFeatures();

    [DllImport(Lib)] public static extern void* meRenderContextRenderer(void* ctx);
    [DllImport(Lib)] public static extern uint meRenderCameraColor(void* ctx);
    [DllImport(Lib)] public static extern uint meRenderCameraDepth(void* ctx);
    [DllImport(Lib)] public static extern void meRenderSetCameraColor(void* ctx, uint texture);
    [DllImport(Lib)] public static extern int meRenderInjectionPoint(void* ctx);
    [DllImport(Lib)] public static extern void meRenderSize(void* ctx, uint texture, uint* width, uint* height);
    [DllImport(Lib)] public static extern uint meRenderCreateTexture(void* ctx, byte* name, uint width, uint height, int format);
    [DllImport(Lib)] public static extern void meRenderCamera(void* ctx, float* view, float* projection, float* position, float* time);
    [DllImport(Lib)] public static extern void meRenderDrawRenderers(void* ctx, byte* pass, DrawRenderers* settings);
    [DllImport(Lib)] public static extern void meRenderFullScreen(void* ctx, byte* pass, uint material, uint source, uint destination);
    [DllImport(Lib)] public static extern void meRenderBlit(void* ctx, byte* pass, uint source, uint destination);
    [DllImport(Lib)] public static extern void* meRenderPrewarmRenderer(void* warm);
    [DllImport(Lib)] public static extern int meRenderPrewarmInjectionPoint(void* warm);
    [DllImport(Lib)] public static extern void meRenderPrewarmDrawRenderers(void* warm, DrawRenderers* settings, int colorFormat);
    [DllImport(Lib)] public static extern void meRenderPrewarmFullScreen(void* warm, uint material, int destinationFormat);
    [DllImport(Lib)] public static extern void meRenderBeginGroup(void* ctx, byte* name);
    [DllImport(Lib)] public static extern void meRenderEndGroup(void* ctx);

    [DllImport(Lib)] public static extern uint meRenderMaterialCreate(void* renderer, ulong asset);
    [DllImport(Lib)] public static extern uint meRenderBuiltinEffect(void* renderer, int effect);
    [DllImport(Lib)] public static extern void meRenderMaterialSet(void* renderer, uint material, byte* reference, float x, float y, float z, float w);
    [DllImport(Lib)] public static extern void meRenderMaterialDestroy(void* renderer, uint material);
    [DllImport(Lib)] public static extern int meRenderMaterialIsFullScreen(void* renderer, uint material);
}

/// <summary>A temporary null-terminated UTF-8 copy of a string.</summary>
internal readonly unsafe struct NativeText : IDisposable
{
    public readonly byte* Ptr;
    public NativeText(string text) => Ptr = (byte*)Marshal.StringToCoTaskMemUTF8(text);
    public void Dispose() => Marshal.FreeCoTaskMem((IntPtr)Ptr);
}
