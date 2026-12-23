#include "me/packages/PackageSigning.h"

#include <algorithm>
#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Sha256.h"

extern "C" {
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__linux__)
#include <sys/random.h>
#include <cerrno>
#elif defined(__EMSCRIPTEN__)
#include <unistd.h>  // getentropy: the browser's crypto.getRandomValues
#include <algorithm>
#else
#include <cstdlib>
#endif

namespace me {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::string_view kKeyPrefix = "ed25519:";

bool secureRandom(uint8_t* out, size_t size) {
#if defined(_WIN32)
    return BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__linux__)
    size_t done = 0;
    while (done < size) {
        const ssize_t n = getrandom(out + done, size - done, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
#elif defined(__EMSCRIPTEN__)
    for (size_t done = 0; done < size; done += 256)  // at most 256 bytes a call
        if (getentropy(out + done, std::min<size_t>(256, size - done)) != 0) return false;
    return true;
#else
    arc4random_buf(out, size);
    return true;
#endif
}

std::string toHex(const uint8_t* bytes, size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[bytes[i] >> 4]);
        out.push_back(digits[bytes[i] & 15]);
    }
    return out;
}

bool fromHex(std::string_view text, uint8_t* out, size_t size) {
    if (text.size() != size * 2) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < size; ++i) {
        const int hi = nibble(text[i * 2]), lo = nibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    return true;
}

// Ed25519 wants the 64-byte secret key (seed + public key); it is rebuilt from the seed when needed.
void expandKey(const std::array<uint8_t, 32>& seed, uint8_t secret[64], uint8_t publicKey[32]) {
    uint8_t copy[32];
    std::copy(seed.begin(), seed.end(), copy);
    crypto_ed25519_key_pair(secret, publicKey, copy);  // wipes `copy`
}

bool ignoredFile(const std::string& rel) {
    if (rel == kPackageSignatureFile) return true;
    if (packageRepositoryFile(rel)) return true;
    if (rel.ends_with(".meta")) return true;  // written by the editor's asset database
    const size_t slash = rel.find_last_of('/');
    const std::string name = slash == std::string::npos ? rel : rel.substr(slash + 1);
    return name == ".DS_Store" || name == "Thumbs.db";
}

std::string relativeName(const fs::path& file, const fs::path& folder) {
    const std::u8string s = file.lexically_relative(folder).generic_u8string();
    return std::string(s.begin(), s.end());
}

}  // namespace

bool packageRepositoryFile(std::string_view path) {
    for (const std::string_view folder : {".git", ".github"})
        if (path == folder || (path.starts_with(folder) && path[folder.size()] == '/')) return true;
    return path == ".gitignore" || path == ".gitattributes" || path.ends_with(".key");
}

bool generatePackageSigningKey(PackageSigningKey& out, std::string* error) {
    if (!secureRandom(out.seed.data(), out.seed.size())) {
        if (error) *error = "no secure random numbers on this system";
        return false;
    }
    uint8_t secret[64];
    expandKey(out.seed, secret, out.publicKey.data());
    crypto_wipe(secret, sizeof(secret));
    return true;
}

bool packageSigningKeyFromHex(std::string_view seedHex, PackageSigningKey& out) {
    while (!seedHex.empty() && (seedHex.back() == '\n' || seedHex.back() == '\r' || seedHex.back() == ' ')) seedHex.remove_suffix(1);
    while (!seedHex.empty() && seedHex.front() == ' ') seedHex.remove_prefix(1);
    if (!fromHex(seedHex, out.seed.data(), out.seed.size())) return false;
    uint8_t secret[64];
    expandKey(out.seed, secret, out.publicKey.data());
    crypto_wipe(secret, sizeof(secret));
    return true;
}

std::string packageSigningKeyHex(const PackageSigningKey& key) { return toHex(key.seed.data(), key.seed.size()); }

std::string packagePublicKeyText(const std::array<uint8_t, 32>& key) { return std::string(kKeyPrefix) + toHex(key.data(), key.size()); }

bool parsePackagePublicKey(std::string_view text, std::array<uint8_t, 32>& out) {
    if (!text.starts_with(kKeyPrefix)) return false;
    return fromHex(text.substr(kKeyPrefix.size()), out.data(), out.size());
}

