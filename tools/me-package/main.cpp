// me-package: the publisher's side of the package registry (docs/design/package-registry.md).
//
//   me-package keygen <secret key file>            a new Ed25519 key; prints the public key for the registry
//   me-package sign <package folder> [<key file>]  writes signature.json (key: the file, or the environment
//                                                  variable ME_PACKAGE_SIGNING_KEY with the 64 hex digits)
//   me-package verify <package folder> [<public key>]
//   me-package pack <package folder> [<output folder>] [--url <release download URL>] [--engine <range>]
//                                                  a .tar.gz of the package and its entry for the registry's index.json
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
                 "  me-package verify <package folder> [ed25519:<public key>]\n"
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
    if (!me::signPackage(args[1], key, &error)) return fail(error);
    const auto files = me::packageSignedFiles(args[1]);
    std::printf("Signed %zu files of %s with %s\n", files.size(), args[1].c_str(), me::packagePublicKeyText(key.publicKey).c_str());
    return 0;
}

int verify(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    const me::PackageSignatureCheck check = me::verifyPackageSignature(args[1], args.size() > 2 ? args[2] : std::string());
    switch (check.status) {
        case me::PackageSignatureStatus::Valid: std::printf("Signed by %s: every file matches.\n", check.publicKey.c_str()); return 0;
        case me::PackageSignatureStatus::Unsigned: return fail("not signed (no signature.json)");
        case me::PackageSignatureStatus::Invalid: return fail("invalid signature: " + check.error);
    }
    return 1;
}

int pack(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    const fs::path folder = fs::absolute(args[1]);
    fs::path outDir = fs::current_path();
    std::string url, engine;
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--url" && i + 1 < args.size()) url = args[++i];
        else if (args[i] == "--engine" && i + 1 < args.size()) engine = args[++i];
        else outDir = fs::absolute(args[i]);
    }
    const json manifest = json::parse(readText(folder / "package.json"), nullptr, false, true);
    if (!manifest.is_object() || !manifest.contains("id")) return fail("no package.json with an \"id\" in " + folder.string());
    const std::string id = manifest.value("id", ""), version = manifest.value("version", "0.0.0");
    if (!me::isValidPackageId(id)) return fail("\"" + id + "\" is not a valid package id");
    const me::PackageSignatureCheck check = me::verifyPackageSignature(folder);
    if (check.status == me::PackageSignatureStatus::Invalid) return fail("the signature is invalid (" + check.error + "): sign the package again");
    if (check.status == me::PackageSignatureStatus::Unsigned) std::fprintf(stderr, "warning: the package is not signed (me-package sign)\n");
    std::error_code ec;
    fs::create_directories(outDir, ec);
    const std::string name = id + "-" + version + ".tar.gz";
    const fs::path archive = outDir / name;
    fs::remove(archive, ec);
    // tar ships with Windows 10+, Linux and macOS; the package's files are at the archive's root
    const std::string command = "tar -czf \"" + archive.string() + "\" --exclude=.git -C \"" + folder.string() + "\" .";
    if (std::system(command.c_str()) != 0 || !fs::exists(archive, ec)) return fail("tar failed: " + command);
    const std::string sha = me::sha256File(archive);
    json entry{{"version", version},
               {"engine", engine.empty() ? (manifest.value("engine", "").empty() ? std::string("^0.5.0") : "^" + manifest.value("engine", "")) : engine},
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
