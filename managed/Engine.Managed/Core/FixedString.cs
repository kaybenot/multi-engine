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
    /// <summary>Size in bytes, including the terminating zero (so at most 63 bytes of text).</summary>
    public const int Capacity = 64;
    private byte _first;

    /// <summary>Copies the text (cut to 63 UTF-8 bytes at a character boundary); null gives an empty string.</summary>
    /// <param name="text">The text to store.</param>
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

    /// <summary>Length of the text in UTF-8 bytes (not characters).</summary>
    public readonly int Length
    {
        get
        {
            ReadOnlySpan<byte> bytes = this;
            int end = bytes.IndexOf((byte)0);
            return end < 0 ? Capacity : end;
        }
    }

    /// <summary>True for "".</summary>
    public readonly bool IsEmpty => this[0] == 0;

    /// <summary>The text as a string (allocates).</summary>
    public override readonly string ToString()
    {
        ReadOnlySpan<byte> bytes = this;
        return Encoding.UTF8.GetString(bytes[..Length]);
    }

    /// <summary>A string converts automatically: <c>name.Value = "Goblin";</c></summary>
    public static implicit operator FixedString64(string? text) => new(text);
    /// <summary>Converts back automatically where a string is expected (allocates).</summary>
    public static implicit operator string(FixedString64 text) => text.ToString();

    /// <summary>Same text (byte by byte).</summary>
    public readonly bool Equals(FixedString64 other)
    {
        ReadOnlySpan<byte> a = this, b = other;
        return a[..Length].SequenceEqual(b[..other.Length]);
    }
    /// <inheritdoc/>
    public override readonly bool Equals(object? obj) => obj is FixedString64 other && Equals(other);
    /// <inheritdoc/>
    public override readonly int GetHashCode()
    {
        ReadOnlySpan<byte> bytes = this;
        var hash = new HashCode();
        hash.AddBytes(bytes[..Length]);
        return hash.ToHashCode();
    }
    /// <summary>Same text.</summary>
    public static bool operator ==(FixedString64 a, FixedString64 b) => a.Equals(b);
    /// <summary>Different text.</summary>
    public static bool operator !=(FixedString64 a, FixedString64 b) => !a.Equals(b);
}
