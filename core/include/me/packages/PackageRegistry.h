#pragma once
// The package registry: one JSON file (index.json) listing packages that live in their own
// repositories. The engine's public registry is a GitHub repository: a package is added by a
// pull request to index.json, its files are archives in the Releases of the package's own
// repository, and its manual is the package's Documentation~ folder (or a page it names).
// See docs/design/package-registry.md.
//
//   { "schema": 1, "name": "Multi Engine packages",
//     "packages": [ {
//         "id": "com.example.inventory", "displayName": "Inventory", "description": "...",
//         "author": "...", "category": "Gameplay", "license": "MIT", "keywords": ["items"],
//         "repository": "https://github.com/example/me-inventory",
//         "documentation": "https://github.com/example/me-inventory/tree/main/Documentation~/en",
//         "publicKey": "ed25519:<hex>",        // the publisher's signing key (PackageSigning.h)
//         "versions": [ {
//             "version": "1.2.0", "engine": "^0.5.0",   // engine versions it works with
//             "url": "https://github.com/example/me-inventory/releases/download/v1.2.0/com.example.inventory-1.2.0.tar.gz",
//             "sha256": "<hex>" } ] } ],
//     "revokedKeys": [ { "key": "ed25519:<hex>", "date": "2026-12-23", "reason": "The secret key leaked." } ] }
//
// "revokedKeys" (optional) lists signing keys that are not trusted any more: packages signed with one are not installed,
// and those installed already load no native libraries (RevokedPackageKey).
//
// Older indexes (engine 0.5) listed a git repository instead: {"id", "name", "version", "git", "tag"};
// they are read as a package with one version installed by `git clone`.
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/packages/PackageSigning.h"

namespace me {

// The registry the Package Manager and the hub use when a project names none.
inline constexpr const char* kDefaultPackageRegistry = "https://raw.githubusercontent.com/kaybenot/multi-engine-packages/main/index.json";

// The tar that packs and unpacks package archives, for a command line. On Windows the system's own: a GNU tar earlier in PATH
// (Git Bash) takes D:\path for a file on a computer named D.
std::string tarCommand();

struct RegistryVersion {
    std::string version;
    std::string engine;  // version range of the engine ("^0.5.0", ">=0.5.0"; a bare version means "or newer"); empty: any
    std::string url;     // .tar.gz archive with the package folder (package.json at its root or in one top folder)
    std::string sha256;  // of the archive, lowercase hex
    std::string git;     // instead of url: a git repository and a tag (older indexes)
    std::string tag;
};

struct RegistryPackage {
    std::string id;
    std::string displayName;
    std::string description;
    std::string author;
    std::string category;
    std::string license;
    std::string repository;
    std::string documentation;
    std::string publicKey;  // "ed25519:..."; empty: the registry does not require signed releases of it
    std::vector<std::string> keywords;
    std::vector<RegistryVersion> versions;  // newest first after parsing

    // The newest version that works with this engine (nullptr: none).
    const RegistryVersion* newestFor(std::string_view engineVersion) const;
    const RegistryVersion* find(std::string_view version) const;
};

struct PackageRegistryIndex {
    int schema = 1;
    std::string name;
    std::vector<RegistryPackage> packages;
    RevokedPackageKeys revokedKeys;

    // Reads an index; entries it cannot use are skipped and reported in `warnings`.
    static bool parse(const nlohmann::json& j, PackageRegistryIndex& out, std::string* error = nullptr,
                      std::vector<std::string>* warnings = nullptr);
    const RegistryPackage* find(std::string_view id) const;
};

// Problems that keep an index from being accepted (the registry's checks on pull requests use
// the same rules): ids, duplicates, versions, https URLs, hashes, keys and revoked keys.
std::vector<std::string> validatePackageRegistry(const nlohmann::json& j);

// A package id: lowercase letters, digits, '-', '_' and dots between parts ("com.example.inventory").
bool isValidPackageId(std::string_view id);

}  // namespace me
