// A BC6H encoder (unsigned). A block is one or two lines through color space: 16 (one line) or 8 (two lines) places on a
// line, each texel takes the nearest. The format has 14 modes that share 128 bits differently between the lines' ends:
// precise ends that must lie close together, or coarse ones anywhere. What is done here:
//
//   1. a line through the texels: the axis on which they vary most, its ends at the outermost texels;
//   2. every mode whose bits can hold the ends, from the most precise; the ends are refitted once (least squares);
//   3. two lines where one leaves an error: the partitions are ranked by what their best lines would leave, the first
//      few are tried.
//
// Errors are measured on the bits of the half floats. Those grow with the logarithm of the value, so a dark corner of a
// panorama counts as much as the sun in it.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "TextureCompression.h"

namespace me {
namespace {

// The layout of a mode's bits after its number, from the lowest: channel (r g b), end (w x: line 1, y z: line 2), bits
// (first:last; a single one alone); d: the partition. Table 5 of the BC6H chapter of the Khronos Data Format Specification.
struct ModeText {
    uint8_t number, numberBits, endBits, deltaBits[3];
    bool delta;
    const char* layout;
};
constexpr ModeText kModeTexts[14] = {
    {0b00, 2, 10, {5, 5, 5}, true,
     "gy4 by4 bz4 rw0:9 gw0:9 bw0:9 rx0:4 gz4 gy0:3 gx0:4 bz0 gz0:3 bx0:4 bz1 by0:3 ry0:4 bz2 rz0:4 bz3 d"},
    {0b01, 2, 7, {6, 6, 6}, true,
     "gy5 gz4 gz5 rw0:6 bz0 bz1 by4 gw0:6 by5 bz2 gy4 bw0:6 bz3 bz5 bz4 rx0:5 gy0:3 gx0:5 gz0:3 bx0:5 by0:3 ry0:5 rz0:5 d"},
    {0b00010, 5, 11, {5, 4, 4}, true,
     "rw0:9 gw0:9 bw0:9 rx0:4 rw10 gy0:3 gx0:3 gw10 bz0 gz0:3 bx0:3 bw10 bz1 by0:3 ry0:4 bz2 rz0:4 bz3 d"},
    {0b00110, 5, 11, {4, 5, 4}, true,
     "rw0:9 gw0:9 bw0:9 rx0:3 rw10 gz4 gy0:3 gx0:4 gw10 gz0:3 bx0:3 bw10 bz1 by0:3 ry0:3 bz0 bz2 rz0:3 gy4 bz3 d"},
    {0b01010, 5, 11, {4, 4, 5}, true,
     "rw0:9 gw0:9 bw0:9 rx0:3 rw10 by4 gy0:3 gx0:3 gw10 bz0 gz0:3 bx0:4 bw10 by0:3 ry0:3 bz1 bz2 rz0:3 bz4 bz3 d"},
    {0b01110, 5, 9, {5, 5, 5}, true,
     "rw0:8 by4 gw0:8 gy4 bw0:8 bz4 rx0:4 gz4 gy0:3 gx0:4 bz0 gz0:3 bx0:4 bz1 by0:3 ry0:4 bz2 rz0:4 bz3 d"},
    {0b10010, 5, 8, {6, 5, 5}, true,
     "rw0:7 gz4 by4 gw0:7 bz2 gy4 bw0:7 bz3 bz4 rx0:5 gy0:3 gx0:4 bz0 gz0:3 bx0:4 bz1 by0:3 ry0:5 rz0:5 d"},
    {0b10110, 5, 8, {5, 6, 5}, true,
     "rw0:7 bz0 by4 gw0:7 gy5 gy4 bw0:7 gz5 bz4 rx0:4 gz4 gy0:3 gx0:5 gz0:3 bx0:4 bz1 by0:3 ry0:4 bz2 rz0:4 bz3 d"},
    {0b11010, 5, 8, {5, 5, 6}, true,
     "rw0:7 bz1 by4 gw0:7 by5 gy4 bw0:7 bz5 bz4 rx0:4 gz4 gy0:3 gx0:4 bz0 gz0:3 bx0:5 by0:3 ry0:4 bz2 rz0:4 bz3 d"},
    {0b11110, 5, 6, {6, 6, 6}, false,
     "rw0:5 gz4 bz0 bz1 by4 gw0:5 gy5 by5 bz2 gy4 bw0:5 gz5 bz3 bz5 bz4 rx0:5 gy0:3 gx0:5 gz0:3 bx0:5 by0:3 ry0:5 rz0:5 d"},
    {0b00011, 5, 10, {10, 10, 10}, false, "rw0:9 gw0:9 bw0:9 rx0:9 gx0:9 bx0:9"},
    {0b00111, 5, 11, {9, 9, 9}, true, "rw0:9 gw0:9 bw0:9 rx0:8 rw10 gx0:8 gw10 bx0:8 bw10"},
    {0b01011, 5, 12, {8, 8, 8}, true, "rw0:9 gw0:9 bw0:9 rx0:7 rw11:10 gx0:7 gw11:10 bx0:7 bw11:10"},
    {0b01111, 5, 16, {4, 4, 4}, true, "rw0:9 gw0:9 bw0:9 rx0:3 rw15:10 gx0:3 gw15:10 bx0:3 bw15:10"},
};
constexpr int kTwoLineModes = 10;  // the first ones

// Modes by the precision of their ends, the best first.
constexpr int kOneLineOrder[] = {13, 12, 11, 10};
constexpr int kTwoLineOrder[] = {2, 3, 4, 0, 5, 6, 7, 8, 1, 9};

struct Field {
    uint8_t channel, end, bit;  // end 4: the partition
};
struct Mode {
    std::array<Field, 80> fields;
    int count = 0;
};
const std::array<Mode, 14>& modes() {
    static const std::array<Mode, 14> all = [] {
        std::array<Mode, 14> out;
        for (size_t m = 0; m < out.size(); ++m) {
            Mode& mode = out[m];
            auto add = [&](int channel, int end, int bit) {
                mode.fields[static_cast<size_t>(mode.count++)] = {static_cast<uint8_t>(channel), static_cast<uint8_t>(end), static_cast<uint8_t>(bit)};
            };
            for (const char* p = kModeTexts[m].layout; *p;) {
                if (*p == ' ') {
                    ++p;
                } else if (*p == 'd') {
                    for (int bit = 0; bit < 5; ++bit) add(0, 4, bit);
                    ++p;
                } else {
                    const int channel = p[0] == 'r' ? 0 : p[0] == 'g' ? 1 : 2, end = p[1] - 'w';
                    p += 2;
                    auto number = [&] {
                        int n = 0;
                        while (*p >= '0' && *p <= '9') n = n * 10 + (*p++ - '0');
                        return n;
                    };
                    const int first = number();
                    int last = first;
                    if (*p == ':') last = (++p, number());
                    for (int bit = first;; bit += first < last ? 1 : -1) {
                        add(channel, end, bit);
                        if (bit == last) break;
                    }
                }
            }
        }
        return out;
    }();
    return all;
}

// Which texels lie on the second line (bit n: texel n), and the texel of the second line whose highest index bit is left out.
constexpr uint16_t kPartitions[32] = {0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80,
                                      0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000, 0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310,
                                      0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C};
constexpr uint8_t kAnchors[32] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2};

constexpr int kWeights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr int kWeights4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

using Color = std::array<float, 3>;
using Ends = std::array<Color, 4>;                 // line 1: 0 and 1, line 2: 2 and 3; bits of halves
using Quantized = std::array<std::array<int, 3>, 4>;

struct Result {
    float error = std::numeric_limits<float>::max();
    int mode = -1, partition = 0;
    Quantized ends{};
    std::array<uint8_t, 16> indices{};
};

int quantize(float halfBits, int bits) {
    // the decoder ends with x 31/64, and puts a value in the middle of its step
    const float wide = std::clamp(halfBits * (64.0f / 31.0f), 0.0f, 65535.0f);
    return std::min(static_cast<int>(wide) >> (16 - bits), (1 << bits) - 1);
}
int unquantize(int v, int bits) {
    if (bits >= 15) return v;
    if (v == 0) return 0;
    if (v == (1 << bits) - 1) return 0xFFFF;
    return ((v << 16) + 0x8000) >> bits;
}

struct Block {
    Color texels[16];

