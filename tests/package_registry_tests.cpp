// The package registry and signed packages (docs/design/package-registry.md): SHA-256, Ed25519 keys, signing and
// checking a package folder (the same bytes as the registry's Python check), the trust that stops native libraries
// of badly signed packages, reading and validating a registry index, and the project settings that remember keys.
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Sha256.h"
#include "me/packages/Package.h"
#include "me/packages/PackageRegistry.h"
#include "me/packages/PackageSigning.h"
#include "me/runtime/ProjectSettings.h"
#include "me/testing/Check.h"

using namespace me;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

void writeFile(const fs::path& file, const std::string& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void testSha256(const fs::path& root) {
    Sha256 empty;
    CHECK(empty.hexDigest() == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    Sha256 abc;
    abc.update("abc");
    CHECK(abc.hexDigest() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    // more than one block, fed in uneven pieces
    Sha256 two;
    two.update("abcdbcdecdefdefgefghfghighij");
    two.update("hijkijkljklmklmnlmnomnopnopq");
    CHECK(two.hexDigest() == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    writeFile(root / "abc.txt", "abc");
    CHECK(sha256File(root / "abc.txt") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256File(root / "missing.txt").empty());
}

void testKeys() {
    // RFC 8032, test 1
    PackageSigningKey key;
    CHECK(packageSigningKeyFromHex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60\n", key));
    CHECK(packagePublicKeyText(key.publicKey) == "ed25519:d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    CHECK(packageSigningKeyHex(key) == "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    std::array<uint8_t, 32> parsed{};
    CHECK(parsePackagePublicKey(packagePublicKeyText(key.publicKey), parsed) && parsed == key.publicKey);
    CHECK(!parsePackagePublicKey("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", parsed));  // no prefix
    CHECK(!parsePackagePublicKey("ed25519:d75a98", parsed));
    CHECK(!packageSigningKeyFromHex("xyz", key));

    PackageSigningKey a, b;
    CHECK(generatePackageSigningKey(a) && generatePackageSigningKey(b));
    CHECK(a.seed != b.seed && a.publicKey != b.publicKey);
    PackageSigningKey again;
    CHECK(packageSigningKeyFromHex(packageSigningKeyHex(a), again) && again.publicKey == a.publicKey);
}

// The signature of a fixed package with a fixed key, made by the registry's Python check
// (tools/package-registry/scripts/package_signature.py, the `cryptography` library): both sides sign the same text.
void testSameAsPython(const fs::path& root) {
    const fs::path folder = root / "python";
    writeFile(folder / "package.json", "{\"id\": \"com.example.signed\", \"version\": \"1.0.0\"}\n");
    writeFile(folder / "Scripts" / "Shared" / "Hello.cs", "class Hello {}\n");
    PackageSigningKey key;
    CHECK(packageSigningKeyFromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", key));
    CHECK(packagePublicKeyText(key.publicKey) == "ed25519:03a107bff3ce10be1d70dd18e74bc09967e4d6309ba50d5f1ddc8664125531b8");
    CHECK(signPackage(folder, key));
    std::ifstream in(folder / kPackageSignatureFile);
    const json j = json::parse(in, nullptr, false);
    CHECK(j.value("signature", "") ==
          "f17f0e39dc66430efeb37e03fa3e785f34cd0cca2866c4355f74f496b096a8a294cb26cd82bfa14ab9eeec3255b847392be2ccb3cc615163a2c637f429fbb503");
    CHECK(j["files"].value("Scripts/Shared/Hello.cs", "") == "29c8d99b3005e09c1705f94990e875210bdc7060d242418856cee1f929f29bf0");
    CHECK(j["files"].size() == 2);
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Valid);
}

void testSignAndVerify(const fs::path& root) {
    const fs::path folder = root / "com.example.inventory";
    writeFile(folder / "package.json", R"({"id": "com.example.inventory", "version": "1.2.0", "native": ["runtime"]})");
    writeFile(folder / "Scripts" / "Shared" / "Inventory.cs", "namespace Example { public class Inventory {} }\n");
    writeFile(folder / "Plugins" / "windows-x64" / "com.example.inventory.dll", std::string("MZ\0\0binary", 10));
    writeFile(folder / "Documentation~" / "en" / "index.md", "# Inventory\n");
    writeFile(folder / ".git" / "HEAD", "ref: refs/heads/main\n");

    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Unsigned);
    PackageSigningKey key, other;
    CHECK(generatePackageSigningKey(key) && generatePackageSigningKey(other));
    std::string error;
    CHECK(signPackage(folder, key, &error));
    CHECK(error.empty());
    PackageSignatureCheck check = verifyPackageSignature(folder);
    CHECK(check.status == PackageSignatureStatus::Valid);
    CHECK(check.publicKey == packagePublicKeyText(key.publicKey));
    CHECK(verifyPackageSignature(folder, packagePublicKeyText(key.publicKey)).status == PackageSignatureStatus::Valid);
    {
        std::ifstream in(folder / kPackageSignatureFile);
        const json j = json::parse(in, nullptr, false);
        CHECK(j["files"].size() == 4);  // not .git/, not signature.json
        CHECK(j["files"].contains("Plugins/windows-x64/com.example.inventory.dll"));
    }

    // another trusted key
    check = verifyPackageSignature(folder, packagePublicKeyText(other.publicKey));
    CHECK(check.status == PackageSignatureStatus::Invalid && contains(check.error, "trusted"));

    // files the editor writes and .git do not matter
    writeFile(folder / "Documentation~" / "en" / "index.md.meta", "{}");
    writeFile(folder / ".git" / "index", "x");
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Valid);

    // nor do the files of the repository it is developed in: not signed, and present or not
    writeFile(folder / ".gitignore", "signature.json\n");
    writeFile(folder / ".github" / "workflows" / "release.yml", "name: Release\n");
    writeFile(folder / "my.key", packageSigningKeyHex(key));
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Valid);
    CHECK(signPackage(folder, key));
    CHECK(packageSignedFiles(folder).size() == 4);
    fs::remove(folder / "my.key");
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Valid);
    writeFile(folder / "Scripts" / ".github.cs", "class NotARepositoryFile {}\n");
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Invalid);
    fs::remove(folder / "Scripts" / ".github.cs");

    // a changed library
    writeFile(folder / "Plugins" / "windows-x64" / "com.example.inventory.dll", "MZ evil");
    check = verifyPackageSignature(folder);
    CHECK(check.status == PackageSignatureStatus::Invalid && contains(check.error, "changed: Plugins/windows-x64/com.example.inventory.dll"));
    writeFile(folder / "Plugins" / "windows-x64" / "com.example.inventory.dll", std::string("MZ\0\0binary", 10));
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Valid);

    // an added file
    writeFile(folder / "Plugins" / "windows-x64" / "extra.dll", "MZ");
    check = verifyPackageSignature(folder);
    CHECK(check.status == PackageSignatureStatus::Invalid && contains(check.error, "not signed: Plugins/windows-x64/extra.dll"));
    fs::remove(folder / "Plugins" / "windows-x64" / "extra.dll");

    // a removed file
    fs::remove(folder / "Documentation~" / "en" / "index.md");
    check = verifyPackageSignature(folder);
    CHECK(check.status == PackageSignatureStatus::Invalid && contains(check.error, "missing: Documentation~/en/index.md"));
    writeFile(folder / "Documentation~" / "en" / "index.md", "# Inventory\n");

    // a changed version in package.json (the hash of package.json changes too, but the id/version check comes first)
    writeFile(folder / "package.json", R"({"id": "com.example.inventory", "version": "1.3.0", "native": ["runtime"]})");
    check = verifyPackageSignature(folder);
    CHECK(check.status == PackageSignatureStatus::Invalid && contains(check.error, "1.2.0"));
    writeFile(folder / "package.json", R"({"id": "com.example.inventory", "version": "1.2.0", "native": ["runtime"]})");
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Valid);

    // a forged signature.json: a file list edited to match a changed file
    {
        std::ifstream in(folder / kPackageSignatureFile);
        json j = json::parse(in, nullptr, false);
        in.close();
        writeFile(folder / "Scripts" / "Shared" / "Inventory.cs", "namespace Example { public class Inventory { /* stolen */ } }\n");
        j["files"]["Scripts/Shared/Inventory.cs"] = sha256File(folder / "Scripts" / "Shared" / "Inventory.cs");
        writeFile(folder / kPackageSignatureFile, j.dump(2));
        check = verifyPackageSignature(folder);
        CHECK(check.status == PackageSignatureStatus::Invalid && contains(check.error, "does not match"));
    }
    writeFile(folder / kPackageSignatureFile, "not json");
    CHECK(verifyPackageSignature(folder).status == PackageSignatureStatus::Invalid);
    CHECK(!signPackage(root / "no-package-here", key));
}

