using System.Runtime.CompilerServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Short text that can live in a component or an event (which may only hold unmanaged data):
/// up to 63 bytes of UTF-8, zero terminated. Converts to and from <c>string</c> implicitly; longer
/// text is cut at a character boundary. The editor shows it as a text field.
/// </summary>
[InlineArray(Capacity)]
public struct FixedString64 : IEquatable<FixedString64>
{
    public const int Capacity = 64;
    private byte _first;

    public FixedString64(string? text)
    {
        if (string.IsNullOrEmpty(text)) return;
        Span<byte> buffer = this;
        int length = 0;
        foreach (var rune in text.EnumerateRunes())
        {
            int needed = rune.Utf8SequenceLength;
            if (length + needed > Capacity - 1) break;
            length += rune.EncodeToUtf8(buffer[length..]);
        }
        buffer[length] = 0;
    }

    public readonly int Length
    {
        get
        {
            ReadOnlySpan<byte> bytes = this;
            int end = bytes.IndexOf((byte)0);
            return end < 0 ? Capacity : end;
        }
    }

    public readonly bool IsEmpty => this[0] == 0;

    public override readonly string ToString()
    {
        ReadOnlySpan<byte> bytes = this;
        return Encoding.UTF8.GetString(bytes[..Length]);
    }

    public static implicit operator FixedString64(string? text) => new(text);
    public static implicit operator string(FixedString64 text) => text.ToString();

    public readonly bool Equals(FixedString64 other)
    {
        ReadOnlySpan<byte> a = this, b = other;
        return a[..Length].SequenceEqual(b[..other.Length]);
    }
    public override readonly bool Equals(object? obj) => obj is FixedString64 other && Equals(other);
    public override readonly int GetHashCode()
    {
        ReadOnlySpan<byte> bytes = this;
        var hash = new HashCode();
        hash.AddBytes(bytes[..Length]);
        return hash.ToHashCode();
    }
    public static bool operator ==(FixedString64 a, FixedString64 b) => a.Equals(b);
    public static bool operator !=(FixedString64 a, FixedString64 b) => !a.Equals(b);
}