    // The line on which the texels of `mask` vary most. Returns what is left of their variance beside it.
    float line(uint32_t mask, Color& from, Color& to) const {
        Color mean{};
        int n = 0;
        for (int i = 0; i < 16; ++i)
            if (mask >> i & 1) {
                for (size_t c = 0; c < 3; ++c) mean[c] += texels[i][c];
                ++n;
            }
        for (float& c : mean) c /= static_cast<float>(n);
        float xx = 0, xy = 0, xz = 0, yy = 0, yz = 0, zz = 0;
        for (int i = 0; i < 16; ++i)
            if (mask >> i & 1) {
                const float x = texels[i][0] - mean[0], y = texels[i][1] - mean[1], z = texels[i][2] - mean[2];
                xx += x * x, xy += x * y, xz += x * z, yy += y * y, yz += y * z, zz += z * z;
            }
        // the longest axis of their spread: power iteration from the channel that varies most
        Color axis = xx >= yy && xx >= zz ? Color{xx, xy, xz} : yy >= zz ? Color{xy, yy, yz} : Color{xz, yz, zz};
        float along = 0.0f;
        for (int step = 0; step < 6; ++step) {
            const float length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
            if (length < 1e-6f) {  // one color
                from = to = mean;
                return 0.0f;
            }
            for (float& c : axis) c /= length;
            const Color next{xx * axis[0] + xy * axis[1] + xz * axis[2], xy * axis[0] + yy * axis[1] + yz * axis[2],
                             xz * axis[0] + yz * axis[1] + zz * axis[2]};
            along = next[0] * axis[0] + next[1] * axis[1] + next[2] * axis[2];
            if (step < 5) axis = next;
        }
        float lowest = 0.0f, highest = 0.0f;
        for (int i = 0; i < 16; ++i)
            if (mask >> i & 1) {
                const float t = (texels[i][0] - mean[0]) * axis[0] + (texels[i][1] - mean[1]) * axis[1] + (texels[i][2] - mean[2]) * axis[2];
                lowest = std::min(lowest, t);
                highest = std::max(highest, t);
            }
        for (size_t c = 0; c < 3; ++c) {
            from[c] = std::clamp(mean[c] + axis[c] * lowest, 0.0f, 31743.0f);
            to[c] = std::clamp(mean[c] + axis[c] * highest, 0.0f, 31743.0f);
        }
        return std::max(xx + yy + zz - along, 0.0f);
    }