// Native libraries of project packages load only when the signature is fine (PackageCatalog::loadRuntime).
void testTrust(const fs::path& root) {
    const fs::path project = root / "project";
    const fs::path signedPkg = project / "Packages" / "com.example.signed";
    const fs::path plainPkg = project / "Packages" / "com.example.plain";
    writeFile(signedPkg / "package.json", R"({"id": "com.example.signed", "version": "1.0.0", "native": ["runtime"]})");
    writeFile(plainPkg / "package.json", R"({"id": "com.example.plain", "version": "1.0.0", "native": ["runtime"]})");
    PackageSigningKey key, other;
    CHECK(generatePackageSigningKey(key) && generatePackageSigningKey(other));
    CHECK(signPackage(signedPkg, key));

    PackageCatalog& catalog = PackageCatalog::instance();
    catalog.scanProject(project);
    const PackageManifest* s = catalog.find("com.example.signed");
    const PackageManifest* p = catalog.find("com.example.plain");
    CHECK(s && p);
    if (!s || !p) return;
    CHECK(catalog.signature(*s).status == PackageSignatureStatus::Valid);
    CHECK(catalog.signature(*p).status == PackageSignatureStatus::Unsigned);

    // no library exists: a package that may load says so ("library not found"); one that may not names the signature
    std::string error;
    CHECK(!catalog.loadRuntime(*p, &error) && contains(error, "library not found"));

    ProjectSettings settings;
    settings.packages.requireSigned = true;
    PackageSet set;
    std::vector<std::string> warnings;
    settings.packages.enabled["com.example.plain"] = true;
    settings.packages.enabled["com.example.signed"] = true;
    set.load(settings, kContextServer | kContextClient, &warnings);
    CHECK(catalog.trust().requireSigned);
    error.clear();
    CHECK(!catalog.loadRuntime(*p, &error) && contains(error, "only signed packages"));
    error.clear();
    CHECK(!catalog.loadRuntime(*s, &error) && contains(error, "library not found"));  // signed: on to the library

    // the project remembers another key for the signed package
    settings.packages.requireSigned = false;
    settings.packages.installed.push_back({"com.example.signed", "registry:com.example.signed@1.0.0", packagePublicKeyText(other.publicKey)});
    settings.packages.installed.push_back({"com.example.plain", "registry:com.example.plain@1.0.0", packagePublicKeyText(other.publicKey)});
    set.load(settings, kContextServer | kContextClient, &warnings);
    error.clear();
    CHECK(!catalog.loadRuntime(*s, &error) && contains(error, "signature is invalid"));
    error.clear();
    CHECK(!catalog.loadRuntime(*p, &error) && contains(error, "installed signed"));
    bool warned = false;
    for (const std::string& w : warnings) warned |= contains(w, "com.example.signed") && contains(w, "signature");
    CHECK(warned);

    // a changed file after the check: forgetSignatures() looks again
    settings.packages.installed.clear();
    set.load(settings, kContextServer | kContextClient, &warnings);
    CHECK(catalog.signature(*s).status == PackageSignatureStatus::Valid);
    writeFile(signedPkg / "Scripts" / "Late.cs", "class Late {}");
    CHECK(catalog.signature(*s).status == PackageSignatureStatus::Valid);  // cached
    catalog.forgetSignatures();
    CHECK(catalog.signature(*s).status == PackageSignatureStatus::Invalid);

    // the registry revokes the key: no native code, although every file matches; the project's settings do not undo it
    fs::remove(signedPkg / "Scripts" / "Late.cs");
    std::string upper = packagePublicKeyText(key.publicKey);
    for (size_t i = std::string("ed25519:").size(); i < upper.size(); ++i) upper[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(upper[i])));
    catalog.setRevokedKeys(parseRevokedPackageKeys(json::array({{{"key", upper}, {"date", "2026-12-23"}, {"reason", "leaked"}}})));
    CHECK(catalog.signature(*s).status == PackageSignatureStatus::Revoked);
    settings.packages.requireSigned = true;
    warnings.clear();
    set.load(settings, kContextServer | kContextClient, &warnings);
    error.clear();
    CHECK(!catalog.loadRuntime(*s, &error) && contains(error, "not trusted any more") && contains(error, "2026-12-23: leaked"));
    warned = false;
    for (const std::string& w : warnings) warned |= contains(w, "com.example.signed") && contains(w, "revoked");
    CHECK(warned);
    catalog.setRevokedKeys({});
    CHECK(catalog.signature(*s).status == PackageSignatureStatus::Valid);
    set.clear();
    catalog.setTrust({});
    catalog.scanProject(root / "nothing");
}

