// The editor's look comes from its theme and its widgets: colors from ui::color(Role) (me/editor/Colors.h),
// buttons from ui::button and the toolbar widgets (me/editor/EditorUi.h). Code written before that still has
// colors typed in as IM_COL32(...) and raw ImGui::Button calls; this check keeps their number from growing.
// Run at every build (target me_check_editor_style) and as a test.
//
// Counted per file of editor/ and packages/<id>/editor/ (.cpp, .h; comments left out):
//   IM_COL32(            a color that ignores the theme
//   ImGui::Button(, ImGui::SmallButton(     a button that is not one of the editor's widgets
// The numbers known today are in tests/editor_style_baseline.txt (file, colors, buttons). A file with more than
// its line says, or a new file with any, fails the build: use ui::color / ui::button. A file with fewer fails
// too, until the list is updated: the numbers only go down.
//
//   editor_style_tests <source dir>            check
//   editor_style_tests <source dir> --update   rewrite the list from the current state (it never raises a number)
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Counts {
    int colors = 0;
    int buttons = 0;
    bool operator==(const Counts& o) const { return colors == o.colors && buttons == o.buttons; }
};

std::string slashes(const fs::path& p) {
    std::string s = p.generic_string();
    return s;
}

int occurrences(const std::string& text, const std::string& what) {
    int n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
    return n;
}

// The file without its comments (a color in a comment is not a color).
std::string withoutComments(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool line = false, block = false, string = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i], next = i + 1 < text.size() ? text[i + 1] : '\0';
        if (line) {
            if (c == '\n') {
                line = false;
                out += c;
            }
        } else if (block) {
            if (c == '*' && next == '/') {
                block = false;
                ++i;
            }
        } else if (string) {
            out += c;
            if (c == '\\' && next) out += text[++i];
            else if (c == '"') string = false;
        } else if (c == '/' && next == '/') {
            line = true;
            ++i;
        } else if (c == '/' && next == '*') {
            block = true;
            ++i;
        } else {
            if (c == '"') string = true;
            out += c;
        }
    }
    return out;
}

Counts countFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string code = withoutComments(buffer.str());
    Counts c;
    c.colors = occurrences(code, "IM_COL32(");
    c.buttons = occurrences(code, "ImGui::Button(") + occurrences(code, "ImGui::SmallButton(");
    return c;
}

void scan(const fs::path& root, const fs::path& dir, std::map<std::string, Counts>& out) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string ext = entry.path().extension().string();
        if (ext != ".cpp" && ext != ".h") continue;
        const Counts c = countFile(entry.path());
        if (c.colors || c.buttons) out[slashes(fs::relative(entry.path(), root))] = c;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: editor_style_tests <source dir> [--update]\n");
        return 2;
    }
    const fs::path root = argv[1];
    const bool update = argc > 2 && std::string(argv[2]) == "--update";
    const fs::path listFile = root / "tests" / "editor_style_baseline.txt";

    std::map<std::string, Counts> now;
    scan(root, root / "editor", now);
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root / "packages", ec))
        if (entry.is_directory()) scan(root, entry.path() / "editor", now);

    std::map<std::string, Counts> known;
    std::vector<std::string> header;
    bool haveList = false;
    {
        std::ifstream in(listFile);
        haveList = static_cast<bool>(in);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') {
                if (known.empty()) header.push_back(line);
                continue;
            }
            std::istringstream fields(line);
            std::string file;
            Counts c;
            if (fields >> file >> c.colors >> c.buttons) known[file] = c;
        }
    }

    if (update) {
        std::ofstream out(listFile, std::ios::binary);
        if (header.empty()) {
            header = {"# Colors typed in as IM_COL32 and raw ImGui buttons in editor code (tests/editor_style_tests.cpp):",
                      "#   <file> <IM_COL32 count> <ImGui::Button / SmallButton count>",
                      "# A file may not have more than its line says, a file without a line may have none: use ui::color(Role)",
                      "# (me/editor/Colors.h) and ui::button (me/editor/EditorUi.h). When a file has fewer, run",
                      "# editor_style_tests <source dir> --update: the numbers only go down.", "#"};
        }
        for (const std::string& h : header) out << h << "\n";
        int raised = 0;
        for (const auto& [file, c] : now) {
            Counts write = c;
            if (haveList) {  // an update never makes room for new ones
                const auto it = known.find(file);
                const Counts limit = it == known.end() ? Counts{} : it->second;
                if (c.colors > limit.colors || c.buttons > limit.buttons) {
                    std::printf("editor style: %s has %d colors, %d buttons (the list allows %d, %d): not raised\n", file.c_str(), c.colors, c.buttons,
                                limit.colors, limit.buttons);
                    ++raised;
                    write.colors = std::min(c.colors, limit.colors);
                    write.buttons = std::min(c.buttons, limit.buttons);
                    if (!write.colors && !write.buttons) continue;
                }
            }
            out << file << " " << write.colors << " " << write.buttons << "\n";
        }
        std::printf("editor style: wrote %s (%zu files)\n", slashes(listFile).c_str(), now.size());
        return raised ? 1 : 0;
    }

    int failed = 0, colors = 0, buttons = 0;
    for (const auto& [file, c] : now) {
        colors += c.colors;
        buttons += c.buttons;
        const auto it = known.find(file);
        const Counts limit = it == known.end() ? Counts{} : it->second;
        if (c.colors > limit.colors) {
            std::printf("%s: %d colors typed in as IM_COL32 (%d allowed): use ui::color(Role) (me/editor/Colors.h)\n", file.c_str(), c.colors, limit.colors);
            ++failed;
        }
        if (c.buttons > limit.buttons) {
            std::printf("%s: %d raw ImGui buttons (%d allowed): use ui::button or the toolbar widgets (me/editor/EditorUi.h)\n", file.c_str(), c.buttons,
                        limit.buttons);
            ++failed;
        }
        if (c.colors < limit.colors || c.buttons < limit.buttons) {
            std::printf("%s: fewer than tests/editor_style_baseline.txt says (%d, %d; now %d, %d): run editor_style_tests <source dir> --update\n",
                        file.c_str(), limit.colors, limit.buttons, c.colors, c.buttons);
            ++failed;
        }
    }
    for (const auto& [file, c] : known)
        if (!now.count(file)) {
            std::printf("%s: listed in tests/editor_style_baseline.txt but has none any more (or is gone): run editor_style_tests <source dir> --update\n",
                        file.c_str());
            ++failed;
        }
    std::printf("editor style: %d colors typed in, %d raw buttons in %zu files, %d failed\n", colors, buttons, now.size(), failed);
    return failed ? 1 : 0;
}
