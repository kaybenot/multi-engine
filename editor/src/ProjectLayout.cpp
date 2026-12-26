#include "ProjectLayout.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <regex>

#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

std::string readAll(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

ScriptArea areaFromName(const std::string& name) {
    if (name == "Shared") return ScriptArea::Shared;
    if (name == "Server") return ScriptArea::Server;
    if (name == "Client") return ScriptArea::Client;
    if (name == "Editor") return ScriptArea::Editor;
    return ScriptArea::None;
}

bool under(const fs::path& path, const fs::path& folder) {
    const fs::path rel = path.lexically_normal().lexically_relative(folder.lexically_normal());
    return !rel.empty() && *rel.begin() != ".." && rel != ".";
}

std::vector<std::string> parts(const fs::path& rel) {
    std::vector<std::string> out;
    for (const auto& p : rel) out.push_back(pathToUtf8(p));
    return out;
}

bool isContent(AssetType t) {
    switch (t) {
        case AssetType::Model:
        case AssetType::Texture:
        case AssetType::Scene:
        case AssetType::Prefab:
        case AssetType::Audio:
        case AssetType::ShaderGraph:
        case AssetType::Material:
        case AssetType::Animation:
        case AssetType::AudioEvent:
        case AssetType::UiDocument:
        case AssetType::UiStyleSheet:
        case AssetType::Font:
        case AssetType::VolumeProfile:
        case AssetType::VisualEffect:
        case AssetType::Terrain:
        case AssetType::TerrainMaterial:
        case AssetType::Map:
        case AssetType::Foliage:
        case AssetType::Action:
        case AssetType::RenderTexture:
        case AssetType::SoftBody:
        case AssetType::Vegetation:
        case AssetType::VegetationMap:
        case AssetType::ReflectionProbe:
        case AssetType::LensFlare: return true;
        default: return false;
    }
}

bool skippedFolder(const std::string& name) {
    return name.empty() || name[0] == '.' || name == "Library" || name == "Builds" || name == "obj" || name == "bin" || name == "Saved" ||
           name == "Logs" || name == "ProjectSettings" || name == "Packages" || name == "node_modules" ||
           name == "Docs" || name == "Documentation";  // the project's documentation: screenshots are not game content
}

// A folder of its own .NET project (an account service, a tool): its C# and files are not the game's.
bool ownDotnetProject(const fs::path& dir) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec))
        if (entry.path().extension() == ".csproj" && entry.is_regular_file(ec)) return true;
    return false;
}

}  // namespace

const char* scriptAreaName(ScriptArea area) {
    switch (area) {
        case ScriptArea::Shared: return "Shared";
        case ScriptArea::Server: return "Server";
        case ScriptArea::Client: return "Client";
        case ScriptArea::Editor: return "Editor";
        default: return "";
    }
}

ScriptArea scriptAreaOf(const Project& project, const fs::path& path) {
    const fs::path p = path.lexically_normal();
    if (under(p, project.scriptsDir())) {
        const auto ps = parts(p.lexically_relative(project.scriptsDir().lexically_normal()));
        return ps.size() >= 2 ? areaFromName(ps[0]) : ScriptArea::None;  // a file directly in Scripts/ compiles nowhere
    }
    if (under(p, project.packagesDir())) {  // Packages/<id>/Scripts/<Area>/...
        const auto ps = parts(p.lexically_relative(project.packagesDir().lexically_normal()));
        return ps.size() >= 4 && ps[1] == "Scripts" ? areaFromName(ps[2]) : ScriptArea::None;
    }
    if (under(p, project.assetsDir() / "Samples")) {  // Samples/<package>/<sample>/Scripts/<Area>/...
        const auto ps = parts(p.lexically_relative((project.assetsDir() / "Samples").lexically_normal()));
        for (size_t i = 0; i + 2 < ps.size(); ++i)
            if (ps[i] == "Scripts") return areaFromName(ps[i + 1]);
    }
    return ScriptArea::None;
}

ScriptArea guessScriptArea(const std::string& code) {
    static const std::regex editor(R"(\bMultiEngine\.Editor\b|:\s*(EditorWindow|ComponentInspector)\b|\[(EditorWindow|MenuItem|ToolbarItem)\s*\()");
    static const std::regex server(R"(:\s*ServerSystem\b)");
    static const std::regex client(R"(:\s*ClientSystem\b)");
    static const std::regex shared(R"(\[(Component|Event|ServerRpc|ClientRpc)\b)");
    if (std::regex_search(code, editor) && code.find("[EditorTool") == std::string::npos) return ScriptArea::Editor;
    if (std::regex_search(code, server)) return ScriptArea::Server;
    if (std::regex_search(code, client)) return ScriptArea::Client;
    if (std::regex_search(code, shared)) return ScriptArea::Shared;
    return ScriptArea::None;
}

