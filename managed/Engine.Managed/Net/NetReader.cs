using System.Buffers.Binary;
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>Thrown when a message is truncated or malformed. Handlers never see such messages.</summary>
public sealed class NetReadException : Exception
{
    public NetReadException(string message) : base(message) { }
}

/// <summary>Reader for payloads produced by <see cref="NetWriter"/>. Treat all input as untrusted.</summary>
public ref struct NetReader
{
    private readonly ReadOnlySpan<byte> _data;
    private int _position;

    public NetReader(ReadOnlySpan<byte> data)
    {
        _data = data;
        _position = 0;
    }

    public readonly int Remaining => _data.Length - _position;

    private ReadOnlySpan<byte> Take(int count)
    {
        if (count < 0 || count > Remaining) throw new NetReadException($"message too short (wanted {count} bytes, {Remaining} left)");
        var span = _data.Slice(_position, count);
        _position += count;
        return span;
    }

    public byte ReadByte() => Take(1)[0];
    public sbyte ReadSByte() => (sbyte)ReadByte();
    public bool ReadBool() => ReadByte() != 0;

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

    public long ReadVarInt()
    {
        ulong u = ReadVarUInt();
        return (long)(u >> 1) ^ -(long)(u & 1);
    }

    public short ReadInt16() => checked((short)ReadVarInt());
    public ushort ReadUInt16() => checked((ushort)ReadVarUInt());
    public int ReadInt32() => checked((int)ReadVarInt());
    public uint ReadUInt32() => checked((uint)ReadVarUInt());
    public long ReadInt64() => ReadVarInt();
    public ulong ReadUInt64() => ReadVarUInt();
    public float ReadSingle() => BinaryPrimitives.ReadSingleLittleEndian(Take(4));
    public double ReadDouble() => BinaryPrimitives.ReadDoubleLittleEndian(Take(8));
    public EntityId ReadEntity() => new(ReadUInt32());
    public AssetRef ReadAsset() => new(BinaryPrimitives.ReadUInt64LittleEndian(Take(8)));
    public Vector3 ReadVector3() => new(ReadSingle(), ReadSingle(), ReadSingle());

    public int ReadLength(int max = 65536)
    {
        ulong length = ReadVarUInt();
        if (length > (ulong)max) throw new NetReadException($"length {length} exceeds limit {max}");
        return (int)length;
    }

    public string ReadString(int maxBytes = 65536) => Encoding.UTF8.GetString(Take(ReadLength(maxBytes)));

    public T ReadUnmanaged<T>() where T : unmanaged =>
        Unsafe.ReadUnaligned<T>(ref MemoryMarshal.GetReference(Take(Unsafe.SizeOf<T>())));
}