RevokedPackageKeys parseRevokedPackageKeys(const json& list, std::vector<std::string>* warnings) {
    RevokedPackageKeys keys;
    if (!list.is_array()) {
        if (warnings) warnings->push_back("\"revokedKeys\" is not a list: no key is revoked");
        return keys;
    }
    auto text = [](const json& entry, const char* name) {
        auto it = entry.find(name);
        return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    for (const json& entry : list) {
        std::array<uint8_t, 32> key{};
        if (!entry.is_object() || !parsePackagePublicKey(text(entry, "key"), key)) {
            if (warnings) warnings->push_back("skipped a revoked key that is not \"ed25519:<64 hex digits>\"");
            continue;
        }
        keys.push_back({packagePublicKeyText(key), text(entry, "date"), text(entry, "reason")});
    }
    return keys;
}

json revokedPackageKeysJson(const RevokedPackageKeys& keys) {
    json list = json::array();
    for (const RevokedPackageKey& k : keys) list.push_back({{"key", k.key}, {"date", k.date}, {"reason", k.reason}});
    return list;
}

const RevokedPackageKey* findRevokedPackageKey(const RevokedPackageKeys& revoked, std::string_view publicKey) {
    std::array<uint8_t, 32> key{};
    if (revoked.empty() || !parsePackagePublicKey(publicKey, key)) return nullptr;
    const std::string text = packagePublicKeyText(key);  // compared as bytes: "AB" and "ab" are the same key
    for (const RevokedPackageKey& k : revoked)
        if (k.key == text) return &k;
    return nullptr;
}

std::string revokedPackageKeyText(const RevokedPackageKey& key) {
    std::string text = key.key.substr(0, kKeyPrefix.size() + 12) + "... was revoked";
    if (!key.date.empty()) text += " on " + key.date;
    if (!key.reason.empty()) text += ": " + key.reason;
    if (text.ends_with('.')) text.pop_back();  // it stands inside other sentences
    return text;
}

std::string packageSignatureKey(const fs::path& folder) {
    std::ifstream in(folder / kPackageSignatureFile, std::ios::binary);
    const json j = in ? json::parse(in, nullptr, false) : json();
    if (!j.is_object()) return {};
    auto it = j.find("key");
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string packageSignatureMessage(std::string_view id, std::string_view version, const std::map<std::string, std::string>& files) {
    std::string text = "multi-engine package signature 1\n";
    text += "id " + std::string(id) + "\n";
    text += "version " + std::string(version) + "\n";
    for (const auto& [path, hash] : files) text += hash + " " + path + "\n";  // std::map: sorted by bytes
    return text;
}

std::map<std::string, fs::path> packageSignedFiles(const fs::path& folder) {
    std::map<std::string, fs::path> files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string rel = relativeName(it->path(), folder);
        if (it->is_directory(ec)) {
            if (packageRepositoryFile(rel)) it.disable_recursion_pending();
            continue;
        }
        if (it->is_symlink(ec) || !it->is_regular_file(ec) || ignoredFile(rel)) continue;  // links: never followed
        files.emplace(rel, it->path());
    }
    return files;
}

bool signPackage(const fs::path& folder, const PackageSigningKey& key, std::string* error) {
    std::ifstream in(folder / "package.json", std::ios::binary);
    const json manifest = in ? json::parse(in, nullptr, false, true) : json();
    if (!manifest.is_object() || !manifest.contains("id")) {
        if (error) *error = "no package.json with an \"id\" in " + folder.string();
        return false;
    }
    const std::string id = manifest.value("id", ""), version = manifest.value("version", "0.0.0");
    std::map<std::string, std::string> hashes;
    for (const auto& [rel, file] : packageSignedFiles(folder)) {
        std::string hash = sha256File(file);
        if (hash.empty()) {
            if (error) *error = "cannot read " + file.string();
            return false;
        }
        hashes.emplace(rel, std::move(hash));
    }
    const std::string message = packageSignatureMessage(id, version, hashes);
    uint8_t secret[64], publicKey[32], signature[64];
    expandKey(key.seed, secret, publicKey);
    crypto_ed25519_sign(signature, secret, reinterpret_cast<const uint8_t*>(message.data()), message.size());
    crypto_wipe(secret, sizeof(secret));
    std::array<uint8_t, 32> pub;
    std::copy(std::begin(publicKey), std::end(publicKey), pub.begin());
    json j{{"schema", 1},
           {"id", id},
           {"version", version},
           {"key", packagePublicKeyText(pub)},
           {"files", hashes},
           {"signature", toHex(signature, sizeof(signature))}};
    std::ofstream out(folder / kPackageSignatureFile, std::ios::binary | std::ios::trunc);
    out << j.dump(2) << "\n";
    if (!out) {
        if (error) *error = "cannot write " + (folder / kPackageSignatureFile).string();
        return false;
    }
    return true;
}

PackageSignatureCheck verifyPackageSignature(const fs::path& folder, std::string_view expectedKey, const RevokedPackageKeys& revoked) {
    PackageSignatureCheck check;
    std::error_code ec;
    const fs::path file = folder / kPackageSignatureFile;
    if (!fs::exists(file, ec)) {
        check.status = PackageSignatureStatus::Unsigned;
        return check;
    }
    check.status = PackageSignatureStatus::Invalid;
    std::ifstream in(file, std::ios::binary);
    const json j = json::parse(in, nullptr, false);
    if (!j.is_object() || j.value("schema", 0) != 1 || !j.contains("files") || !j["files"].is_object()) {
        check.error = "signature.json is not a package signature (schema 1)";
        return check;
    }
    check.publicKey = j.value("key", "");
    std::array<uint8_t, 32> publicKey{};
    uint8_t signature[64];
    if (!parsePackagePublicKey(check.publicKey, publicKey)) {
        check.error = "signature.json has no valid \"key\"";
        return check;
    }
    if (const RevokedPackageKey* key = findRevokedPackageKey(revoked, check.publicKey)) {
        check.status = PackageSignatureStatus::Revoked;
        check.error = revokedPackageKeyText(*key);
        return check;
    }
    if (!fromHex(j.value("signature", ""), signature, sizeof(signature))) {
        check.error = "signature.json has no valid \"signature\"";
        return check;
    }
    if (!expectedKey.empty() && check.publicKey != expectedKey) {
        check.error = "signed with " + check.publicKey + ", but " + std::string(expectedKey) + " is trusted for this package";
        return check;
    }
    // id and version must be the package's own (a signature copied from another package fails)
    std::ifstream manifestIn(folder / "package.json", std::ios::binary);
    const json manifest = manifestIn ? json::parse(manifestIn, nullptr, false, true) : json();
    const std::string id = manifest.is_object() ? manifest.value("id", "") : "";
    const std::string version = manifest.is_object() ? manifest.value("version", "0.0.0") : "";
    if (id != j.value("id", "") || version != j.value("version", "")) {
        check.error = "signature.json is for " + j.value("id", "?") + " " + j.value("version", "?") + ", the package is " + id + " " + version;
        return check;
    }
    std::map<std::string, std::string> listed;
    for (const auto& [path, hash] : j["files"].items()) {
        if (!hash.is_string()) {
            check.error = "signature.json: bad hash of " + path;
            return check;
        }
        listed.emplace(path, hash.get<std::string>());
    }
    const std::string message = packageSignatureMessage(id, version, listed);
    if (crypto_ed25519_check(signature, publicKey.data(), reinterpret_cast<const uint8_t*>(message.data()), message.size()) != 0) {
        check.error = "the signature does not match (signature.json was changed)";
        return check;
    }
    const std::map<std::string, fs::path> present = packageSignedFiles(folder);
    for (const auto& [path, file] : present)
        if (!listed.count(path)) {
            check.error = "not signed: " + path;
            return check;
        }
    for (const auto& [path, hash] : listed) {
        auto it = present.find(path);
        fs::path signedFile = it != present.end() ? it->second : fs::path();
        if (it == present.end() && packageRepositoryFile(path)) signedFile = folder / fs::path(std::u8string(path.begin(), path.end()));  // engine 0.6 signed them too
        if (signedFile.empty() || !fs::is_regular_file(fs::symlink_status(signedFile, ec))) {
            check.error = "missing: " + path;
            return check;
        }
        if (sha256File(signedFile) != hash) {
            check.error = "changed: " + path;
            return check;
        }
    }
    check.status = PackageSignatureStatus::Valid;
    return check;
}

const char* packageSignatureStatusName(PackageSignatureStatus status) {
    switch (status) {
        case PackageSignatureStatus::Unsigned: return "unsigned";
        case PackageSignatureStatus::Valid: return "signed";
        case PackageSignatureStatus::Invalid: return "invalid signature";
        case PackageSignatureStatus::Revoked: return "revoked key";
    }
    return "?";
}

}  // namespace me
