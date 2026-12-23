#pragma once
// Signed packages: a publisher signs every file of a package with an Ed25519 key, and the engine
// checks the signature before it loads the package's native libraries (PackageCatalog).
//
// The signature is <package>/signature.json, written by `me-package sign`:
//
//   { "schema": 1, "id": "com.example.inventory", "version": "1.2.0",
//     "key": "ed25519:<64 hex digits: the public key>",
//     "files": { "package.json": "<sha256>", "Plugins/windows-x64/com.example.inventory.dll": "<sha256>", ... },
//     "signature": "<128 hex digits>" }
//
// The signed message is plain text (so other tools, e.g. the registry's Python check, can
// rebuild it): "multi-engine package signature 1\nid <id>\nversion <version>\n" followed by one
// "<sha256> <path>\n" line per file, paths relative with '/', sorted by their UTF-8 bytes.
//
// A package is valid when the signature matches the key, every listed file has its hash, and
// every file in the folder is listed - except signature.json itself, the .meta files the editor
// writes next to assets and what belongs to the package's repository (packageRepositoryFile). The registry lists each publisher's public key
// (me/packages/PackageRegistry.h); a package installed from it remembers the key in the project
// (PackageRef::publicKey), so an update signed with another key is refused.
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace me {

inline constexpr const char* kPackageSignatureFile = "signature.json";

// An Ed25519 key pair. The secret part is the 32-byte seed (kept by the publisher, e.g. in a
// CI secret, as 64 hex digits); the public part goes into the registry.
struct PackageSigningKey {
    std::array<uint8_t, 32> seed{};
    std::array<uint8_t, 32> publicKey{};
};

bool generatePackageSigningKey(PackageSigningKey& out, std::string* error = nullptr);
bool packageSigningKeyFromHex(std::string_view seedHex, PackageSigningKey& out);
std::string packageSigningKeyHex(const PackageSigningKey& key);  // the seed, 64 hex digits

// "ed25519:<hex>" <-> 32 bytes
std::string packagePublicKeyText(const std::array<uint8_t, 32>& key);
bool parsePackagePublicKey(std::string_view text, std::array<uint8_t, 32>& out);

// The text that is signed (see above). `files`: relative path -> lowercase sha256 hex.
std::string packageSignatureMessage(std::string_view id, std::string_view version, const std::map<std::string, std::string>& files);

// Belongs to the repository a package is developed in, not to the package: .git/, .github/, .gitignore,
// .gitattributes and *.key (signing keys). Never signed and never packed: a .gitignore that names signature.json would
// also keep the signature out of the repository of a game that installs the package. `path`: relative, with '/'.
bool packageRepositoryFile(std::string_view path);

// Files of a package that a signature covers (relative paths with '/'), sorted.
std::map<std::string, std::filesystem::path> packageSignedFiles(const std::filesystem::path& folder);

// Writes <folder>/signature.json for the package.json's id and version.
bool signPackage(const std::filesystem::path& folder, const PackageSigningKey& key, std::string* error = nullptr);

enum class PackageSignatureStatus : uint8_t {
    Unsigned,  // no signature.json
    Valid,
    Invalid,   // a file changed, was added or removed, a bad signature, or another key than expected
};

struct PackageSignatureCheck {
    PackageSignatureStatus status = PackageSignatureStatus::Unsigned;
    std::string publicKey;  // "ed25519:..." of signature.json (also when invalid)
    std::string error;      // why it is invalid
};

// Checks <folder>/signature.json. `expectedKey` ("ed25519:...", empty: any key) is the key the
// registry or the project trusts for this package.
PackageSignatureCheck verifyPackageSignature(const std::filesystem::path& folder, std::string_view expectedKey = {});

const char* packageSignatureStatusName(PackageSignatureStatus status);

}  // namespace me