    // The nearest place on its line for every texel, and the error they leave.
    float assign(const Quantized& ends, int bits, uint32_t second, int places, const int* weights, std::array<uint8_t, 16>& indices) const {
        float palette[2][16][3];
        const int lines = second ? 2 : 1;
        for (int l = 0; l < lines; ++l)
            for (size_t c = 0; c < 3; ++c) {
                const int a = unquantize(ends[static_cast<size_t>(l) * 2][c], bits), b = unquantize(ends[static_cast<size_t>(l) * 2 + 1][c], bits);
                for (int k = 0; k < places; ++k)
                    palette[l][k][c] = static_cast<float>((((a * (64 - weights[k]) + b * weights[k] + 32) >> 6) * 31) >> 6);
            }
        float total = 0.0f;
        for (size_t i = 0; i < 16; ++i) {
            const auto& line = palette[second >> i & 1];
            // where the texel falls on the line, then the places around it
            float dot = 0.0f, length = 0.0f;
            for (size_t c = 0; c < 3; ++c) {
                const float d = line[places - 1][c] - line[0][c];
                dot += (texels[i][c] - line[0][c]) * d;
                length += d * d;
            }
            const int near = length > 0.0f ? std::clamp(static_cast<int>(dot / length * static_cast<float>(places - 1) + 0.5f), 0, places - 1) : 0;
            float best = std::numeric_limits<float>::max();
            for (int k = std::max(near - 1, 0); k <= std::min(near + 1, places - 1); ++k) {
                float e = 0.0f;
                for (size_t c = 0; c < 3; ++c) {
                    const float d = texels[i][c] - line[k][c];
                    e += d * d;
                }
                if (e < best) {
                    best = e;
                    indices[i] = static_cast<uint8_t>(k);
                }
            }
            total += best;
        }
        return total;
    }

