#pragma once
#include <cstdint>
#include <string_view>

namespace me {

// FNV-1a. Used for RPC ids (hash of the message's full name, identical in C++ and C#)
// and for schema hashes that make sure client and server were built from the same code.
constexpr uint32_t fnv1a32(std::string_view s, uint32_t h = 2166136261u) {
    for (char c : s) {
        h ^= static_cast<uint8_t>(c);
        h *= 16777619u;
    }
    return h;
}

constexpr uint64_t fnv1a64(std::string_view s, uint64_t h = 14695981039346656037ull) {
    for (char c : s) {
        h ^= static_cast<uint8_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

constexpr uint64_t hashCombine(uint64_t h, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        h ^= (v >> (i * 8)) & 0xFF;
        h *= 1099511628211ull;
    }
    return h;
}

}  // namespace me
