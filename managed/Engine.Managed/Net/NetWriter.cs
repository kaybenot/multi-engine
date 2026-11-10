using System.Buffers;
using System.Buffers.Binary;
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Byte-oriented writer for RPC payloads (pooled buffer, varints for integers).
/// Generated <c>Write</c> methods call it; you rarely need it directly.
/// Not usable with <c>using</c> because it is passed by <c>ref</c> — call <see cref="Dispose"/>.
/// </summary>
public ref struct NetWriter
{
    private byte[] _buffer;
    private int _length;

    /// <summary>A writer with a pooled buffer of at least <paramref name="capacity"/> bytes (it grows as needed).</summary>
    /// <param name="capacity">Expected payload size in bytes.</param>
    public NetWriter(int capacity)
    {
        _buffer = ArrayPool<byte>.Shared.Rent(Math.Max(16, capacity));
        _length = 0;
    }

    /// <summary>A writer with a 256-byte pooled buffer.</summary>
    public NetWriter() : this(256) { }

    /// <summary>Bytes written so far.</summary>
    public readonly int Length => _length;
    /// <summary>The bytes written so far (valid until the next write or <see cref="Dispose"/>).</summary>
    public readonly ReadOnlySpan<byte> WrittenSpan => _buffer.AsSpan(0, _length);

    /// <summary>Returns the buffer to the pool. The writer must not be used afterwards.</summary>
    public void Dispose()
    {
        if (_buffer is not null)
        {
            ArrayPool<byte>.Shared.Return(_buffer);
            _buffer = null!;
        }
    }

    private Span<byte> Reserve(int count)
    {
        if (_length + count > _buffer.Length)
        {
            var bigger = ArrayPool<byte>.Shared.Rent(Math.Max(_buffer.Length * 2, _length + count));
            _buffer.AsSpan(0, _length).CopyTo(bigger);
            ArrayPool<byte>.Shared.Return(_buffer);
            _buffer = bigger;
        }
        var span = _buffer.AsSpan(_length, count);
        _length += count;
        return span;
    }

    /// <summary>One byte.</summary>
    public void WriteByte(byte value) => Reserve(1)[0] = value;
    /// <summary>One byte.</summary>
    public void WriteSByte(sbyte value) => WriteByte((byte)value);
    /// <summary>One byte: 1 or 0.</summary>
    public void WriteBool(bool value) => WriteByte(value ? (byte)1 : (byte)0);

    /// <summary>An unsigned integer as a varint: 7 bits per byte, so small numbers take 1 byte.</summary>
    public void WriteVarUInt(ulong value)
    {
        while (value >= 0x80)
        {
            WriteByte((byte)(value | 0x80));
            value >>= 7;
        }
        WriteByte((byte)value);
    }

    /// <summary>A signed integer as a zigzag varint: small positive and negative numbers take 1 byte.</summary>
    public void WriteVarInt(long value) => WriteVarUInt((ulong)((value << 1) ^ (value >> 63)));

    /// <summary>A zigzag varint (see <see cref="WriteVarInt"/>).</summary>
    public void WriteInt16(short value) => WriteVarInt(value);
    /// <summary>A varint (see <see cref="WriteVarUInt"/>).</summary>
    public void WriteUInt16(ushort value) => WriteVarUInt(value);
    /// <summary>A zigzag varint (see <see cref="WriteVarInt"/>).</summary>
    public void WriteInt32(int value) => WriteVarInt(value);
    /// <summary>A varint (see <see cref="WriteVarUInt"/>).</summary>
    public void WriteUInt32(uint value) => WriteVarUInt(value);
    /// <summary>A zigzag varint (see <see cref="WriteVarInt"/>).</summary>
    public void WriteInt64(long value) => WriteVarInt(value);
    /// <summary>A varint (see <see cref="WriteVarUInt"/>).</summary>
    public void WriteUInt64(ulong value) => WriteVarUInt(value);
    /// <summary>4 bytes, little endian.</summary>
    public void WriteSingle(float value) => BinaryPrimitives.WriteSingleLittleEndian(Reserve(4), value);
    /// <summary>8 bytes, little endian.</summary>
    public void WriteDouble(double value) => BinaryPrimitives.WriteDoubleLittleEndian(Reserve(8), value);
    /// <summary>A length prefix (array or string), as a varint.</summary>
    public void WriteLength(int length) => WriteVarUInt((uint)length);
    /// <summary>An entity id, as a varint.</summary>
    public void WriteEntity(EntityId entity) => WriteVarUInt(entity.Value);
    /// <summary>An asset id: 8 bytes, little endian.</summary>
    public void WriteAsset(AssetRef asset) => BinaryPrimitives.WriteUInt64LittleEndian(Reserve(8), asset.Id);

    /// <summary>Three floats: X, Y, Z (12 bytes).</summary>
    public void WriteVector3(Vector3 value)
    {
        WriteSingle(value.X);
        WriteSingle(value.Y);
        WriteSingle(value.Z);
    }

    /// <summary>UTF-8 text with its byte length as a varint prefix; null is written as "".</summary>
    public void WriteString(string? value)
    {
        value ??= string.Empty;
        int count = Encoding.UTF8.GetByteCount(value);
        WriteVarUInt((uint)count);
        Encoding.UTF8.GetBytes(value, Reserve(count));
    }

    /// <summary>Raw copy of any unmanaged struct (fallback for types without a dedicated encoding).</summary>
    public void WriteUnmanaged<T>(T value) where T : unmanaged
    {
        var span = Reserve(Unsafe.SizeOf<T>());
        Unsafe.WriteUnaligned(ref MemoryMarshal.GetReference(span), value);
    }
}
