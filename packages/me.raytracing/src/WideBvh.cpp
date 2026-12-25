#include "me/raytracing/WideBvh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace me::raytracing {

void Bounds::add(Vec3 p) {
    min = {std::min(min.x, p.x), std::min(min.y, p.y), std::min(min.z, p.z)};
    max = {std::max(max.x, p.x), std::max(max.y, p.y), std::max(max.z, p.z)};
}

void Bounds::add(const Bounds& b) {
    if (b.empty()) return;
    add(b.min);
    add(b.max);
}

float Bounds::area() const {
    if (empty()) return 0.0f;
    const Vec3 d = max - min;
    return d.x * d.y + d.y * d.z + d.z * d.x;
}

namespace {

float axisOf(Vec3 v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }
Vec3 middle(const Bounds& b) { return b.min * 0.5f + b.max * 0.5f; }  // (no overflow of the sum)

// A node of the binary tree the wide one is made from.
struct BinaryNode {
    Bounds bounds;
    uint32_t left = 0;              // its right sibling is left + 1; 0: a leaf
    uint32_t first = 0, count = 0;  // the items under it
};

constexpr int kBins = 16;
constexpr float kNodeCost = 1.0f, kItemCost = 0.5f;  // what a ray pays for a node against an item

struct Builder {
    std::span<const Bounds> items;
    std::vector<uint32_t>& order;
    uint32_t maxLeaf;
    bool balanced;  // halves by count instead of by cost: a depth that is known, for scenes the heuristic makes too deep
    std::vector<BinaryNode> nodes{};

    // Where to cut `node`'s items: the first of the right half, or 0 to leave them together.
    uint32_t split(const BinaryNode& node) {
        const uint32_t end = node.first + node.count;
        Bounds centers;
        for (uint32_t i = node.first; i < end; ++i) centers.add(middle(items[order[i]]));
        const Vec3 size = centers.max - centers.min;

        if (!balanced) {
            float best = 1e38f;
            int bestAxis = -1, bestBin = 0;
            for (int axis = 0; axis < 3; ++axis) {
                const float extent = axisOf(size, axis), low = axisOf(centers.min, axis);
                if (!(extent > 0.0f)) continue;
                Bounds bins[kBins];
                uint32_t counts[kBins] = {};
                for (uint32_t i = node.first; i < end; ++i) {
                    const int b = binOf(axisOf(middle(items[order[i]]), axis), low, extent);
                    bins[b].add(items[order[i]]);
                    ++counts[b];
                }
                float right[kBins] = {};
                Bounds sum;
                uint32_t n = 0;
                for (int b = kBins - 1; b > 0; --b) {
                    sum.add(bins[b]);
                    n += counts[b];
                    right[b] = sum.area() * static_cast<float>(n);
                }
                sum = {};
                n = 0;
                for (int b = 1; b < kBins; ++b) {
                    sum.add(bins[b - 1]);
                    n += counts[b - 1];
                    const float cost = sum.area() * static_cast<float>(n) + right[b];
                    if (n > 0 && n < node.count && cost < best) {
                        best = cost;
                        bestAxis = axis;
                        bestBin = b;
                    }
                }
            }
            const float area = node.bounds.area();
            if (node.count <= maxLeaf && (bestAxis < 0 || kNodeCost * area + kItemCost * best >= kItemCost * area * static_cast<float>(node.count))) return 0;
            if (bestAxis >= 0) {
                const float extent = axisOf(size, bestAxis), low = axisOf(centers.min, bestAxis);
                const auto at = std::partition(order.begin() + node.first, order.begin() + end,
                                               [&](uint32_t i) { return binOf(axisOf(middle(items[i]), bestAxis), low, extent) < bestBin; });
                return static_cast<uint32_t>(at - order.begin());
            }
        }
        if (node.count <= maxLeaf) return 0;
        // equal halves along the longest side (also items that all have one center)
        const int axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
        const uint32_t half = node.first + node.count / 2;
        std::nth_element(order.begin() + node.first, order.begin() + half, order.begin() + end, [&](uint32_t a, uint32_t b) {
            const float ca = axisOf(middle(items[a]), axis), cb = axisOf(middle(items[b]), axis);
            return ca != cb ? ca < cb : a < b;
        });
        return half;
    }