    // The ends that leave the least error with these indices.
    void refit(const std::array<uint8_t, 16>& indices, uint32_t second, const int* weights, Ends& ends) const {
        for (uint32_t l = 0; l < (second ? 2u : 1u); ++l) {
            float aa = 0, ab = 0, bb = 0;
            Color ax{}, bx{};
            for (size_t i = 0; i < 16; ++i) {
                if ((second >> i & 1) != l) continue;
                const float b = static_cast<float>(weights[indices[i]]) / 64.0f, a = 1.0f - b;
                aa += a * a, ab += a * b, bb += b * b;
                for (size_t c = 0; c < 3; ++c) ax[c] += a * texels[i][c], bx[c] += b * texels[i][c];
            }
            const float det = aa * bb - ab * ab;
            if (det < 1e-3f) continue;  // all in one place
            for (size_t c = 0; c < 3; ++c) {
                ends[l * 2][c] = std::clamp((ax[c] * bb - bx[c] * ab) / det, 0.0f, 31743.0f);
                ends[l * 2 + 1][c] = std::clamp((bx[c] * aa - ax[c] * ab) / det, 0.0f, 31743.0f);
            }
        }
    }

    // Tries a mode with these ends. False when its bits cannot hold them.
    bool tryMode(int m, const Ends& ends, int partition, Result& best) const {
        const ModeText& mode = kModeTexts[m];
        const bool two = m < kTwoLineModes;
        const uint32_t second = two ? kPartitions[partition] : 0u;
        const int places = two ? 8 : 16;
        const int* weights = two ? kWeights3 : kWeights4;
        Quantized q{};
        for (size_t e = 0; e < (two ? 4u : 2u); ++e)
            for (size_t c = 0; c < 3; ++c) q[e][c] = quantize(ends[e][c], mode.endBits);
        std::array<uint8_t, 16> indices{};
        const float error = assign(q, mode.endBits, second, places, weights, indices);
        // the highest bit of one index per line is not stored: it must be 0, else the line is turned round
        for (uint32_t l = 0; l < (two ? 2u : 1u); ++l) {
            const size_t anchor = l == 0 ? 0 : kAnchors[partition];
            if (indices[anchor] < places / 2) continue;
            std::swap(q[l * 2], q[l * 2 + 1]);
            for (size_t i = 0; i < 16; ++i)
                if ((second >> i & 1) == l) indices[i] = static_cast<uint8_t>(places - 1 - indices[i]);
        }
        if (mode.delta)  // the other ends are stored as their distance from the first
            for (size_t e = 1; e < (two ? 4u : 2u); ++e)
                for (size_t c = 0; c < 3; ++c) {
                    const int d = q[e][c] - q[0][c], reach = 1 << (mode.deltaBits[c] - 1);
                    if (d < -reach || d >= reach) return false;
                }
        if (error < best.error) best = {error, m, partition, q, indices};
        return true;
    }

