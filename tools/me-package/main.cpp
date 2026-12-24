// me-package: the publisher's side of the package registry (docs/design/package-registry.md).
//
//   me-package keygen <secret key file>            a new Ed25519 key; prints the public key for the registry
//   me-package sign <package folder> [<key file>]  writes signature.json (key: the file, or the environment
//                                                  variable ME_PACKAGE_SIGNING_KEY with the 64 hex digits)
//   me-package verify <package folder> [<public key>] [--index <index.json>]
//                                                  with a registry's index: a key it revoked is refused
//   me-package pack <package folder> [<output folder>] [--url <release download URL>] [--engine <range>]
//                                                  a .tar.gz of the package and its entry for the registry's index.json,
//                                                  without the repository's own files (.git, .github, .gitignore, *.key, ...)
//   me-package check-index <index.json>            the registry's rules (the same as its pull request check)
//   me-package hash <file>                         SHA-256
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Sha256.h"
#include "me/packages/PackageRegistry.h"
#include "me/packages/PackageSigning.h"

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  me-package keygen <secret key file>\n"
                 "  me-package sign <package folder> [<secret key file>]   (or ME_PACKAGE_SIGNING_KEY)\n"
                 "  me-package verify <package folder> [ed25519:<public key>] [--index <index.json>]\n"
                 "  me-package pack <package folder> [<output folder>] [--url <release download URL>] [--engine <range>]\n"
                 "  me-package check-index <index.json>\n"
                 "  me-package hash <file>\n");
    return 2;
}

int fail(const std::string& message) {
    std::fprintf(stderr, "ERROR: %s\n", message.c_str());
    return 1;
}

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool readKey(const std::vector<std::string>& args, size_t index, me::PackageSigningKey& key, std::string& error) {
    std::string hex;
    if (args.size() > index) {
        hex = readText(args[index]);
        if (hex.empty()) {
            error = "cannot read the key file " + args[index];
            return false;
        }
    } else if (const char* env = std::getenv("ME_PACKAGE_SIGNING_KEY")) {
        hex = env;
    } else {
        error = "no key: give the secret key file or set ME_PACKAGE_SIGNING_KEY";
        return false;
    }
    if (!me::packageSigningKeyFromHex(hex, key)) {
        error = "the secret key must be 64 hex digits (made by me-package keygen)";
        return false;
    }
    return true;
}

int keygen(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    const fs::path file = args[1];
    std::error_code ec;
    if (fs::exists(file, ec)) return fail(file.string() + " exists already: a key is never overwritten");
    me::PackageSigningKey key;
    std::string error;
    if (!me::generatePackageSigningKey(key, &error)) return fail(error);
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(file, std::ios::binary);
        out << me::packageSigningKeyHex(key) << "\n";
        if (!out) return fail("cannot write " + file.string());
    }
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, ec);
    std::printf("Secret key: %s (keep it private: a CI secret, never in a repository)\n", file.string().c_str());
    std::printf("Public key: %s\n", me::packagePublicKeyText(key.publicKey).c_str());
    std::printf("Put the public key into your package's \"publicKey\" in the registry's index.json.\n");
    return 0;
}

int sign(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    me::PackageSigningKey key;
    std::string error;
    if (!readKey(args, 2, key, error)) return fail(error);
    if (args.size() > 2) {  // *.key files are never packed; a key with another name would be published with the package
        std::error_code ec;
        for (const auto& [path, file] : me::packageSignedFiles(args[1]))
            if (fs::equivalent(file, args[2], ec)) return fail("the secret key " + args[2] + " is inside the package and would be published with it: move it out");
    }
    if (!me::signPackage(args[1], key, &error)) return fail(error);
    const auto files = me::packageSignedFiles(args[1]);
    std::printf("Signed %zu files of %s with %s\n", files.size(), args[1].c_str(), me::packagePublicKeyText(key.publicKey).c_str());
    return 0;
}

int verify(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    std::string key;
    me::RevokedPackageKeys revoked;
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] != "--index") {
            key = args[i];
            continue;
        }
        if (++i == args.size()) return usage();
        me::PackageRegistryIndex index;
        std::string error;
        const json j = json::parse(readText(args[i]), nullptr, false);
        std::vector<std::string> warnings;
        if (!me::PackageRegistryIndex::parse(j, index, &error, &warnings)) return fail(args[i] + ": " + error);
        for (const std::string& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
        revoked = std::move(index.revokedKeys);
    }
    const me::PackageSignatureCheck check = me::verifyPackageSignature(args[1], key, revoked);
    switch (check.status) {
        case me::PackageSignatureStatus::Valid: std::printf("Signed by %s: every file matches.\n", check.publicKey.c_str()); return 0;
        case me::PackageSignatureStatus::Unsigned: return fail("not signed (no signature.json)");
        case me::PackageSignatureStatus::Invalid: return fail("invalid signature: " + check.error);
        case me::PackageSignatureStatus::Revoked: return fail("the key is not trusted any more: " + check.error);
    }
    return 1;
}

bool isInside(const fs::path& path, const fs::path& folder) {
    std::error_code ec;
    const fs::path rel = fs::weakly_canonical(path, ec).lexically_relative(fs::weakly_canonical(folder, ec));
    return !rel.empty() && *rel.begin() != "..";
}