const char* assetFolderFor(AssetType type) {
    switch (type) {
        case AssetType::Model: return "Models";
        case AssetType::Texture:
        case AssetType::RenderTexture: return "Textures";
        case AssetType::SoftBody: return "Models";
        case AssetType::Scene: return "Scenes";
        case AssetType::Prefab: return "Prefabs";
        case AssetType::ShaderGraph: return "Shaders";
        case AssetType::Material: return "Materials";
        case AssetType::Animation: return "Animations";
        case AssetType::Text: return "Data";
        case AssetType::UiDocument:
        case AssetType::UiStyleSheet: return "UI";
        case AssetType::Font: return "Fonts";
        case AssetType::VolumeProfile: return "Volumes";
        case AssetType::VisualEffect: return "VFX";
        case AssetType::Terrain:
        case AssetType::TerrainMaterial:
        case AssetType::Vegetation:
        case AssetType::VegetationMap: return "Terrains";
        case AssetType::Map: return "Maps";
        case AssetType::Foliage: return "Foliage";
        case AssetType::Action: return "Actions";
        case AssetType::ReflectionProbe:
        case AssetType::LensFlare: return "Lighting";
        default: return "";
    }
}

bool isAudioType(AssetType type) { return type == AssetType::Audio || type == AssetType::AudioEvent; }

const char* audioFolderFor(AssetType type) { return type == AssetType::AudioEvent ? "Events" : "Sources"; }

std::string layoutProblem(const Project& project, const fs::path& file, const std::string* code, fs::path* suggested) {
    const fs::path p = file.lexically_normal();
    const std::string name = pathToUtf8(p.filename());
    if (p.extension() == ".cs") {
        const ScriptArea area = scriptAreaOf(project, p);
        const ScriptArea guess = code ? guessScriptArea(*code) : ScriptArea::None;
        // Packages and samples keep their own folders; the area is checked inside them too.
        const fs::path areaRoot = under(p, project.scriptsDir()) || area == ScriptArea::None ? project.scriptsDir() : fs::path();
        if (area == ScriptArea::None) {
            if (suggested) *suggested = project.scriptsDir() / scriptAreaName(guess == ScriptArea::None ? ScriptArea::Shared : guess) / name;
            return "C# compiles only inside Scripts/Shared, Scripts/Server, Scripts/Client or Scripts/Editor (never in Assets/): this file would not be part of the game.";
        }
        const char* why = nullptr;
        ScriptArea want = area;
        if (guess == ScriptArea::Server && area != ScriptArea::Server) want = guess, why = "a ServerSystem belongs in Scripts/Server (Game.Server).";
        else if (guess == ScriptArea::Client && area != ScriptArea::Client) want = guess, why = "a ClientSystem belongs in Scripts/Client (Game.Client).";
        else if (guess == ScriptArea::Editor && area != ScriptArea::Editor)
            want = guess, why = "editor code (MultiEngine.Editor: windows, menus, inspectors) belongs in Scripts/Editor (Game.Editor, never in game builds).";
        else if (guess == ScriptArea::Shared && area == ScriptArea::Editor)
            want = ScriptArea::Shared, why = "components, messages and events are game code: Scripts/Shared (or Server / Client for one side's data), not Scripts/Editor.";
        if (why) {
            if (suggested) {
                if (!areaRoot.empty()) *suggested = areaRoot / scriptAreaName(want) / name;
                else {  // inside a package / sample: swap the area folder
                    fs::path out;
                    bool swapped = false;
                    for (const auto& part : p) {
                        if (!swapped && areaFromName(pathToUtf8(part)) == area && pathToUtf8(out.filename()) == "Scripts") {
                            out /= scriptAreaName(want);
                            swapped = true;
                        } else {
                            out /= part;
                        }
                    }
                    *suggested = out;
                }
            }
            return std::string("Wrong folder: ") + why;
        }
        return {};
    }
    const AssetType type = AssetDatabase::typeFromExtension(p);
    if (!isContent(type) || under(p, project.packagesDir())) return {};
    if (isAudioType(type)) {
        if (under(p, project.audioDir())) return {};
        if (suggested) *suggested = project.audioDir() / audioFolderFor(type) / name;
        return "Sounds and audio events belong in Audio/ (the project's sound project: Audio/Sources, Audio/Events), not in Assets/: "
               "elsewhere the audio system does not find them.";
    }
    if (!under(p, project.assetsDir())) {
        if (suggested) *suggested = project.assetsDir() / assetFolderFor(type) / name;
        return "Content (scenes, prefabs, models, textures, materials, ...) belongs in Assets/: elsewhere it has no asset id and the game cannot load it.";
    }
    return {};
}