// Keys the registry revoked: found however they are written, refused before anything else is looked at.
void testRevokedKeys(const fs::path& root) {
    PackageSigningKey leaked, fresh;
    CHECK(generatePackageSigningKey(leaked) && generatePackageSigningKey(fresh));
    const std::string leakedText = packagePublicKeyText(leaked.publicKey), freshText = packagePublicKeyText(fresh.publicKey);
    std::vector<std::string> warnings;
    const RevokedPackageKeys revoked = parseRevokedPackageKeys(
        json::array({{{"key", leakedText}, {"date", "2026-12-23"}, {"reason", "The secret key leaked."}}, {{"key", "ed25519:12"}}, 5}), &warnings);
    CHECK(revoked.size() == 1 && warnings.size() == 2);
    CHECK(parseRevokedPackageKeys(revokedPackageKeysJson(revoked)) == revoked);
    CHECK(parseRevokedPackageKeys(json::object(), &warnings).empty() && warnings.size() == 3);
    CHECK(findRevokedPackageKey(revoked, leakedText) && !findRevokedPackageKey(revoked, freshText));
    CHECK(!findRevokedPackageKey(revoked, "") && !findRevokedPackageKey({}, leakedText));
    CHECK(contains(revokedPackageKeyText(revoked[0]), "was revoked on 2026-12-23: The secret key leaked") && !revokedPackageKeyText(revoked[0]).ends_with("."));

    const fs::path folder = root / "com.example.leaked";
    writeFile(folder / "package.json", R"({"id": "com.example.leaked", "version": "1.0.0"})");
    CHECK(packageSignatureKey(folder).empty());
    CHECK(verifyPackageSignature(folder, {}, revoked).status == PackageSignatureStatus::Unsigned);
    CHECK(signPackage(folder, leaked));
    CHECK(packageSignatureKey(folder) == leakedText);
    CHECK(verifyPackageSignature(folder, leakedText).status == PackageSignatureStatus::Valid);
    PackageSignatureCheck check = verifyPackageSignature(folder, leakedText, revoked);
    CHECK(check.status == PackageSignatureStatus::Revoked && check.publicKey == leakedText && contains(check.error, "leaked"));
    // the same key in capitals is the same key
    {
        std::ifstream in(folder / kPackageSignatureFile);
        json j = json::parse(in, nullptr, false);
        in.close();
        std::string hex = leakedText.substr(8);
        for (char& c : hex) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        j["key"] = "ed25519:" + hex;
        writeFile(folder / kPackageSignatureFile, j.dump());
        CHECK(verifyPackageSignature(folder, {}, revoked).status == PackageSignatureStatus::Revoked);
    }
    CHECK(signPackage(folder, fresh));  // the owner signs again with a new key
    CHECK(verifyPackageSignature(folder, freshText, revoked).status == PackageSignatureStatus::Valid);
}

