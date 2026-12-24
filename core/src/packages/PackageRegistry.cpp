#include "me/packages/PackageRegistry.h"

#include <algorithm>
#include <cstdlib>
#include <set>

#include <nlohmann/json.hpp>

#include "me/core/Version.h"
#include "me/packages/Package.h"
#include "me/packages/PackageSigning.h"

namespace me {
using nlohmann::json;

namespace {

bool isHex(std::string_view s, size_t size) {
    return s.size() == size && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string text(const json& j, const char* key, const std::string& fallback = {}) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : fallback;
}

bool isDate(std::string_view s) {  // 2026-12-23
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    int n[3] = {};
    for (size_t i = 0, part = 0; i < s.size(); ++i) {
        if (i == 4 || i == 7) ++part;
        else if (s[i] < '0' || s[i] > '9') return false;
        else n[part] = n[part] * 10 + (s[i] - '0');
    }
    return n[1] >= 1 && n[1] <= 12 && n[2] >= 1 && n[2] <= 31;
}

void validateRevokedKeys(const json& list, std::vector<std::string>& errors) {
    if (!list.is_array()) {
        errors.push_back("\"revokedKeys\" must be an array");
        return;
    }
    std::set<std::array<uint8_t, 32>> seen;
    for (const json& e : list) {
        const std::string name = e.is_object() ? text(e, "key") : std::string();
        const std::string where = "revoked key " + (name.empty() ? std::string("?") : name);
        std::array<uint8_t, 32> key{};
        if (!parsePackagePublicKey(name, key)) errors.push_back(where + ": \"key\" must be \"ed25519:<64 hex digits>\"");
        else if (!seen.insert(key).second) errors.push_back(where + ": listed twice");
        if (!e.is_object()) continue;
        if (!isDate(text(e, "date"))) errors.push_back(where + ": \"date\" must be the day it was revoked (YYYY-MM-DD)");
        const std::string reason = text(e, "reason");
        if (reason.empty() || std::any_of(reason.begin(), reason.end(), [](unsigned char c) { return c < 0x20; }))
            errors.push_back(where + ": \"reason\" must say in one line why it was revoked");
    }
}

// newest first; versions that do not parse go last
bool newer(const RegistryVersion& a, const RegistryVersion& b) {
    Version va, vb;
    const bool pa = Version::parse(a.version, va), pb = Version::parse(b.version, vb);
    if (pa != pb) return pa;
    return pa && vb < va;
}

}  // namespace

bool isValidPackageId(std::string_view id) {
    if (id.empty() || id.size() > 100 || id.front() == '.' || id.back() == '.') return false;
    char previous = 0;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok || (c == '.' && previous == '.')) return false;
        previous = c;
    }
    return true;
}

const RegistryVersion* RegistryPackage::newestFor(std::string_view engineVersion) const {
    for (const RegistryVersion& v : versions)  // newest first
        if (v.engine.empty() || versionMatches(engineVersion, v.engine)) return &v;
    return nullptr;
}

const RegistryVersion* RegistryPackage::find(std::string_view version) const {
    for (const RegistryVersion& v : versions)
        if (v.version == version) return &v;
    return nullptr;
}

const RegistryPackage* PackageRegistryIndex::find(std::string_view id) const {
    for (const RegistryPackage& p : packages)
        if (p.id == id) return &p;
    return nullptr;
}

bool PackageRegistryIndex::parse(const json& j, PackageRegistryIndex& out, std::string* error, std::vector<std::string>* warnings) {
    out = PackageRegistryIndex{};
    if (!j.is_object() || !j.contains("packages") || !j["packages"].is_array()) {
        if (error) *error = "not a package index (expected {\"packages\": [...]})";
        return false;
    }
    out.schema = j.value("schema", 1);
    if (out.schema > 1 && warnings) warnings->push_back("the index is schema " + std::to_string(out.schema) + ": update the engine to see everything in it");
    out.name = text(j, "name");
    if (auto it = j.find("revokedKeys"); it != j.end()) out.revokedKeys = parseRevokedPackageKeys(*it, warnings);
    for (const json& e : j["packages"]) {
        if (!e.is_object()) continue;
        RegistryPackage p;
        p.id = text(e, "id");
        if (!isValidPackageId(p.id)) {
            if (warnings) warnings->push_back("skipped a package with the id \"" + p.id + "\"");
            continue;
        }
        if (out.find(p.id)) {
            if (warnings) warnings->push_back("package " + p.id + " is listed twice: the first entry is used");
            continue;
        }
        p.displayName = text(e, "displayName", text(e, "name", p.id));
        p.description = text(e, "description");
        p.author = text(e, "author");
        p.category = text(e, "category", "Other");
        p.license = text(e, "license");
        p.repository = text(e, "repository");
        p.documentation = text(e, "documentation");
        p.publicKey = text(e, "publicKey");
        if (auto it = e.find("keywords"); it != e.end() && it->is_array())
            for (const json& k : *it)
                if (k.is_string()) p.keywords.push_back(k.get<std::string>());
        if (auto it = e.find("versions"); it != e.end() && it->is_array()) {
            for (const json& v : *it) {
                if (!v.is_object()) continue;
                RegistryVersion rv;
                rv.version = text(v, "version");
                rv.engine = text(v, "engine");
                rv.url = text(v, "url");
                rv.sha256 = text(v, "sha256");
                rv.git = text(v, "git");
                rv.tag = text(v, "tag");
                if (rv.version.empty() || (rv.url.empty() && rv.git.empty())) {
                    if (warnings) warnings->push_back("package " + p.id + ": skipped a version without \"version\" and \"url\"");
                    continue;
                }
                p.versions.push_back(std::move(rv));
            }
        } else if (e.contains("git")) {  // engine 0.5: one version from git
            RegistryVersion rv;
            rv.version = text(e, "version", "0.0.0");
            rv.git = text(e, "git");
            rv.tag = text(e, "tag");
            if (p.repository.empty()) p.repository = rv.git;
            p.versions.push_back(std::move(rv));
        }
        if (p.versions.empty()) {
            if (warnings) warnings->push_back("package " + p.id + " has no versions");
            continue;
        }
        std::stable_sort(p.versions.begin(), p.versions.end(), newer);
        out.packages.push_back(std::move(p));
    }
    return true;
}

