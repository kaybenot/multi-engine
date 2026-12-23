#include "me/net/BitStream.h"

#include <algorithm>
#include <cmath>

namespace me {

// ---------------------------------------------------------------- BitWriter

void BitWriter::writeBits(uint64_t value, int bits) {
    if (bits <= 0) return;
    if (bits < 64) value &= (uint64_t{1} << bits) - 1;
    size_t needed = (bitPos_ + bits + 7) / 8;
    if (buf_.size() < needed) buf_.resize(needed, 0);
    while (bits > 0) {
        size_t byteIndex = bitPos_ >> 3;
        int bitOffset = static_cast<int>(bitPos_ & 7);
        int n = std::min(8 - bitOffset, bits);
        uint8_t chunk = static_cast<uint8_t>(value & ((1u << n) - 1));
        buf_[byteIndex] |= static_cast<uint8_t>(chunk << bitOffset);
        value >>= n;
        bits -= n;
        bitPos_ += n;
    }
}

void BitWriter::writeVarUInt(uint64_t v) {
    do {
        uint8_t group = v & 0x7F;
        v >>= 7;
        writeBits(group | (v ? 0x80 : 0), 8);
    } while (v);
}

void BitWriter::writeFloat(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    writeBits(u, 32);
}

void BitWriter::writeDouble(double d) {
    uint64_t u;
    std::memcpy(&u, &d, 8);
    writeBits(u, 64);
}

float BitWriter::wrapToRange(float v, float min, float max) {
    const double period = static_cast<double>(max) - static_cast<double>(min);
    if (!(period > 0.0) || !std::isfinite(v)) return min;
    double t = std::fmod(static_cast<double>(v) - min, period);
    if (t < 0.0) t += period;
    if (t >= period) t = 0.0;
    return static_cast<float>(min + t);
}

uint64_t BitWriter::quantize(float v, float min, float max, int bits) {
    const uint64_t maxQ = (bits >= 64) ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
    // in doubles: a float has 24 bits, a field may ask for more (a big world, me::PositionEncoding)
    double t = (max > min) ? (static_cast<double>(v) - min) / (static_cast<double>(max) - min) : 0.0;
    if (!(t >= 0.0)) t = 0.0;  // also catches NaN
    if (t > 1.0) t = 1.0;
    return static_cast<uint64_t>(std::llround(t * static_cast<double>(maxQ)));
}

float BitWriter::dequantize(uint64_t q, float min, float max, int bits) {
    const uint64_t maxQ = (bits >= 64) ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
    double t = maxQ ? static_cast<double>(q) / static_cast<double>(maxQ) : 0.0;
    return static_cast<float>(min + (static_cast<double>(max) - min) * t);
}

void BitWriter::writeQuantized(float v, float min, float max, int bits) { writeBits(quantize(v, min, max, bits), bits); }

void BitWriter::writeBytes(const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    if ((bitPos_ & 7) == 0) {
        size_t start = bitPos_ / 8;
        buf_.resize(start + size, 0);
        if (size) std::memcpy(buf_.data() + start, p, size);
        bitPos_ += size * 8;
        return;
    }
    for (size_t i = 0; i < size; ++i) writeBits(p[i], 8);
}

void BitWriter::writeString(std::string_view s) {
    writeVarUInt(s.size());
    writeBytes(s.data(), s.size());
}

void BitWriter::writeBlob(std::span<const uint8_t> blob) {
    // No alignment padding: writers get concatenated with append() at arbitrary bit
    // offsets, so the encoding must not depend on the absolute position in the buffer.
    writeVarUInt(blob.size());
    writeBytes(blob.data(), blob.size());
}

void BitWriter::append(const BitWriter& other) {
    size_t fullBytes = other.bitPos_ / 8;
    int restBits = static_cast<int>(other.bitPos_ & 7);
    writeBytes(other.buf_.data(), fullBytes);
    if (restBits) writeBits(other.buf_[fullBytes], restBits);
}

void BitWriter::alignToByte() {
    int rem = static_cast<int>(bitPos_ & 7);
    if (rem) writeBits(0, 8 - rem);
}

// ---------------------------------------------------------------- BitReader

uint64_t BitReader::readBits(int bits) {
    if (bits <= 0 || error_) return 0;
    if (bitPos_ + bits > data_.size() * 8) {
        error_ = true;
        return 0;
    }
    uint64_t result = 0;
    int shift = 0;
    while (bits > 0) {
        size_t byteIndex = bitPos_ >> 3;
        int bitOffset = static_cast<int>(bitPos_ & 7);
        int n = std::min(8 - bitOffset, bits);
        uint64_t chunk = (data_[byteIndex] >> bitOffset) & ((1u << n) - 1);
        result |= chunk << shift;
        shift += n;
        bits -= n;
        bitPos_ += n;
    }
    return result;
}

uint64_t BitReader::readVarUInt() {
    uint64_t result = 0;
    for (int i = 0; i < 10; ++i) {
        uint64_t group = readBits(8);
        if (error_) return 0;
        result |= (group & 0x7F) << (7 * i);
        if (!(group & 0x80)) return result;
    }
    error_ = true;  // more than 10 groups: malformed
    return 0;
}

float BitReader::readFloat() {
    uint32_t u = static_cast<uint32_t>(readBits(32));
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

double BitReader::readDouble() {
    uint64_t u = readBits(64);
    double d;
    std::memcpy(&d, &u, 8);
    return d;
}

float BitReader::readQuantized(float min, float max, int bits) { return BitWriter::dequantize(readBits(bits), min, max, bits); }

bool BitReader::readBytes(void* out, size_t size) {
    auto* p = static_cast<uint8_t*>(out);
    if (error_ || bitPos_ + size * 8 > data_.size() * 8) {
        error_ = true;
        if (size) std::memset(out, 0, size);
        return false;
    }
    if ((bitPos_ & 7) == 0) {
        if (size) std::memcpy(p, data_.data() + bitPos_ / 8, size);
        bitPos_ += size * 8;
        return true;
    }
    for (size_t i = 0; i < size; ++i) p[i] = static_cast<uint8_t>(readBits(8));
    return !error_;
}

std::string BitReader::readString(size_t maxLength) {
    uint64_t len = readVarUInt();
    if (error_ || len > maxLength || len * 8 > bitsRemaining()) {
        error_ = true;
        return {};
    }
    std::string s(static_cast<size_t>(len), '\0');
    readBytes(s.data(), s.size());
    return s;
}

std::span<const uint8_t> BitReader::readBlob(size_t maxLength) {
    uint64_t len = readVarUInt();
    if (error_ || len > maxLength || len * 8 > bitsRemaining()) {
        error_ = true;
        return {};
    }
    const size_t n = static_cast<size_t>(len);
    if ((bitPos_ & 7) == 0) {  // aligned: hand out a view, no copy
        auto view = data_.subspan(bitPos_ / 8, n);
        bitPos_ += n * 8;
        return view;
    }
    blobScratch_.resize(n);
    readBytes(blobScratch_.data(), n);
    return {blobScratch_.data(), n};
}

void BitReader::alignToByte() {
    int rem = static_cast<int>(bitPos_ & 7);
    if (rem) readBits(8 - rem);
}

}  // namespace me
