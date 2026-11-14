#include "ProjectTools.h"

#include <cctype>
#include <fstream>
#include <random>
#include <sstream>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/maps/Maps.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

bool readText(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool writeText(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

void replaceAll(std::string& text, std::string_view from, std::string_view to) {
    for (size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size()) text.replace(pos, from.size(), to);
}

std::string newGuid() {
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t a = rng(), b = rng();
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%08X-%04X-%04X-%04X-%012llX", static_cast<unsigned>(a >> 32), static_cast<unsigned>((a >> 16) & 0xFFFF),
                  static_cast<unsigned>(a & 0xFFFF), static_cast<unsigned>(b >> 48),
                  static_cast<unsigned long long>(b & 0xFFFFFFFFFFFFull));
    return buf;
}

std::string makeSolution() {
    struct P {
        const char* name;
        const char* path;
        std::string guid;
    } projects[] = {{"Game.Shared", "Scripts\\Shared\\Game.Shared.csproj", newGuid()},
                    {"Game.Server", "Scripts\\Server\\Game.Server.csproj", newGuid()},
                    {"Game.Client", "Scripts\\Client\\Game.Client.csproj", newGuid()},
                    {"Game.Editor", "Scripts\\Editor\\Game.Editor.csproj", newGuid()}};
    std::string s =
        "\r\nMicrosoft Visual Studio Solution File, Format Version 12.00\r\n# Visual Studio Version 17\r\n"
        "VisualStudioVersion = 17.0.31903.59\r\nMinimumVisualStudioVersion = 10.0.40219.1\r\n";
    for (const auto& p : projects)
        s += std::string("Project(\"{9A19103F-16F7-4668-BE54-9A1E7A4F7556}\") = \"") + p.name + "\", \"" + p.path + "\", \"{" +
             p.guid + "}\"\r\nEndProject\r\n";
    s += "Global\r\n\tGlobalSection(SolutionConfigurationPlatforms) = preSolution\r\n"
         "\t\tDebug|Any CPU = Debug|Any CPU\r\n\t\tRelease|Any CPU = Release|Any CPU\r\n\tEndGlobalSection\r\n"
         "\tGlobalSection(ProjectConfigurationPlatforms) = postSolution\r\n";
    for (const auto& p : projects)
        for (const char* cfg : {"Debug", "Release"})
            for (const char* what : {"ActiveCfg", "Build.0"})
                s += "\t\t{" + p.guid + "}." + cfg + "|Any CPU." + what + " = " + cfg + "|Any CPU\r\n";
    s += "\tEndGlobalSection\r\nEndGlobal\r\n";
    return s;
}

bool isTextTemplate(const fs::path& p) {
    std::string ext = p.extension().string();
    return ext == ".cs" || ext == ".csproj" || ext == ".props" || ext == ".scene" || ext == ".prefab" || ext == ".txt" ||
           ext == ".json" || ext == ".md";
}

}  // namespace

std::string toIdentifier(std::string_view text) {
    std::string out;
    bool upper = true;
    for (char ch : text) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '_') {
            out += upper ? static_cast<char>(std::toupper(c)) : static_cast<char>(c);
            upper = false;
        } else {
            upper = true;  // "my game" -> "MyGame"
        }
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) out = "Game" + out;
    return out;
}