std::string tarCommand() {
#ifdef _WIN32
    char system[260] = {};
    size_t size = 0;
    if (getenv_s(&size, system, sizeof(system), "SystemRoot") == 0 && size > 1) return std::string(system) + "\\System32\\tar.exe";
#endif
    return "tar";
}

std::vector<std::string> validatePackageRegistry(const json& j) {
    std::vector<std::string> errors;
    if (!j.is_object()) return {"the index is not a JSON object"};
    if (j.value("schema", 0) != 1) errors.push_back("\"schema\" must be 1");
    if (!j.contains("packages") || !j["packages"].is_array()) {
        errors.push_back("\"packages\" must be an array");
        return errors;
    }
    if (auto it = j.find("revokedKeys"); it != j.end()) validateRevokedKeys(*it, errors);
    auto https = [](const std::string& url) { return url.starts_with("https://"); };
    std::set<std::string> ids;
    std::string previous;
    for (const json& e : j["packages"]) {
        if (!e.is_object()) {
            errors.push_back("every entry of \"packages\" must be an object");
            continue;
        }
        const std::string id = text(e, "id");
        const std::string where = "package " + (id.empty() ? std::string("?") : id);
        if (!isValidPackageId(id)) errors.push_back(where + ": invalid id (lowercase letters, digits, '-', '_', dots between parts)");
        if (id.starts_with("me.")) errors.push_back(where + ": ids starting with \"me.\" are reserved for engine packages");
        if (!ids.insert(id).second) errors.push_back(where + ": listed twice");
        if (!previous.empty() && id < previous) errors.push_back(where + ": keep packages sorted by id (after " + previous + ")");
        previous = id;
        for (const char* key : {"displayName", "description", "author", "license", "repository"})
            if (text(e, key).empty()) errors.push_back(where + ": \"" + key + "\" is missing");
        if (!text(e, "repository").empty() && !https(text(e, "repository"))) errors.push_back(where + ": \"repository\" must be an https URL");
        if (!text(e, "documentation").empty() && !https(text(e, "documentation"))) errors.push_back(where + ": \"documentation\" must be an https URL");
        std::array<uint8_t, 32> key{};
        if (!parsePackagePublicKey(text(e, "publicKey"), key)) errors.push_back(where + ": \"publicKey\" must be \"ed25519:<64 hex digits>\"");
        auto versions = e.find("versions");
        if (versions == e.end() || !versions->is_array() || versions->empty()) {
            errors.push_back(where + ": \"versions\" must list at least one version");
            continue;
        }
        std::set<std::string> seen;
        for (const json& v : *versions) {
            const std::string version = v.is_object() ? text(v, "version") : "";
            const std::string vw = where + " " + (version.empty() ? std::string("?") : version);
            Version parsed;
            if (!Version::parse(version, parsed)) errors.push_back(vw + ": \"version\" must be major.minor.patch");
            if (!seen.insert(version).second) errors.push_back(vw + ": listed twice");
            if (!v.is_object()) continue;
            const std::string engine = text(v, "engine");
            if (engine.empty()) errors.push_back(vw + ": \"engine\" (the engine versions it works with, e.g. \"^0.5.0\") is missing");
            const std::string url = text(v, "url");
            if (!https(url) || !url.ends_with(".tar.gz")) errors.push_back(vw + ": \"url\" must be an https URL of a .tar.gz archive");
            // files come from the Releases of the package's own repository
            std::string repository = text(e, "repository");
            while (repository.ends_with("/")) repository.pop_back();
            if (repository.starts_with("https://github.com/") && !url.starts_with(repository + "/releases/download/"))
                errors.push_back(vw + ": \"url\" must be a release file of " + repository + " (" + repository + "/releases/download/...)");
            if (!isHex(text(v, "sha256"), 64)) errors.push_back(vw + ": \"sha256\" must be 64 lowercase hex digits");
        }
    }
    return errors;
}

}  // namespace me