std::vector<LayoutIssue> checkProjectLayout(const Project& project) {
    std::vector<LayoutIssue> issues;
    std::error_code ec;
    auto checkFile = [&](const fs::path& file) {
        std::string code;
        const bool cs = file.extension() == ".cs";
        if (cs) code = readAll(file);
        fs::path suggested;
        std::string reason = layoutProblem(project, file, cs ? &code : nullptr, &suggested);
        if (!reason.empty()) {
            issues.push_back({file, suggested, std::move(reason), true});
            return;
        }
        // a suggestion: content lying directly in Assets/ goes into the folder of its kind
        const AssetType type = AssetDatabase::typeFromExtension(file);
        if (file.parent_path().lexically_normal() == project.assetsDir().lexically_normal() && isContent(type) && type != AssetType::Scene)
            issues.push_back({file, project.assetsDir() / assetFolderFor(type) / file.filename(),
                              std::string("Assets/ is easier to browse with files in folders by kind (Assets/") + assetFolderFor(type) + ").", false});
    };
    // the project's top folder (loose files) and Assets/, Scripts/ recursively
    for (const auto& entry : fs::directory_iterator(project.root, ec)) {
        const std::string n = pathToUtf8(entry.path().filename());
        if (entry.is_regular_file(ec)) {
            if (entry.path().extension() == ".cs" || isContent(AssetDatabase::typeFromExtension(entry.path()))) checkFile(entry.path());
            continue;
        }
        if (skippedFolder(n)) continue;
        // outside Assets/ and Scripts/ (whose Game.*.csproj are the game's), a folder with its own .csproj is another program
        const bool gameFolder = n == "Assets" || n == "Scripts";
        if (!gameFolder && ownDotnetProject(entry.path())) continue;
        for (fs::recursive_directory_iterator it(entry.path(), ec), end; it != end; it.increment(ec)) {
            if (ec) break;
            const std::string child = pathToUtf8(it->path().filename());
            if (it->is_directory(ec)) {
                if (child.empty() || child[0] == '.' || child == "obj" || child == "bin" || (!gameFolder && ownDotnetProject(it->path())))
                    it.disable_recursion_pending();
                continue;
            }
            if (it->path().extension() == ".meta") continue;
            if (it->path().extension() == ".cs" || isContent(AssetDatabase::typeFromExtension(it->path()))) checkFile(it->path());
        }
    }
    std::sort(issues.begin(), issues.end(), [](const LayoutIssue& a, const LayoutIssue& b) {
        return a.error != b.error ? a.error : a.file < b.file;
    });
    return issues;
}

bool ensureEditorScriptsProject(const fs::path& engineDir, const Project& project, std::string* error) {
    std::error_code ec;
    const fs::path folder = project.scriptsDir() / "Editor";
    const fs::path csproj = folder / "Game.Editor.csproj";
    if (!fs::exists(csproj, ec)) {
        std::string text = readAll(engineDir / "templates" / "project" / "Scripts" / "Editor" / "Game.Editor.csproj");
        if (text.empty()) {
            if (error) *error = "missing template Scripts/Editor/Game.Editor.csproj";
            return false;
        }
        // {{NAMESPACE}}: like the other projects of this project
        std::string ns;
        for (char ch : project.name)
            if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') ns += ch;
        if (ns.empty() || std::isdigit(static_cast<unsigned char>(ns[0]))) ns = "Game" + ns;
        for (size_t pos; (pos = text.find("{{NAMESPACE}}")) != std::string::npos;) text.replace(pos, 13, ns);
        fs::create_directories(folder, ec);
        std::ofstream out(csproj, std::ios::binary);
        out << text;
        if (!out) {
            if (error) *error = "cannot write " + pathToUtf8(csproj);
            return false;
        }
    }
    // the solution: add the project when it is missing
    const fs::path sln = project.solution();
    std::string text = readAll(sln);
    if (text.empty() || text.find("Game.Editor.csproj") != std::string::npos) return true;
    const std::string guid = "{8D4E1F6A-3B2C-4E5F-9A1B-" + std::string("2C3D4E5F6A7B") + "}";
    const bool crlf = text.find("\r\n") != std::string::npos;
    const std::string nl = crlf ? "\r\n" : "\n";
    const std::string projectLine = "Project(\"{9A19103F-16F7-4668-BE54-9A1E7A4F7556}\") = \"Game.Editor\", \"Scripts\\Editor\\Game.Editor.csproj\", \"" +
                                    guid + "\"" + nl + "EndProject" + nl;
    const size_t global = text.find("Global" + nl);
    if (global == std::string::npos) {
        if (error) *error = "unexpected solution file " + pathToUtf8(sln);
        return false;
    }
    text.insert(global, projectLine);
    const std::string marker = "GlobalSection(ProjectConfigurationPlatforms) = postSolution" + nl;
    const size_t configs = text.find(marker);
    if (configs != std::string::npos) {
        std::string lines;
        for (const char* cfg : {"Debug", "Release"})
            for (const char* what : {"ActiveCfg", "Build.0"})
                lines += "\t\t" + guid + "." + cfg + "|Any CPU." + what + " = " + cfg + "|Any CPU" + nl;
        text.insert(configs + marker.size(), lines);
    }
    std::ofstream out(sln, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

}  // namespace me::editor