    static int binOf(float v, float low, float extent) { return std::clamp(static_cast<int>((v - low) / extent * kBins), 0, kBins - 1); }

    void run() {
        BinaryNode root;
        root.count = static_cast<uint32_t>(items.size());
        for (const Bounds& b : items) root.bounds.add(b);
        nodes.reserve(items.size() * 2);
        nodes.push_back(root);
        for (size_t at = 0; at < nodes.size(); ++at) {  // (children are appended: the walk reaches them later)
            if (nodes[at].count < 2) continue;
            const BinaryNode node = nodes[at];
            const uint32_t cut = split(node);
            if (cut == 0) continue;
            BinaryNode halves[2];
            halves[0].first = node.first;
            halves[0].count = cut - node.first;
            halves[1].first = cut;
            halves[1].count = node.first + node.count - cut;
            for (BinaryNode& h : halves)
                for (uint32_t i = 0; i < h.count; ++i) h.bounds.add(items[order[h.first + i]]);
            nodes[at].left = static_cast<uint32_t>(nodes.size());
            nodes.push_back(halves[0]);
            nodes.push_back(halves[1]);
        }
    }
};

// The power of two whose 255 steps cover `extent`, and no finer than the numbers around `magnitude` can tell apart.
int stepExponent(float extent, float magnitude) {
    int e = -100;
    if (extent > 0.0f) e = std::max(e, static_cast<int>(std::ceil(std::log2(static_cast<double>(extent) / 254.0))));
    if (magnitude > 0.0f) e = std::max(e, static_cast<int>(std::ceil(std::log2(static_cast<double>(magnitude)))) - 23);
    return std::clamp(e, -126, 120);
}

void setByte(std::array<uint32_t, 20>& words, uint32_t word, uint32_t byte, uint32_t value) {
    words[word + byte / 4] |= (value & 0xFFu) << (8 * (byte % 4));
}

WideBvh collapse(const std::vector<BinaryNode>& binary, const std::vector<uint32_t>& order, bool balanced) {
    WideBvh out;
    out.bounds = binary[0].bounds;
    out.order.reserve(order.size());
    struct Open {
        uint32_t binary, wide, depth;
    };
    std::vector<Open> open{{0, 0, 1}};
    out.nodes.emplace_back();
    for (size_t at = 0; at < open.size(); ++at) {
        const Open now = open[at];
        out.depth = std::max(out.depth, now.depth);
        const BinaryNode& root = binary[now.binary];

        // up to eight children: the biggest one is replaced by its two until there are enough
        uint32_t children[8];
        uint32_t count = 0;
        if (root.left) {
            children[count++] = root.left;
            children[count++] = root.left + 1;
        } else if (root.count) {
            children[count++] = now.binary;  // everything fits into one leaf
        }
        while (count >= 2 && count < 8) {
            int widest = -1;
            float most = -1.0f;
            for (uint32_t c = 0; c < count; ++c) {
                const BinaryNode& n = binary[children[c]];
                const float value = balanced ? static_cast<float>(n.count) : n.bounds.area();
                if (n.left && value > most) {
                    most = value;
                    widest = static_cast<int>(c);
                }
            }
            if (widest < 0) break;
            const uint32_t left = binary[children[widest]].left;
            children[widest] = left;
            children[count++] = left + 1;
        }

        // slots: a child goes where a ray of the opposite direction finds it first. Bit 0, 1, 2 of a slot: on the
        // positive side along x, y, z. The walk takes the slots in an order made from the ray's signs alone.
        int childOf[8];
        std::fill(std::begin(childOf), std::end(childOf), -1);
        bool placed[8] = {};
        const Vec3 center = middle(root.bounds);
        for (uint32_t k = 0; k < count; ++k) {
            float best = -1e38f;
            int bestChild = -1, bestSlot = -1;
            for (uint32_t c = 0; c < count; ++c) {
                if (placed[c]) continue;
                const Vec3 d = middle(binary[children[c]].bounds) - center;
                for (int s = 0; s < 8; ++s) {
                    if (childOf[s] >= 0) continue;
                    const float v = ((s & 1) ? d.x : -d.x) + ((s & 2) ? d.y : -d.y) + ((s & 4) ? d.z : -d.z);
                    if (v > best || bestChild < 0) {
                        best = v;
                        bestChild = static_cast<int>(c);
                        bestSlot = s;
                    }
                }
            }
            placed[bestChild] = true;
            childOf[bestSlot] = bestChild;
        }

        std::array<uint32_t, 20> w{};
        const Bounds& box = root.bounds;
        const bool any = !box.empty();
        int exponent[3] = {};
        float origin[3] = {};
        for (int axis = 0; axis < 3 && any; ++axis) {
            const float low = axisOf(box.min, axis), high = axisOf(box.max, axis);
            exponent[axis] = stepExponent(high - low, std::max(std::fabs(low), std::fabs(high)));
            origin[axis] = std::nextafter(low, -1e38f);
        }
        for (int axis = 0; axis < 3; ++axis) {
            std::memcpy(&w[axis], &origin[axis], 4);
            w[3] |= (static_cast<uint32_t>(exponent[axis]) & 0xFFu) << (8 * axis);
        }
        w[4] = static_cast<uint32_t>(out.nodes.size());
        w[5] = static_cast<uint32_t>(out.order.size());
        uint32_t items = 0;
        for (int s = 0; s < 8; ++s) {
            if (childOf[s] < 0) continue;
            const uint32_t child = children[childOf[s]];
            const BinaryNode& n = binary[child];
            for (int axis = 0; axis < 3; ++axis) {
                const double step = std::ldexp(1.0, exponent[axis]);
                const double low = (static_cast<double>(axisOf(n.bounds.min, axis)) - origin[axis]) / step;
                const double high = (static_cast<double>(axisOf(n.bounds.max, axis)) - origin[axis]) / step;
                const auto a = static_cast<uint32_t>(std::clamp(std::floor(low), 0.0, 254.0));
                const auto b = static_cast<uint32_t>(std::clamp(std::ceil(high), static_cast<double>(a) + 1.0, 255.0));
                setByte(w, 8 + 2 * axis, s, a);
                setByte(w, 14 + 2 * axis, s, b);
            }
            if (n.left) {
                w[3] |= 1u << (24 + s);
                setByte(w, 6, s, (1u << 5) | (24u + s));
                open.push_back({child, static_cast<uint32_t>(out.nodes.size()), now.depth + 1});
                out.nodes.emplace_back();
            } else {
                setByte(w, 6, s, (((1u << n.count) - 1u) << 5) | items);
                for (uint32_t i = 0; i < n.count; ++i) out.order.push_back(order[n.first + i]);
                items += n.count;
            }
        }
        out.nodes[now.wide].words = w;
    }
    return out;
}

}  // namespace

WideBvh buildWideBvh(std::span<const Bounds> items, uint32_t maxLeaf) {
    std::vector<uint32_t> order;
    for (const bool balanced : {false, true}) {
        order.resize(items.size());
        std::iota(order.begin(), order.end(), 0u);
        Builder b{items, order, std::clamp(maxLeaf, 1u, 3u), balanced};
        b.run();
        WideBvh out = collapse(b.nodes, order, balanced);
        // a walk's stack holds the scene's tree and one mesh's: neither may take more than half of it
        if (out.depth <= kMaxDepth / 2 || balanced) return out;
    }
    return {};
}

}  // namespace me::raytracing
