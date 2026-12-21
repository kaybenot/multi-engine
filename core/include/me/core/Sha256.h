#pragma once
// SHA-256 (FIPS 180-4): checks downloaded package archives against the package registry and names
// every file of a signed package (me/packages/PackageSigning.h).
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>


namespace me {

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t size);
    void update(std::string_view s) { update(s.data(), s.size()); }
    std::string hexDigest();  // finishes; lowercase hex

private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t bufLen_ = 0;
    uint64_t total_ = 0;
};

// Lowercase hex digest of a file; empty when the file cannot be read.
std::string sha256File(const std::filesystem::path& file);

}  // namespace me
