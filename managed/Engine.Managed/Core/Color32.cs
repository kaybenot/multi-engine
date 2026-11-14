using System.Globalization;
using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// An sRGB color with alpha in 4 bytes, the engine's color for components (<c>Model.Tint</c>,
/// <c>Camera.ClearColor</c>, light colors). In memory, on the wire and in scene files it is the same
/// <c>uint</c> as in C++: 0xAABBGGRR (red in the lowest byte), and it converts to and from <c>uint</c>
/// implicitly. The inspector shows a color picker for it.
/// </summary>
/// <example>
/// <code>
/// World.Get&lt;Model&gt;(e).Tint = new Color32(255, 128, 0);          // orange
/// World.Get&lt;Model&gt;(e).Tint = Color32.FromHex("#4080FF");
/// World.Get&lt;Model&gt;(e).Tint = Color32.Lerp(Color32.White, Color32.Red, damage);
/// </code>
/// </example>
[StructLayout(LayoutKind.Sequential, Size = 4)]
public readonly struct Color32 : IEquatable<Color32>
{
    /// <summary>Red, 0..255 (sRGB).</summary>
    public readonly byte R;
    /// <summary>Green, 0..255 (sRGB).</summary>
    public readonly byte G;
    /// <summary>Blue, 0..255 (sRGB).</summary>
    public readonly byte B;
    /// <summary>Alpha, 0 (transparent) ..255 (opaque).</summary>
    public readonly byte A;

    /// <summary>A color from its channels.</summary>
    /// <param name="r">Red, 0..255.</param>
    /// <param name="g">Green, 0..255.</param>
    /// <param name="b">Blue, 0..255.</param>
    /// <param name="a">Alpha, 255 (opaque) when omitted.</param>
    public Color32(byte r, byte g, byte b, byte a = 255) { R = r; G = g; B = b; A = a; }

    /// <summary>The color packed as 0xAABBGGRR (what C++ and scene files store).</summary>
    public uint Packed => R | (uint)G << 8 | (uint)B << 16 | (uint)A << 24;

    /// <summary>A color from its packed form 0xAABBGGRR.</summary>
    /// <param name="packed">Red in the lowest byte, alpha in the highest.</param>
    /// <returns>The color.</returns>
    public static Color32 FromPacked(uint packed) =>
        new((byte)packed, (byte)(packed >> 8), (byte)(packed >> 16), (byte)(packed >> 24));

    /// <summary>A color from channels in 0..1 (clamped).</summary>
    /// <param name="r">Red.</param>
    /// <param name="g">Green.</param>
    /// <param name="b">Blue.</param>
    /// <param name="a">Alpha (1 when omitted).</param>
    /// <returns>The color.</returns>
    public static Color32 FromFloats(float r, float g, float b, float a = 1f) => new(ToByte(r), ToByte(g), ToByte(b), ToByte(a));

    /// <summary>"#RRGGBB" or "#RRGGBBAA" (the # is optional).</summary>
    /// <param name="hex">The text.</param>
    /// <returns>The color.</returns>
    /// <exception cref="FormatException">Not 6 or 8 hexadecimal digits.</exception>
    public static Color32 FromHex(string hex)
    {
        string h = hex.StartsWith('#') ? hex[1..] : hex;
        if ((h.Length != 6 && h.Length != 8) || !uint.TryParse(h, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out uint v))
            throw new FormatException($"'{hex}' is not #RRGGBB or #RRGGBBAA");
        if (h.Length == 6) v = v << 8 | 0xFF;
        return new((byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v);
    }

    /// <summary>"#RRGGBBAA".</summary>
    /// <returns>The color as text.</returns>
    public string ToHex() => $"#{R:X2}{G:X2}{B:X2}{A:X2}";

    /// <summary>The channels in 0..1 (x = red, ..., w = alpha), still sRGB.</summary>
    /// <returns>The color as floats.</returns>
    public Vector4 ToVector4() => new(R / 255f, G / 255f, B / 255f, A / 255f);

    /// <summary>Blends two colors channel by channel (in sRGB).</summary>
    /// <param name="a">At t = 0.</param>
    /// <param name="b">At t = 1.</param>
    /// <param name="t">0..1 (clamped).</param>
    /// <returns>The blend.</returns>
    public static Color32 Lerp(Color32 a, Color32 b, float t)
    {
        Vector4 v = Vector4.Lerp(a.ToVector4(), b.ToVector4(), Math.Clamp(t, 0f, 1f));
        return FromFloats(v.X, v.Y, v.Z, v.W);
    }

    /// <summary>The same color with another alpha.</summary>
    /// <param name="alpha">0..255.</param>
    /// <returns>The color.</returns>
    public Color32 WithAlpha(byte alpha) => new(R, G, B, alpha);

    /// <summary>Opaque white.</summary>
    public static Color32 White => new(255, 255, 255);
    /// <summary>Opaque black.</summary>
    public static Color32 Black => new(0, 0, 0);
    /// <summary>Opaque red.</summary>
    public static Color32 Red => new(255, 0, 0);
    /// <summary>Opaque green.</summary>
    public static Color32 Green => new(0, 255, 0);
    /// <summary>Opaque blue.</summary>
    public static Color32 Blue => new(0, 0, 255);
    /// <summary>Opaque yellow.</summary>
    public static Color32 Yellow => new(255, 255, 0);
    /// <summary>Fully transparent black.</summary>
    public static Color32 Clear => new(0, 0, 0, 0);

    /// <summary>The packed form (0xAABBGGRR).</summary>
    /// <param name="c">The color.</param>
    public static implicit operator uint(Color32 c) => c.Packed;
    /// <summary>A color from its packed form (0xAABBGGRR), e.g. <c>Tint = 0xFF0080FF</c>.</summary>
    /// <param name="packed">The packed color.</param>
    public static implicit operator Color32(uint packed) => FromPacked(packed);

    /// <summary>Same channels.</summary>
    /// <param name="other">The other color.</param>
    /// <returns>True when equal.</returns>
    public bool Equals(Color32 other) => Packed == other.Packed;
    /// <summary>Same channels.</summary>
    /// <param name="obj">The other object.</param>
    /// <returns>True when it is an equal color.</returns>
    public override bool Equals(object? obj) => obj is Color32 c && Equals(c);
    /// <summary>A hash of the channels.</summary>
    /// <returns>The hash.</returns>
    public override int GetHashCode() => (int)Packed;
    /// <summary>"#RRGGBBAA".</summary>
    /// <returns>The color as text.</returns>
    public override string ToString() => ToHex();
    /// <summary>Same channels.</summary>
    /// <param name="a">One color.</param>
    /// <param name="b">The other.</param>
    public static bool operator ==(Color32 a, Color32 b) => a.Equals(b);
    /// <summary>Different channels.</summary>
    /// <param name="a">One color.</param>
    /// <param name="b">The other.</param>
    public static bool operator !=(Color32 a, Color32 b) => !a.Equals(b);

    private static byte ToByte(float v) => (byte)MathF.Round(Math.Clamp(v, 0f, 1f) * 255f);
}
