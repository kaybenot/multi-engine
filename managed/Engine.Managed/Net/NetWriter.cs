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

    public NetWriter(int capacity)
    {
        _buffer = ArrayPool<byte>.Shared.Rent(Math.Max(16, capacity));
        _length = 0;
    }

    public NetWriter() : this(256) { }

    public readonly int Length => _length;
    public readonly ReadOnlySpan<byte> WrittenSpan => _buffer.AsSpan(0, _length);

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

    public void WriteByte(byte value) => Reserve(1)[0] = value;
    public void WriteSByte(sbyte value) => WriteByte((byte)value);
    public void WriteBool(bool value) => WriteByte(value ? (byte)1 : (byte)0);

    public void WriteVarUInt(ulong value)
    {
        while (value >= 0x80)
        {
            WriteByte((byte)(value | 0x80));
            value >>= 7;
        }
        WriteByte((byte)value);
    }

    public void WriteVarInt(long value) => WriteVarUInt((ulong)((value << 1) ^ (value >> 63)));

    public void WriteInt16(short value) => WriteVarInt(value);
    public void WriteUInt16(ushort value) => WriteVarUInt(value);
    public void WriteInt32(int value) => WriteVarInt(value);
    public void WriteUInt32(uint value) => WriteVarUInt(value);
    public void WriteInt64(long value) => WriteVarInt(value);
    public void WriteUInt64(ulong value) => WriteVarUInt(value);
    public void WriteSingle(float value) => BinaryPrimitives.WriteSingleLittleEndian(Reserve(4), value);
    public void WriteDouble(double value) => BinaryPrimitives.WriteDoubleLittleEndian(Reserve(8), value);
    public void WriteLength(int length) => WriteVarUInt((uint)length);
    public void WriteEntity(EntityId entity) => WriteVarUInt(entity.Value);
    public void WriteAsset(AssetRef asset) => BinaryPrimitives.WriteUInt64LittleEndian(Reserve(8), asset.Id);

    public void WriteVector3(Vector3 value)
    {
        WriteSingle(value.X);
        WriteSingle(value.Y);
        WriteSingle(value.Z);
    }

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