// Copies the package without its repository's files; the problem when it cannot be published
std::string copyPackage(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(from);
        const std::u8string text = rel.generic_u8string();
        const std::string name(text.begin(), text.end());
        if (me::packageRepositoryFile(name)) {
            if (it->is_directory()) it.disable_recursion_pending();
            else if (name.ends_with(".key")) std::fprintf(stderr, "note: %s stays out of the archive (*.key: secret keys)\n", name.c_str());
            continue;
        }
        if (it->is_symlink()) return name + " is a link: the editor refuses packages with links";
        if (it->is_directory()) continue;
        if (it->path().filename() == ".DS_Store" || it->path().filename() == "Thumbs.db") continue;
        std::error_code copyError;
        fs::create_directories((to / rel).parent_path(), copyError);
        fs::copy_file(it->path(), to / rel, copyError);
        if (copyError) return "cannot copy " + name + ": " + copyError.message();
    }
    return ec ? "cannot read " + from.string() + ": " + ec.message() : std::string();
}

// Compiled code (C++, ready assemblies) fits one 0.x version of the engine; C# scripts compile with the game, so they
// stay available in newer engines until the registry's entry says otherwise.
std::string engineRange(const json& manifest) {
    const std::string engine = manifest.value("engine", "").empty() ? "0.5.0" : manifest.value("engine", "");
    const auto lists = [&](const char* key) { return manifest.contains(key) && !manifest[key].empty(); };
    return (lists("native") || lists("managed") ? "^" : ">=") + engine;
}

int pack(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    const fs::path folder = fs::canonical(args[1]);  // "." has no parent folder
    fs::path outDir = fs::current_path();
    std::string url, engine;
    bool outGiven = false;
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--url" && i + 1 < args.size()) url = args[++i];
        else if (args[i] == "--engine" && i + 1 < args.size()) engine = args[++i];
        else {
            outDir = fs::absolute(args[i]);
            outGiven = true;
        }
    }
    const json manifest = json::parse(readText(folder / "package.json"), nullptr, false, true);
    if (!manifest.is_object() || !manifest.contains("id")) return fail("no package.json with an \"id\" in " + folder.string());
    const std::string id = manifest.value("id", ""), version = manifest.value("version", "0.0.0");
    if (!me::isValidPackageId(id)) return fail("\"" + id + "\" is not a valid package id");
    std::error_code ec;
    if (!outGiven && isInside(outDir, folder)) outDir = folder.parent_path();
    if (isInside(outDir, folder)) return fail("the output folder " + outDir.string() + " is inside the package: the archive would become a part of it");
    fs::create_directories(outDir, ec);
    const std::string name = id + "-" + version + ".tar.gz";
    const fs::path archive = outDir / name;
    fs::remove(archive, ec);

    // The package alone, in a folder of its own: what an installed package looks like
    const fs::path staged = outDir / (name + ".tmp");
    fs::remove_all(staged, ec);
    const std::string problem = copyPackage(folder, staged);
    const me::PackageSignatureCheck check = problem.empty() ? me::verifyPackageSignature(staged) : me::PackageSignatureCheck{};
    std::string command;
    int status = 1;
    if (problem.empty() && check.status != me::PackageSignatureStatus::Invalid) {
        // tar ships with Windows 10+, Linux and macOS; the package's files are at the archive's root
        command = me::tarCommand() + " -czf \"" + archive.string() + "\" -C \"" + staged.string() + "\" .";
        status = std::system(command.c_str());
    }
    fs::remove_all(staged, ec);
    if (!problem.empty()) return fail(problem);
    if (check.status == me::PackageSignatureStatus::Invalid) return fail("the signature is invalid (" + check.error + "): sign the package again");
    if (check.status == me::PackageSignatureStatus::Unsigned) std::fprintf(stderr, "warning: the package is not signed (me-package sign)\n");
    if (status != 0 || !fs::exists(archive, ec)) return fail("tar failed: " + command);
    const std::string sha = me::sha256File(archive);
    if (engine.empty()) engine = engineRange(manifest);
    json entry{{"version", version},
               {"engine", engine},
               {"url", url.empty() ? "https://github.com/<owner>/<repo>/releases/download/v" + version + "/" + name : (url.ends_with(".tar.gz") ? url : url + "/" + name)},
               {"sha256", sha}};
    std::printf("Archive: %s\nSHA-256: %s\n", archive.string().c_str(), sha.c_str());
    std::printf("Upload it to the release, then add this to the package's \"versions\" in the registry's index.json:\n%s\n", entry.dump(2).c_str());
    return 0;
}

int checkIndex(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    const json j = json::parse(readText(args[1]), nullptr, false);
    if (j.is_discarded()) return fail(args[1] + " is not valid JSON");
    const std::vector<std::string> errors = me::validatePackageRegistry(j);
    for (const std::string& e : errors) std::fprintf(stderr, "%s\n", e.c_str());
    if (!errors.empty()) return fail(std::to_string(errors.size()) + " problem(s) in " + args[1]);
    std::printf("%s: %zu packages, OK\n", args[1].c_str(), j["packages"].size());
    return 0;
}

int hash(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    const std::string sha = me::sha256File(args[1]);
    if (sha.empty()) return fail("cannot read " + args[1]);
    std::printf("%s  %s\n", sha.c_str(), args[1].c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty()) return usage();
    const std::string& command = args[0];
    try {
        if (command == "keygen") return keygen(args);
        if (command == "sign") return sign(args);
        if (command == "verify") return verify(args);
        if (command == "pack") return pack(args);
        if (command == "check-index") return checkIndex(args);
        if (command == "hash") return hash(args);
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    return usage();
}
