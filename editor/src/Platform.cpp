#include "me/editor/Platform.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstdlib>

#include "me/core/Log.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace me::editor {
namespace fs = std::filesystem;

std::string quoted(const fs::path& path) {
    const std::u8string u8 = path.u8string();
    return "\"" + std::string(reinterpret_cast<const char*>(u8.c_str()), u8.size()) + "\"";
}

#ifdef _WIN32
namespace {
std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}
}  // namespace

void launchDetached(const std::string& commandLine) {
    std::wstring cmd = L"cmd.exe /d /s /c \"" + widen(commandLine) + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        logError("cannot start: {}", commandLine);
    }
}

void revealInFileManager(const fs::path& path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) launchDetached("explorer " + quoted(path.lexically_normal().make_preferred()));
    else launchDetached("explorer /select," + quoted(path.lexically_normal().make_preferred()));
}

void openWithDefaultApp(const fs::path& path) { launchDetached("start \"\" " + quoted(path.lexically_normal().make_preferred())); }

bool moveToTrash(const fs::path& path, std::string* error) {
    // SHFileOperation wants a double-null-terminated list of absolute paths.
    std::wstring from = fs::absolute(path).lexically_normal().make_preferred().wstring();
    from.push_back(L'\0');
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    int rc = SHFileOperationW(&op);
    if (rc != 0 || op.fAnyOperationsAborted) {
        if (error) *error = "SHFileOperation failed (" + std::to_string(rc) + ")";
        return false;
    }
    return true;
}

int runCaptured(const std::string& commandLine, const std::function<void(std::string_view)>& onLine) {
    // CreateProcess + pipe instead of _popen: the command line goes to the program as it is
    // (no cmd.exe in between to mangle quotes and %), and no console window flashes up.
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return -1;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = widen(commandLine);
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!ok) {
        CloseHandle(readPipe);
        onLine("cannot start: " + commandLine);
        return -1;
    }
    std::string pending;
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
        pending.append(buffer, got);
        for (size_t nl; (nl = pending.find('\n')) != std::string::npos;) {
            std::string_view line(pending.data(), nl);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            onLine(line);
            pending.erase(0, nl + 1);
        }
    }
    if (!pending.empty()) onLine(pending);
    CloseHandle(readPipe);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}


ChildProcess::~ChildProcess() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
}

bool ChildProcess::start(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workingDir, bool newConsole,
                         std::string* error) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    for (const auto& a : args) cmd += L" \"" + widen(a) + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring dir = workingDir.wstring();
    if (!CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, FALSE, newConsole ? CREATE_NEW_CONSOLE : 0, nullptr,
                        dir.c_str(), &si, &pi)) {
        if (error) *error = "CreateProcess failed (" + std::to_string(GetLastError()) + ")";
        return false;
    }
    CloseHandle(pi.hThread);
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = pi.hProcess;
    return true;
}

bool ChildProcess::running() {
    if (!handle_) return false;
    if (WaitForSingleObject(static_cast<HANDLE>(handle_), 0) == WAIT_TIMEOUT) return true;
    DWORD code = 0;
    GetExitCodeProcess(static_cast<HANDLE>(handle_), &code);
    exitCode_ = static_cast<int>(code);
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
    return false;
}

void ChildProcess::terminate() {
    if (handle_ && running()) TerminateProcess(static_cast<HANDLE>(handle_), 1);
}

#else  // ---------------------------------------------------------------- Linux / macOS

void launchDetached(const std::string& commandLine) {
    std::string cmd = "(" + commandLine + ") >/dev/null 2>&1 &";
    if (std::system(cmd.c_str()) != 0) logError("cannot start: {}", commandLine);
}

void revealInFileManager(const fs::path& path) {
#ifdef __APPLE__
    launchDetached("open -R " + quoted(path));
#else
    std::error_code ec;
    launchDetached("xdg-open " + quoted(fs::is_directory(path, ec) ? path : path.parent_path()));
#endif
}

void openWithDefaultApp(const fs::path& path) {
#ifdef __APPLE__
    launchDetached("open " + quoted(path));
#else
    launchDetached("xdg-open " + quoted(path));
#endif
}

bool moveToTrash(const fs::path& path, std::string* error) {
    std::error_code ec;
    fs::remove_all(path, ec);
    if (ec && error) *error = ec.message();
    return !ec;
}

int runCaptured(const std::string& commandLine, const std::function<void(std::string_view)>& onLine) {
    FILE* pipe = popen((commandLine + " 2>&1").c_str(), "r");
    if (!pipe) return -1;
    char line[2048];
    while (std::fgets(line, sizeof(line), pipe)) {
        std::string_view text(line);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
        onLine(text);
    }
    return pclose(pipe);
}
ChildProcess::~ChildProcess() = default;

bool ChildProcess::start(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workingDir, bool,
                         std::string* error) {
    pid_t pid = fork();
    if (pid < 0) {
        if (error) *error = "fork failed";
        return false;
    }
    if (pid == 0) {
        if (chdir(workingDir.c_str()) != 0) _exit(127);
        std::vector<char*> argv;
        std::string program = exe.string();
        argv.push_back(program.data());
        std::vector<std::string> copy = args;
        for (auto& a : copy) argv.push_back(a.data());
        argv.push_back(nullptr);
        execv(program.c_str(), argv.data());
        _exit(127);
    }
    handle_ = reinterpret_cast<void*>(static_cast<intptr_t>(pid));
    return true;
}

bool ChildProcess::running() {
    if (!handle_) return false;
    int status = 0;
    pid_t pid = static_cast<pid_t>(reinterpret_cast<intptr_t>(handle_));
    if (waitpid(pid, &status, WNOHANG) == 0) return true;
    exitCode_ = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    handle_ = nullptr;
    return false;
}

void ChildProcess::terminate() {
    if (handle_ && running()) kill(static_cast<pid_t>(reinterpret_cast<intptr_t>(handle_)), SIGTERM);
}
#endif

std::string formatFileTime(fs::file_time_type time) {
    // portable conversion: shift by the current offset between the two clocks
    auto sys = std::chrono::system_clock::now() +
               std::chrono::duration_cast<std::chrono::system_clock::duration>(time - fs::file_time_type::clock::now());
    std::time_t t = std::chrono::system_clock::to_time_t(sys);
    char text[32] = {};
    if (std::tm* local = std::localtime(&t)) std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", local);
    return text;
}

void openInScriptEditor(const std::string& editorCommand, const fs::path& projectRoot, const fs::path& file, int line,
                        int column) {
    if (editorCommand.empty()) {
        openWithDefaultApp(file);
        return;
    }
    // VS Code style arguments (also understood by Cursor/VSCodium): <folder> -g <file>:<line>:<col>
    std::string target = quoted(file);
    if (line > 0) {
        const std::u8string u8 = file.u8string();
        target = "\"" + std::string(reinterpret_cast<const char*>(u8.c_str()), u8.size()) + ":" + std::to_string(line) +
                 (column > 0 ? ":" + std::to_string(column) : "") + "\"";
    }
    launchDetached(editorCommand + " " + quoted(projectRoot) + " -g " + target);
}

}  // namespace me::editor