bool isIdentifier(std::string_view text) {
    if (text.empty() || std::isdigit(static_cast<unsigned char>(text[0]))) return false;
    for (char ch : text) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

bool createProject(const fs::path& engineDir, const fs::path& parentFolder, const std::string& name, Project& out,
                   std::string* error) {
    const fs::path templ = engineDir / "templates" / "project";
    const fs::path root = parentFolder / name;
    std::error_code ec;
    if (name.empty()) {
        if (error) *error = "empty project name";
        return false;
    }
    if (!fs::is_directory(templ, ec)) {
        if (error) *error = "template not found: " + templ.string();
        return false;
    }
    if (fs::exists(root, ec) && !fs::is_empty(root, ec)) {
        if (error) *error = "folder is not empty: " + root.string();
        return false;
    }
    const std::string ns = toIdentifier(name);

    for (auto it = fs::recursive_directory_iterator(templ, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(templ);
        fs::path target = root / rel;
        if (rel == "gitignore.txt") target = root / ".gitignore";
        if (rel == "gitattributes.txt") target = root / ".gitattributes";
        if (it->is_directory()) {
            fs::create_directories(target, ec);
            continue;
        }
        if (!isTextTemplate(it->path())) {
            fs::create_directories(target.parent_path(), ec);
            fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
            continue;
        }
        std::string text;
        if (!readText(it->path(), text)) continue;
        replaceAll(text, "{{NAME}}", name);
        replaceAll(text, "{{NAMESPACE}}", ns);
        if (!writeText(target, text)) {
            if (error) *error = "cannot write " + target.string();
            return false;
        }
    }
    if (ec) {
        if (error) *error = ec.message();
        return false;
    }
    writeText(root / (name + ".sln"), makeSolution());
    fs::create_directories(root / "Assets" / "Models", ec);
    fs::create_directories(root / "Assets" / "Prefabs", ec);

    out = Project{};
    out.name = name;
    out.root = root;
    // The default map: the template's main scene, one world shared by everybody.
    const AssetId mapId = AssetDatabase::newId();
    const fs::path mapFile = root / "Assets" / "Maps" / "Main.map";
    fs::create_directories(mapFile.parent_path(), ec);
    if (!MapDefinition::fromScene("Main", "Assets/Scenes/Main.scene").save(mapFile, error) ||
        !scene::writeJson(fs::path(mapFile) += ".meta", nlohmann::json{{"guid", AssetDatabase::idToString(mapId)}, {"type", AssetDatabase::typeName(AssetType::Map)}}, error))
        return false;
    MapSettings maps;
    maps.maps = {mapId};
    maps.defaultMap = mapId;
    out.settings.set(maps);
    // ProjectSettings/: defaults, so the files are there to look at and commit
    return out.save(error) && out.saveSettings(error);
}

std::vector<fs::path> writeAiGuide(const fs::path& engineDir, const fs::path& projectRoot, const std::string& projectName, std::string* error) {
    std::vector<fs::path> written;
    std::error_code ec;
    for (const char* name : {"AGENTS.md", "CLAUDE.md"}) {
        const fs::path target = projectRoot / name;
        if (fs::exists(target, ec)) continue;
        std::string text;
        if (!readText(engineDir / "templates" / "project" / name, text)) {
            if (error) *error = "template not found: " + (engineDir / "templates" / "project" / name).string();
            return written;
        }
        replaceAll(text, "{{NAME}}", projectName);
        replaceAll(text, "{{NAMESPACE}}", toIdentifier(projectName));
        if (!writeText(target, text)) {
            if (error) *error = "cannot write " + target.string();
            return written;
        }
        written.push_back(target);
    }
    return written;
}

const char* scriptKindName(ScriptKind kind) {
    switch (kind) {
        case ScriptKind::Component: return "C# Component";
        case ScriptKind::ServerSystem: return "C# Server System";
        case ScriptKind::ClientSystem: return "C# Client System";
        case ScriptKind::Event: return "C# Event";
        case ScriptKind::EditorWindow: return "C# Editor Window";
        case ScriptKind::Inspector: return "C# Component Inspector";
        default: return "C# Message (RPC)";
    }
}

namespace {
const char* templateFile(ScriptKind kind) {
    switch (kind) {
        case ScriptKind::Component: return "Component.cs";
        case ScriptKind::ServerSystem: return "ServerSystem.cs";
        case ScriptKind::ClientSystem: return "ClientSystem.cs";
        case ScriptKind::Event: return "Event.cs";
        case ScriptKind::EditorWindow: return "EditorWindow.cs";
        case ScriptKind::Inspector: return "Inspector.cs";
        default: return "Message.cs";
    }
}

// "Shared", "Server", "Client" or "" for a folder inside Scripts/.
std::string scriptArea(const Project& project, const fs::path& folder) {
    fs::path rel = folder.lexically_normal().lexically_relative(project.scriptsDir().lexically_normal());
    if (rel.empty() || *rel.begin() == "..") return {};
    std::string first = rel.begin()->string();
    return (first == "Shared" || first == "Server" || first == "Client" || first == "Editor") ? first : std::string();
}
}  // namespace

fs::path scriptFolderFor(const Project& project, ScriptKind kind, const fs::path& preferred) {
    const std::string area = scriptArea(project, preferred);
    switch (kind) {
        case ScriptKind::Component:
            return (area == "Shared" || area == "Server") ? preferred : project.scriptsDir() / "Shared";
        case ScriptKind::ServerSystem: return area == "Server" ? preferred : project.scriptsDir() / "Server";
        case ScriptKind::ClientSystem: return area == "Client" ? preferred : project.scriptsDir() / "Client";
        case ScriptKind::Event: return area.empty() || area == "Editor" ? project.scriptsDir() / "Shared" : preferred;  // any side
        case ScriptKind::EditorWindow:
        case ScriptKind::Inspector: return area == "Editor" ? preferred : project.scriptsDir() / "Editor";
        default: return area == "Shared" ? preferred : project.scriptsDir() / "Shared";
    }
}

std::string scriptNamespace(const Project& project, const fs::path& folder) {
    std::string ns = toIdentifier(project.name);
    std::string area = scriptArea(project, folder);
    if (area == "Server" || area == "Client" || area == "Editor") ns += "." + area;
    return ns;
}

bool createScript(const fs::path& engineDir, const Project& project, ScriptKind kind, const fs::path& folder,
                  const std::string& className, fs::path* created, std::string* error) {
    if (!isIdentifier(className)) {
        if (error) *error = "not a valid C# name: " + className;
        return false;
    }
    fs::path target = folder / (className + ".cs");
    std::error_code ec;
    if (fs::exists(target, ec)) {
        if (error) *error = "file already exists: " + target.string();
        return false;
    }
    std::string text;
    if (!readText(engineDir / "templates" / "scripts" / templateFile(kind), text)) {
        if (error) *error = "missing template " + std::string(templateFile(kind));
        return false;
    }
    replaceAll(text, "{{NAME}}", className);
    replaceAll(text, "{{NAMESPACE}}", scriptNamespace(project, folder));
    if (!writeText(target, text)) {
        if (error) *error = "cannot write " + target.string();
        return false;
    }
    if (created) *created = target;
    return true;
}

fs::path uniquePath(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / (stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / (stem + " " + std::to_string(i) + extension);
    return p;
}

}  // namespace me::editor
