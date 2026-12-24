// Package manifests against the code: every header a package includes must belong to the core, to the package
// itself or to a package its package.json names in "dependencies" / "optionalDependencies" (dependencies of
// those count too); files of its editor/ folder may also include what "editorDependencies" names. Run at every
// build (target me_check_dependencies) and as a test.
//
// Checked:
//   - #include "me/..." in packages/<id>/ (not in tests/, Samples~, Documentation~): the header's owner must be
//     allowed. The editor's API (editor/include) is allowed only in a package's editor/ folder.
//   - an include of another package's private header (a file of its src/ folder, reached through an extra
//     include directory): reported as "private".
//   - the core includes nothing but the core.
//   - cycles in the graph of dependencies and optional dependencies together: reported as "cycle"
//     (editor dependencies do not count: an editor library may use packages its runtime library does not).
//
// Known violations live in tests/dependency_exceptions.txt, one per line. A violation that is not on the list
// fails the build; so does a line of the list that no longer matches anything (delete it: the list only shrinks).
//
//   dependency_tests <source dir>            check
//   dependency_tests <source dir> --update   rewrite the list from the current state (review the diff)
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {

struct PackageInfo {
    std::string id;
    fs::path dir;
    std::set<std::string> deps, optional, editor;
};

struct Use {
    std::string file;  // relative to the source directory
    int line = 0;
    std::string header;
};

std::string slashes(const fs::path& p) { return p.generic_string(); }

bool isSource(const fs::path& p) {
    const std::string e = p.extension().string();
    return e == ".h" || e == ".hpp" || e == ".inl" || e == ".cpp" || e == ".c" || e == ".cc";
}

// Files of a folder, relative to it, without the folders nothing is compiled from.
std::vector<fs::path> sourcesOf(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory()) {
            if (name.empty() || name.back() == '~' || name == "bin" || name == "obj") it.disable_recursion_pending();
            continue;
        }
        if (isSource(it->path())) out.push_back(fs::relative(it->path(), dir));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// The includes of a file: (line, quoted?, path).
struct Include {
    int line;
    std::string path;
};
std::vector<Include> includesOf(const fs::path& file) {
    std::vector<Include> out;
    std::ifstream in(file);
    std::string text;
    for (int line = 1; std::getline(in, text); ++line) {
        size_t i = text.find_first_not_of(" \t");
        if (i == std::string::npos || text[i] != '#') continue;
        i = text.find_first_not_of(" \t", i + 1);
        if (i == std::string::npos || text.compare(i, 7, "include") != 0) continue;
        i = text.find_first_of("\"<", i + 7);
        if (i == std::string::npos) continue;
        const size_t end = text.find_first_of("\">", i + 1);
        if (end == std::string::npos) continue;
        out.push_back({line, text.substr(i + 1, end - i - 1)});
    }
    return out;
}

// Packages reachable from `from` through dependencies; `from`'s own optional dependencies count as a start too
// (and, for its editor code, its editor dependencies).
std::set<std::string> allowedOf(const std::map<std::string, PackageInfo>& packages, const PackageInfo& from, bool editorCode) {
    std::set<std::string> seen{from.id};
    std::vector<std::string> todo(from.deps.begin(), from.deps.end());
    todo.insert(todo.end(), from.optional.begin(), from.optional.end());
    if (editorCode) todo.insert(todo.end(), from.editor.begin(), from.editor.end());
    while (!todo.empty()) {
        const std::string id = todo.back();
        todo.pop_back();
        if (!seen.insert(id).second) continue;
        const auto it = packages.find(id);
        if (it != packages.end()) todo.insert(todo.end(), it->second.deps.begin(), it->second.deps.end());
    }
    return seen;
}

// Groups of packages that reach each other through dependencies and optional dependencies (Tarjan).
struct Cycles {
    const std::map<std::string, PackageInfo>& packages;
    std::map<std::string, int> index, low;
    std::vector<std::string> stack;
    std::set<std::string> onStack;
    std::vector<std::vector<std::string>> found;
    int next = 0;

    void visit(const std::string& id) {
        index[id] = low[id] = next++;
        stack.push_back(id);
        onStack.insert(id);
        const PackageInfo& p = packages.at(id);
        for (const auto* edges : {&p.deps, &p.optional})
            for (const std::string& to : *edges) {
                if (!packages.count(to)) continue;
                if (!index.count(to)) {
                    visit(to);
                    low[id] = std::min(low[id], low[to]);
                } else if (onStack.count(to)) {
                    low[id] = std::min(low[id], index[to]);
                }
            }
        if (low[id] != index[id]) return;
        std::vector<std::string> group;
        for (;;) {
            const std::string top = stack.back();
            stack.pop_back();
            onStack.erase(top);
            group.push_back(top);
            if (top == id) break;
        }
        if (group.size() > 1) {
            std::sort(group.begin(), group.end());
            found.push_back(group);
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: dependency_tests <source dir> [--update]\n");
        return 2;
    }
    const fs::path root = argv[1];
    const bool update = argc > 2 && std::string(argv[2]) == "--update";
    const fs::path listFile = root / "tests" / "dependency_exceptions.txt";

    // ---- packages
    std::map<std::string, PackageInfo> packages;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root / "packages", ec)) {
        const fs::path manifest = entry.path() / "package.json";
        if (!entry.is_directory() || !fs::exists(manifest)) continue;
        std::ifstream in(manifest);
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_discarded() || !j.contains("id")) {
            std::printf("dependency_tests: %s is not a package manifest\n", slashes(manifest).c_str());
            return 1;
        }
        PackageInfo p;
        p.id = j["id"].get<std::string>();
        p.dir = entry.path();
        if (j.contains("dependencies") && j["dependencies"].is_object())
            for (const auto& [k, v] : j["dependencies"].items()) p.deps.insert(k);
        if (j.contains("optionalDependencies") && j["optionalDependencies"].is_object())
            for (const auto& [k, v] : j["optionalDependencies"].items()) p.optional.insert(k);
        if (j.contains("editorDependencies") && j["editorDependencies"].is_object())
            for (const auto& [k, v] : j["editorDependencies"].items()) p.editor.insert(k);
        packages[p.id] = std::move(p);
    }
    if (packages.empty()) {
        std::printf("dependency_tests: no packages in %s\n", slashes(root / "packages").c_str());
        return 1;
    }

    // ---- samples: they are there, and what they switch on exists
    for (const auto& [id, p] : packages) {
        std::ifstream in(p.dir / "package.json");
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        for (const auto& sample : j.value("samples", nlohmann::json::array())) {
            const std::string path = sample.value("path", "");
            bool good = !path.empty() && fs::is_directory(p.dir / path);
            for (const auto& uses : sample.value("packages", nlohmann::json::array())) good = good && uses.is_string() && packages.contains(uses.get<std::string>());
            if (good) continue;
            std::printf("dependency_tests: %s: the sample %s has no folder or names a package that does not exist\n", id.c_str(), path.c_str());
            return 1;
        }
    }

    // ---- who owns which header
    std::map<std::string, std::string> publicOwner;                // "me/audio/AudioEngine.h" -> "me.audio"
    std::map<std::string, std::set<std::string>> privateOwners;    // "SceneRenderer.h" -> {"me.render.universal"}
    std::map<std::string, std::vector<fs::path>> files;            // package -> its sources, relative to its folder
    const auto addPublic = [&](const fs::path& include, const std::string& owner) {
        for (const fs::path& f : sourcesOf(include)) publicOwner.emplace(slashes(f), owner);
    };
    addPublic(root / "core" / "include", "core");
    addPublic(root / "editor" / "include", "editor");
    for (const auto& [id, p] : packages) {
        addPublic(p.dir / "include", id);
        files[id] = sourcesOf(p.dir);
        for (const fs::path& f : sourcesOf(p.dir / "src")) privateOwners[slashes(f)].insert(id);
    }

    // ---- violations: "from -> to" / "private from -> to" / "cycle a b", each with the places it comes from
    std::map<std::string, std::vector<Use>> violations;

    for (const auto& [id, p] : packages) {
        const std::set<std::string> allowedRuntime = allowedOf(packages, p, false), allowedEditor = allowedOf(packages, p, true);
        std::set<std::string> own;
        for (const fs::path& f : files[id]) own.insert(slashes(f));
        for (const fs::path& rel : files[id]) {
            const std::string first = rel.begin()->string();
            if (first == "tests") continue;
            const bool editorCode = first == "editor";
            const std::set<std::string>& allowed = editorCode ? allowedEditor : allowedRuntime;
            const fs::path file = p.dir / rel;
            for (const Include& inc : includesOf(file)) {
                const Use use{slashes(fs::relative(file, root)), inc.line, inc.path};
                if (const auto it = publicOwner.find(inc.path); it != publicOwner.end()) {
                    const std::string& owner = it->second;
                    if (owner == "core" || allowed.count(owner)) continue;
                    if (owner == "editor" && editorCode) continue;
                    violations[id + " -> " + owner].push_back(use);
                    continue;
                }
                // not a public header: this package's own file, or a private header of another package?
                if (fs::exists(file.parent_path() / inc.path)) continue;
                bool mine = false;
                for (const std::string& o : own)
                    if (o == inc.path || (o.size() > inc.path.size() && o.compare(o.size() - inc.path.size(), inc.path.size(), inc.path) == 0 &&
                                          o[o.size() - inc.path.size() - 1] == '/')) {
                        mine = true;
                        break;
                    }
                if (mine) continue;
                if (const auto it = privateOwners.find(inc.path); it != privateOwners.end())
                    for (const std::string& owner : it->second) violations["private " + id + " -> " + owner].push_back(use);
            }
        }
    }

    for (const fs::path& rel : sourcesOf(root / "core")) {
        const fs::path file = root / "core" / rel;
        for (const Include& inc : includesOf(file))
            if (const auto it = publicOwner.find(inc.path); it != publicOwner.end() && it->second != "core")
                violations["core -> " + it->second].push_back({slashes(fs::relative(file, root)), inc.line, inc.path});
    }

    Cycles cycles{packages};
    for (const auto& [id, p] : packages)
        if (!cycles.index.count(id)) cycles.visit(id);
    for (const auto& group : cycles.found) {
        std::string key = "cycle";
        for (const std::string& id : group) key += " " + id;
        violations[key];
    }

    // ---- the list of known violations
    if (update) {
        std::ofstream out(listFile, std::ios::binary);
        out << "# Known violations of the package manifests (tests/dependency_tests.cpp), one per line:\n"
               "#   <package> -> <package>           includes a header of a package its package.json does not name\n"
               "#   private <package> -> <package>   includes a private header (src/) of another package\n"
               "#   cycle <package> <package> ...    packages that depend on each other (optional dependencies count)\n"
               "# A new violation fails the build, and so does a line that matches nothing any more: fix the code or the\n"
               "# manifest and delete the line. Do not add lines: the list only shrinks.\n";
        for (const auto& [key, uses] : violations) out << key << "\n";
        std::printf("dependency_tests: %zu known violations written to %s\n", violations.size(), slashes(listFile).c_str());
        return 0;
    }

    std::set<std::string> known;
    {
        std::ifstream in(listFile);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (!line.empty() && line[0] != '#') known.insert(line);
        }
    }

    int failures = 0;
    for (const auto& [key, uses] : violations) {
        if (known.count(key)) continue;
        ++failures;
        std::printf("FAILED dependency: %s\n", key.c_str());
        for (size_t i = 0; i < uses.size() && i < 5; ++i)
            std::printf("    %s:%d: #include \"%s\"\n", uses[i].file.c_str(), uses[i].line, uses[i].header.c_str());
        if (uses.size() > 5) std::printf("    ... and %zu more\n", uses.size() - 5);
    }
    for (const std::string& key : known)
        if (!violations.count(key)) {
            ++failures;
            std::printf("FAILED dependency: \"%s\" is on the list of known violations but no longer happens: delete the line from tests/dependency_exceptions.txt\n",
                        key.c_str());
        }
    if (failures)
        std::printf("Package manifests and code disagree. Name the dependency in the package.json (\"dependencies\" or \"optionalDependencies\")\n"
                    "or remove the include; see the top of tests/dependency_tests.cpp.\n");
    std::printf("package dependencies: %zu packages, %zu known violations, %d failed\n", packages.size(), known.size(), failures);
    return failures == 0 ? 0 : 1;
}