    void tryLines(const Ends& start, int partition, bool two, bool thorough, Result& best) const {
        int fits = 0;
        const int* order = two ? kTwoLineOrder : kOneLineOrder;
        const int count = two ? 10 : 4;
        for (int i = 0; i < count && fits < (thorough ? 3 : 2); ++i) fits += tryMode(order[i], start, partition, best);
        if (best.partition != partition || best.mode < 0 || (best.mode < kTwoLineModes) != two) return;  // not the best block so far: not worth a refit
        for (int step = 0; step < (thorough ? 3 : 1); ++step) {
            const float before = best.error;
            Ends ends = start;
            refit(best.indices, two ? kPartitions[partition] : 0u, two ? kWeights3 : kWeights4, ends);
            fits = 0;
            for (int i = 0; i < count && fits < (thorough ? 3 : 2); ++i) fits += tryMode(order[i], ends, partition, best);
            if (best.error >= before) break;
        }
    }
};

void store(const Result& r, uint8_t (&block)[16]) {
    const ModeText& mode = kModeTexts[r.mode];
    uint64_t words[2] = {};
    int at = 0;
    auto put = [&](uint32_t value, int bits) {
        for (int i = 0; i < bits; ++i, ++at) words[at >> 6] |= static_cast<uint64_t>(value >> i & 1) << (at & 63);
    };
    put(mode.number, mode.numberBits);
    const Mode& layout = modes()[static_cast<size_t>(r.mode)];
    for (int i = 0; i < layout.count; ++i) {
        const Field f = layout.fields[static_cast<size_t>(i)];
        uint32_t value = static_cast<uint32_t>(r.partition);
        if (f.end < 4) value = static_cast<uint32_t>(r.ends[f.end][f.channel] - (mode.delta && f.end > 0 ? r.ends[0][f.channel] : 0));
        put(value >> f.bit & 1, 1);
    }
    const bool two = r.mode < kTwoLineModes;
    for (size_t i = 0; i < 16; ++i) {
        const bool anchor = i == 0 || (two && i == kAnchors[r.partition]);
        put(r.indices[i], (two ? 3 : 4) - (anchor ? 1 : 0));
    }
    for (int i = 0; i < 16; ++i) block[i] = static_cast<uint8_t>(words[i >> 3] >> ((i & 7) * 8));
}

}  // namespace

void encodeBc6h(const uint16_t (&texels)[16][3], uint8_t (&block)[16], TextureQuality quality) {
    const bool thorough = quality == TextureQuality::High;
    Block b;
    for (size_t i = 0; i < 16; ++i)
        for (size_t c = 0; c < 3; ++c) b.texels[i][c] = static_cast<float>(std::min<uint16_t>(texels[i][c], 0x7BFF));
    Result best;
    Ends ends{};
    b.line(0xFFFF, ends[0], ends[1]);
    b.tryLines(ends, 0, false, thorough, best);
    // an error of 3 steps per channel is about 0.3 % of the value: nobody sees less
    constexpr float kEnough = 16.0f * 3.0f * 9.0f;
    if (best.error > kEnough) {
        std::array<std::pair<float, int>, 32> ranked;
        std::array<Ends, 32> lines;
        for (int p = 0; p < 32; ++p) {
            Ends& e = lines[static_cast<size_t>(p)];
            const uint32_t second = kPartitions[p];
            ranked[static_cast<size_t>(p)] = {b.line(~second & 0xFFFF, e[0], e[1]) + b.line(second, e[2], e[3]), p};
        }
        const int tries = thorough ? 12 : 3;
        std::partial_sort(ranked.begin(), ranked.begin() + tries, ranked.end());
        for (int i = 0; i < tries; ++i) {
            const auto [left, p] = ranked[static_cast<size_t>(i)];
            if (left >= best.error) break;  // even without rounding worse than what there is
            b.tryLines(lines[static_cast<size_t>(p)], p, true, thorough, best);
        }
    }
    store(best, block);
}

}  // namespace me
