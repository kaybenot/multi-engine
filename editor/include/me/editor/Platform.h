#pragma once
// Small OS helpers: start programs without blocking the editor, open the file manager,
// move files to the recycle bin, run a command and stream its output.
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace me::editor {

// Runs a shell command line without waiting (Windows: through cmd.exe, no console window).
void launchDetached(const std::string& commandLine);

// ---- the editor in the background (docs/design/agent-mode.md)
// While blocked, programs with a window of their own are not started: the browser (openUrl), Explorer
// (revealInFileManager), the default app (openWithDefaultApp) and the external code editor (openInScriptEditor).
// `report` hears what was not opened (the agent's tool answer says it), on the calling thread.
void setExternalWindowsBlocked(bool blocked, std::function<void(const std::string& what)> report = {});
bool externalWindowsBlocked();
// The process works in the background: below-normal priority (child processes started from now on inherit it:
// script builds, shader compilers, game servers and clients) and, with eco, EcoQoS (Windows 11: efficient cores,
// lower clocks). No-op elsewhere.
void lowerProcessPriority(bool eco);
// No error message boxes of the OS or the C runtime (a failed assert, a crash, a missing drive): they go to stderr and
// the crash report instead of waiting for a click nobody makes (the background). No-op elsewhere.
void suppressErrorDialogs();
// Sets an environment variable of this process (inherited by every child process).
void setEnvironment(const char* name, const char* value);
// The id of this process.
int currentProcessId();
// Whether a process with this id runs (a stale lock or discovery file).
bool processRunning(int pid);

// Opens Explorer / Finder / the file manager with the item selected.
void revealInFileManager(const std::filesystem::path& path);

// Opens a file with the program the OS associates with it.
void openWithDefaultApp(const std::filesystem::path& path);

// Opens a source file in the configured script editor (e.g. "code" = VS Code), with the
// project folder as the workspace; line > 0 jumps to that line. Empty command = OS default.
void openInScriptEditor(const std::string& editorCommand, const std::filesystem::path& projectRoot,
                        const std::filesystem::path& file, int line = 0, int column = 0);

// Moves a file or folder to the recycle bin (Windows), the Trash (macOS) or the desktop's trash (Linux: the
// freedesktop.org home trash, else `gio trash`). False (and nothing deleted) when there is no trash for it.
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
    // onLine (not empty): no window at all; stdout + stderr come line by line to onLine, on a thread of their own, until
    // the process ends (the background, docs/design/agent-mode.md).
    bool start(const std::filesystem::path& exe, const std::vector<std::string>& args, const std::filesystem::path& workingDir,
               bool newConsole, std::string* error = nullptr, std::function<void(std::string_view)> onLine = {});
    bool running();
    int exitCode() const { return exitCode_; }
    void terminate();

private:
    void* handle_ = nullptr;  // HANDLE / pid
    int exitCode_ = 0;
};

// A program whose stdin / stdout / stderr are connected to the editor through pipes (the C#
// language server). Reads block, so they belong on a thread of their own; write() is meant for
// one thread at a time.
class PipeProcess {
public:
    PipeProcess() = default;
    ~PipeProcess();  // terminates the process if it still runs
    PipeProcess(const PipeProcess&) = delete;
    PipeProcess& operator=(const PipeProcess&) = delete;

    // program: a path, or a name looked up in PATH ("dotnet"). No window is shown.
    bool start(const std::string& program, const std::vector<std::string>& args, const std::filesystem::path& workingDir,
               std::string* error = nullptr);
    // Blocking; the number of bytes read, 0 when the process is gone (or the pipe was closed).
    size_t readOutput(char* buffer, size_t size);
    size_t readError(char* buffer, size_t size);
    bool write(const void* data, size_t size);
    void closeInput();
    bool running();
    void terminate();
    // Waits up to `milliseconds` for the process to exit by itself; true if it did.
    bool wait(int milliseconds);

private:
    void closeAll();
#ifdef _WIN32
    void* process_ = nullptr;
    void* input_ = nullptr;   // our end of its stdin
    void* output_ = nullptr;  // our end of its stdout
    void* error_ = nullptr;   // our end of its stderr
#else
    int pid_ = 0;
    int input_ = -1, output_ = -1, error_ = -1;
#endif
};

// An exclusive lock on a file while it is held (an editor's open project: Library/editor.lock). The OS releases it when
// the process ends, also after a crash, so a stale file never blocks. The file holds `contents` (who has it) for the
// next one who tries.
class FileLock {
public:
    FileLock() = default;
    ~FileLock() { release(); }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    // False when another process holds it: `holder` gets what that one wrote (may be empty while it writes).
    bool acquire(const std::filesystem::path& file, const std::string& contents, std::string* holder = nullptr);
    void release();
    bool held() const;
    const std::filesystem::path& file() const { return file_; }
    void swap(FileLock& other) noexcept {
        std::swap(file_, other.file_);
#ifdef _WIN32
        std::swap(handle_, other.handle_);
#else
        std::swap(fd_, other.fd_);
#endif
    }

private:
    std::filesystem::path file_;
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// Tells when a file or folder was added, removed or renamed in a folder or anywhere below it, without reading
// anything: the file system's change notifications (Windows). Elsewhere nothing is watched (watching() is false) and
// callers read by age instead. changed() is cheap enough to ask every frame.
class FolderWatch {
public:
    FolderWatch() = default;
    ~FolderWatch() { stop(); }
    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;

    // Watches this folder instead of the one before (the same folder again: nothing happens).
    void watch(const std::filesystem::path& folder);
    void stop();
    bool watching() const { return handle_ != nullptr; }
    // True once after a change (or a burst of changes) since the last call.
    bool changed();

private:
    std::filesystem::path folder_;
    void* handle_ = nullptr;  // change notification handle (Windows)
};

// Opens a URL (https://... or file:///...#anchor) in the default browser. The anchor of a local
// file survives (Windows drops it when a file URL is passed to the shell directly).
void openUrl(const std::string& url);

// The folder of an installed engine (cmake --install, deploy.bat): <engine>/bin holds editor.exe
// next to shaders/, managed/ and slang/, and <engine>/cmake/MultiEngineConfig.cmake marks it.
// Empty when the editor runs from a build of the source checkout (paths baked in at build time).
std::filesystem::path installedEngineDir();

// "2026-11-08 14:05" in local time (file times are not system_clock on every compiler).
std::string formatFileTime(std::filesystem::file_time_type time);

// When a project last changed (the hub's "Modified"): the newest file of its .meproject, ProjectSettings/, Assets/,
// Scripts/, Audio/ and Packages/. What the engine or the game makes (Library/, Builds/, Saved/) does not count.
std::filesystem::file_time_type projectLastChange(const std::filesystem::path& projectFile);

// UTF-8 <-> path (std::filesystem::u8path is deprecated in C++20).
inline std::filesystem::path pathFromUtf8(std::string_view text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
inline std::string pathToUtf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

}  // namespace me::editor
