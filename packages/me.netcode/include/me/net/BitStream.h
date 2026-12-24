#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace me {

// Bit-packed writer (LSB first). Used for everything the engine puts on the wire.
class BitWriter {
public:
    void writeBits(uint64_t value, int bits);
    void writeBool(bool b) { writeBits(b ? 1u : 0u, 1); }
    void writeU8(uint8_t v) { writeBits(v, 8); }
    void writeU16(uint16_t v) { writeBits(v, 16); }
    void writeU32(uint32_t v) { writeBits(v, 32); }
    void writeVarUInt(uint64_t v);
    void writeVarInt(int64_t v) { writeVarUInt((static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63)); }
    void writeFloat(float f);
    void writeDouble(double d);
    // Maps [min,max] onto `bits` bits. Values outside the range are clamped.
    void writeQuantized(float v, float min, float max, int bits);
    // For periodic values (angles): wraps v into [min,max) first, so nothing is clamped.
    void writeQuantizedWrapped(float v, float min, float max, int bits) { writeQuantized(wrapToRange(v, min, max), min, max, bits); }
    // v moved by whole periods (max - min) into [min, max). NaN / infinity become min.
    static float wrapToRange(float v, float min, float max);
    // The integer writeQuantized sends for v (0 .. 2^bits - 1) and the value readQuantized makes of it: delta
    // compression (me/replication/Protocol.h) works on these integers, so both sides agree on every bit.
    static uint64_t quantize(double v, float min, float max, int bits);
    static float dequantize(uint64_t q, float min, float max, int bits) { return static_cast<float>(dequantizeExact(q, min, max, bits)); }
    static double dequantizeExact(uint64_t q, float min, float max, int bits);
    void writeBytes(const void* data, size_t size);
    void writeString(std::string_view s);
    // Length-prefixed blob (varint length + bytes).
    void writeBlob(std::span<const uint8_t> blob);
    void alignToByte();
    // Appends everything written to `other` (bit-exact, no padding in between).
    void append(const BitWriter& other);

    size_t bitCount() const { return bitPos_; }
    size_t byteCount() const { return (bitPos_ + 7) / 8; }
    bool empty() const { return bitPos_ == 0; }
    std::span<const uint8_t> bytes() const { return {buf_.data(), byteCount()}; }
    void clear() {
        buf_.clear();
        bitPos_ = 0;
    }

private:
    std::vector<uint8_t> buf_;
    size_t bitPos_ = 0;
};

// Reader for data written by BitWriter. Never reads out of bounds: on overflow or
// malformed data it sets an error flag and returns zeros. Always check ok() before
// trusting what was read (all client input is untrusted).
class BitReader {
public:
    explicit BitReader(std::span<const uint8_t> data) : data_(data) {}

    uint64_t readBits(int bits);
    bool readBool() { return readBits(1) != 0; }
    uint8_t readU8() { return static_cast<uint8_t>(readBits(8)); }
    uint16_t readU16() { return static_cast<uint16_t>(readBits(16)); }
    uint32_t readU32() { return static_cast<uint32_t>(readBits(32)); }
    uint64_t readVarUInt();
    int64_t readVarInt() {
        uint64_t u = readVarUInt();
        return static_cast<int64_t>((u >> 1) ^ (~(u & 1) + 1));
    }
    float readFloat();
    double readDouble();
    float readQuantized(float min, float max, int bits);
    bool readBytes(void* out, size_t size);
    std::string readString(size_t maxLength = 4096);
    // Length-prefixed blob written by writeBlob(). The returned view is valid until the
    // next readBlob() on this reader (or for as long as the source buffer, if aligned).
    std::span<const uint8_t> readBlob(size_t maxLength = 1 << 20);
    void alignToByte();

    bool ok() const { return !error_; }
    void fail() { error_ = true; }
    size_t bitsRemaining() const { return error_ ? 0 : data_.size() * 8 - bitPos_; }

private:
    std::span<const uint8_t> data_;
    size_t bitPos_ = 0;
    bool error_ = false;
    std::vector<uint8_t> blobScratch_;
};

}  // namespace me
