using System.Buffers.Binary;
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>Thrown when a message is truncated or malformed. Handlers never see such messages.</summary>
public sealed class NetReadException : Exception
{
    /// <summary>A read failure with its reason.</summary>
    public NetReadException(string message) : base(message) { }
}

/// <summary>Reader for payloads produced by <see cref="NetWriter"/>. Treat all input as untrusted.</summary>
public ref struct NetReader
{
    private readonly ReadOnlySpan<byte> _data;
    private int _position;

    /// <summary>Reads <paramref name="data"/> from the start.</summary>
    public NetReader(ReadOnlySpan<byte> data)
    {
        _data = data;
        _position = 0;
    }

    /// <summary>Bytes not read yet.</summary>
    public readonly int Remaining => _data.Length - _position;

    private ReadOnlySpan<byte> Take(int count)
    {
        if (count < 0 || count > Remaining) throw new NetReadException($"message too short (wanted {count} bytes, {Remaining} left)");
        var span = _data.Slice(_position, count);
        _position += count;
        return span;
    }

    /// <summary>One byte. Throws <see cref="NetReadException"/> at the end of the data (as does every Read method).</summary>
    public byte ReadByte() => Take(1)[0];
    /// <summary>One byte.</summary>
    public sbyte ReadSByte() => (sbyte)ReadByte();
    /// <summary>One byte; anything but 0 is true.</summary>
    public bool ReadBool() => ReadByte() != 0;

    /// <summary>A varint written by <see cref="NetWriter.WriteVarUInt"/>.</summary>
    public ulong ReadVarUInt()
    {
        ulong result = 0;
        for (int shift = 0; shift < 70; shift += 7)
        {
            byte b = ReadByte();
            result |= (ulong)(b & 0x7F) << shift;
            if ((b & 0x80) == 0) return result;
        }
        throw new NetReadException("varint too long");
    }

    /// <summary>A zigzag varint written by <see cref="NetWriter.WriteVarInt"/>.</summary>
    public long ReadVarInt()
    {
        ulong u = ReadVarUInt();
        return (long)(u >> 1) ^ -(long)(u & 1);
    }

    /// <summary>A zigzag varint; throws <see cref="OverflowException"/> if it does not fit.</summary>
    public short ReadInt16() => checked((short)ReadVarInt());
    /// <summary>A varint; throws <see cref="OverflowException"/> if it does not fit.</summary>
    public ushort ReadUInt16() => checked((ushort)ReadVarUInt());
    /// <summary>A zigzag varint; throws <see cref="OverflowException"/> if it does not fit.</summary>
    public int ReadInt32() => checked((int)ReadVarInt());
    /// <summary>A varint; throws <see cref="OverflowException"/> if it does not fit.</summary>
    public uint ReadUInt32() => checked((uint)ReadVarUInt());
    /// <summary>A zigzag varint.</summary>
    public long ReadInt64() => ReadVarInt();
    /// <summary>A varint.</summary>
    public ulong ReadUInt64() => ReadVarUInt();
    /// <summary>4 bytes, little endian.</summary>
    public float ReadSingle() => BinaryPrimitives.ReadSingleLittleEndian(Take(4));
    /// <summary>8 bytes, little endian.</summary>
    public double ReadDouble() => BinaryPrimitives.ReadDoubleLittleEndian(Take(8));
    /// <summary>An entity id (varint).</summary>
    public EntityId ReadEntity() => new(ReadUInt32());
    /// <summary>An asset id (8 bytes).</summary>
    public AssetRef ReadAsset() => new(BinaryPrimitives.ReadUInt64LittleEndian(Take(8)));
    /// <summary>Three floats: X, Y, Z.</summary>
    public Vector3 ReadVector3() => new(ReadSingle(), ReadSingle(), ReadSingle());

    /// <summary>
    /// A length prefix. Rejected when larger than <paramref name="max"/>, and always when larger than the number of bytes
    /// left (every element takes at least one): bad input cannot make the reader allocate more than the message holds.
    /// </summary>
    /// <param name="max">The largest accepted length (default: whatever the message holds).</param>
    public int ReadLength(int max = int.MaxValue)
    {
        ulong length = ReadVarUInt();
        max = Math.Min(max, Remaining);
        if (length > (ulong)max) throw new NetReadException($"length {length} exceeds limit {max}");
        return (int)length;
    }

    /// <summary>Text written by <see cref="NetWriter.WriteString"/>.</summary>
    /// <param name="maxBytes">The longest accepted text in UTF-8 bytes (default: whatever the message holds).</param>
    public string ReadString(int maxBytes = int.MaxValue) => Encoding.UTF8.GetString(Take(ReadLength(maxBytes)));

    /// <summary>Raw copy of an unmanaged struct written by <see cref="NetWriter.WriteUnmanaged{T}"/>.</summary>
    public T ReadUnmanaged<T>() where T : unmanaged =>
        Unsafe.ReadUnaligned<T>(ref MemoryMarshal.GetReference(Take(Unsafe.SizeOf<T>())));
}