void testRegistry() {
    const json index = json::parse(R"({
        "schema": 1, "name": "Test registry",
        "packages": [
            { "id": "com.example.inventory", "displayName": "Inventory", "description": "Items and bags.", "author": "Example",
              "category": "Gameplay", "license": "MIT", "keywords": ["items", 3],
              "repository": "https://github.com/example/me-inventory",
              "documentation": "https://github.com/example/me-inventory/tree/main/Documentation~/en",
              "publicKey": "ed25519:d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
              "versions": [
                { "version": "1.0.0", "engine": "^0.4.0", "url": "https://github.com/example/me-inventory/releases/download/v1.0.0/a-1.0.0.tar.gz",
                  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
                { "version": "1.10.0", "engine": "^0.6.0", "url": "https://github.com/example/me-inventory/releases/download/v1.10.0/a-1.10.0.tar.gz",
                  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
                { "version": "1.2.0", "engine": "^0.5.0", "url": "https://github.com/example/me-inventory/releases/download/v1.2.0/a-1.2.0.tar.gz",
                  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" } ] },
            { "id": "old.git.package", "name": "Old", "version": "0.3.0", "git": "https://github.com/example/old.git", "tag": "v0.3.0" },
            { "id": "Bad Id", "versions": [] },
            { "id": "com.example.inventory", "versions": [] },
            { "id": "no.versions", "versions": [ { "version": "1.0.0" } ] }
        ] })");
    PackageRegistryIndex reg;
    std::string error;
    std::vector<std::string> warnings;
    CHECK(PackageRegistryIndex::parse(index, reg, &error, &warnings));
    CHECK(reg.name == "Test registry");
    CHECK(reg.packages.size() == 2);
    CHECK(warnings.size() == 4);  // bad id, duplicate, a version without url, no versions
    const RegistryPackage* inv = reg.find("com.example.inventory");
    CHECK(inv && inv->versions.size() == 3);
    if (inv) {
        CHECK(inv->versions[0].version == "1.10.0" && inv->versions[2].version == "1.0.0");  // newest first, numerically
        CHECK(inv->keywords.size() == 1);
        CHECK(inv->newestFor("0.5.3") && inv->newestFor("0.5.3")->version == "1.2.0");
        CHECK(inv->newestFor("0.6.0") && inv->newestFor("0.6.0")->version == "1.10.0");
        CHECK(inv->newestFor("0.4.9") && inv->newestFor("0.4.9")->version == "1.0.0");
        CHECK(!inv->newestFor("0.3.0"));
        CHECK(inv->find("1.2.0") && inv->find("1.2.0")->url == "https://github.com/example/me-inventory/releases/download/v1.2.0/a-1.2.0.tar.gz");
        CHECK(!inv->find("9.9.9"));
    }
    const RegistryPackage* old = reg.find("old.git.package");
    CHECK(old && old->displayName == "Old" && old->versions.size() == 1);
    if (old) {
        CHECK(old->versions[0].git == "https://github.com/example/old.git" && old->versions[0].tag == "v0.3.0");
        CHECK(old->newestFor("0.5.0") != nullptr);  // no engine range: any engine
        CHECK(old->repository == "https://github.com/example/old.git");
    }
    CHECK(!PackageRegistryIndex::parse(json::parse(R"({"items": []})"), reg, &error));
    CHECK(contains(error, "not a package index"));

    CHECK(isValidPackageId("com.example.inventory") && isValidPackageId("my-pkg_2"));
    CHECK(!isValidPackageId("") && !isValidPackageId("Com.Example") && !isValidPackageId("a..b") && !isValidPackageId(".a") &&
          !isValidPackageId("a b") && !isValidPackageId("../x"));

    // validation (the registry's pull request check): the first entry passes, the rest have one problem each
    json good = index;
    good["packages"] = json::array({index["packages"][0]});
    CHECK(validatePackageRegistry(good).empty());
    auto problems = [&](const std::function<void(json&)>& change) {
        json j = good;
        change(j["packages"][0]);
        return validatePackageRegistry(j);
    };
    auto has = [](const std::vector<std::string>& errors, const std::string& part) {
        for (const std::string& e : errors)
            if (contains(e, part)) return true;
        return false;
    };
    CHECK(has(problems([](json& p) { p["id"] = "me.physics.extra"; }), "reserved"));
    CHECK(has(problems([](json& p) { p["publicKey"] = "rsa:123"; }), "publicKey"));
    CHECK(has(problems([](json& p) { p.erase("license"); }), "\"license\" is missing"));
    CHECK(has(problems([](json& p) { p["repository"] = "http://github.com/x"; }), "https"));
    CHECK(has(problems([](json& p) { p["versions"][0]["url"] = "https://example.com/a.zip"; }), ".tar.gz"));
    CHECK(has(problems([](json& p) { p["versions"][0]["url"] = "https://github.com/someone/else/releases/download/v1/a.tar.gz"; }), "release file of"));
    CHECK(has(problems([](json& p) { p["versions"][0]["sha256"] = "ABC"; }), "sha256"));
    CHECK(has(problems([](json& p) { p["versions"][0].erase("engine"); }), "\"engine\""));
    CHECK(has(problems([](json& p) { p["versions"][1]["version"] = "1.0.0"; }), "listed twice"));
    CHECK(has(problems([](json& p) { p["versions"][0]["version"] = "one"; }), "major.minor.patch"));
    CHECK(has(problems([](json& p) { p["versions"] = json::array(); }), "at least one"));
    {
        json j = good;
        json second = good["packages"][0];
        second["id"] = "com.aaa.first";
        j["packages"].push_back(second);
        CHECK(has(validatePackageRegistry(j), "sorted"));
        j["packages"].push_back(good["packages"][0]);
        CHECK(has(validatePackageRegistry(j), "listed twice"));
    }
    CHECK(reg.revokedKeys.empty());  // an index without the list
    {
        json j = good;
        j["revokedKeys"] = json::array({{{"key", good["packages"][0]["publicKey"]}, {"date", "2026-12-23"}, {"reason", "The secret key leaked."}}});
        CHECK(validatePackageRegistry(j).empty());  // a package may stay listed with a revoked key: it is not installed
        PackageRegistryIndex withRevoked;
        CHECK(PackageRegistryIndex::parse(j, withRevoked) && withRevoked.revokedKeys.size() == 1 && withRevoked.packages.size() == 1);
        CHECK(findRevokedPackageKey(withRevoked.revokedKeys, withRevoked.packages[0].publicKey) != nullptr);
        auto broken = [&](const std::function<void(json&)>& change) {
            json b = j;
            change(b["revokedKeys"]);
            return validatePackageRegistry(b);
        };
        CHECK(has(broken([](json& r) { r = json::object(); }), "must be an array"));
        CHECK(has(broken([](json& r) { r[0]["key"] = "ed25519:12"; }), "64 hex digits"));
        CHECK(has(broken([](json& r) { r[0]["date"] = "23.12.2026"; }), "YYYY-MM-DD"));
        CHECK(has(broken([](json& r) { r[0]["date"] = "2026-13-01"; }), "YYYY-MM-DD"));
        CHECK(has(broken([](json& r) { r[0].erase("reason"); }), "reason"));
        CHECK(has(broken([](json& r) { r[0]["reason"] = "two\nlines"; }), "reason"));
        CHECK(has(broken([](json& r) { r.push_back(r[0]); }), "listed twice"));
    }
    CHECK(has(validatePackageRegistry(json::parse(R"({"schema": 2, "packages": []})")), "schema"));
}

void testSettings(const fs::path& root) {
    ProjectSettings a;
    a.packages.requireSigned = true;
    a.packages.installed.push_back({"com.example.inventory", "registry:com.example.inventory@1.2.0", "ed25519:abc"});
    a.packages.installed.push_back({"com.example.plain", "git+https://example.com/plain.git", ""});
    CHECK(a.save(root / "settings"));
    ProjectSettings b;
    CHECK(b.load(root / "settings"));
    CHECK(b.packages.requireSigned);
    CHECK(b.packages.installed.size() == 2);
    if (b.packages.installed.size() == 2) {
        CHECK(b.packages.installed[0].publicKey == "ed25519:abc");
        CHECK(b.packages.installed[1].publicKey.empty());
    }
    ProjectSettings c;  // older projects: no keys, not required
    writeFile(root / "old" / "Packages.json", R"({"modules": {}, "packages": [{"id": "x", "source": "file:x"}], "registry": ""})");
    CHECK(c.load(root / "old"));
    CHECK(!c.packages.requireSigned && c.packages.installed.size() == 1 && c.packages.installed[0].publicKey.empty());
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "me_package_registry_tests";
    std::error_code start;
    fs::remove_all(root, start);
    fs::create_directories(root, start);
    try {
        testSha256(root);
        testKeys();
        testSameAsPython(root);
        testSignAndVerify(root);
        testTrust(root);
        testRevokedKeys(root);
        testRegistry();
        testSettings(root);
    } catch (const std::exception& e) {  // a failure, not an abort (a dialog that waits on Windows)
        CHECK(!"exception");
        std::printf("  exception: %s\n", e.what());
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    return me::testing::report("package_registry_tests");
}
