#pragma once
// Small OS helpers: start programs without blocking the editor, open the file manager,
// move files to the recycle bin, run a command and stream its output.
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace me::editor {

// Runs a shell command line without waiting (Windows: through cmd.exe, no console window).
void launchDetached(const std::string& commandLine);

// Opens Explorer / Finder / the file manager with the item selected.
void revealInFileManager(const std::filesystem::path& path);

// Opens a file with the program the OS associates with it.
void openWithDefaultApp(const std::filesystem::path& path);

// Opens a source file in the configured script editor (e.g. "code" = VS Code), with the
// project folder as the workspace; line > 0 jumps to that line. Empty command = OS default.
void openInScriptEditor(const std::string& editorCommand, const std::filesystem::path& projectRoot,
                        const std::filesystem::path& file, int line = 0, int column = 0);

// Moves a file or folder to the recycle bin (Windows); elsewhere deletes it.
bool moveToTrash(const std::filesystem::path& path, std::string* error = nullptr);

// Runs a program, calling onLine for every output line (stdout + stderr). Returns the exit code.
// Windows: started directly (no shell) — use "cmd.exe /d /s /c \"...\"" for shell syntax.
int runCaptured(const std::string& commandLine, const std::function<void(std::string_view)>& onLine);

// Quotes a path for a command line.
std::string quoted(const std::filesystem::path& path);

// A program started by the editor (game server / client) that it can watch and stop.
class ChildProcess {
public:
    ChildProcess() = default;
    ~ChildProcess();  // does not stop the process
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    // newConsole: give it its own console window (the server prints its log there).
    bool start(const std::filesystem::path& exe, const std::vector<std::string>& args, const std::filesystem::path& workingDir,
               bool newConsole, std::string* error = nullptr);
    bool running();
    int exitCode() const { return exitCode_; }
    void terminate();

private:
    void* handle_ = nullptr;  // HANDLE / pid
    int exitCode_ = 0;
};

// "2026-11-08 14:05" in local time (file times are not system_clock on every compiler).
std::string formatFileTime(std::filesystem::file_time_type time);

// UTF-8 <-> path (std::filesystem::u8path is deprecated in C++20).
inline std::filesystem::path pathFromUtf8(std::string_view text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
inline std::string pathToUtf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

}  // namespace me::editor
