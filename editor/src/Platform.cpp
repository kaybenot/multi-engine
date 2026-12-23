#include "me/editor/Platform.h"

#include <cerrno>
#include <chrono>
#include <thread>
#include <cstdio>
#include <ctime>
#include <cstdlib>

#include "me/core/Log.h"
#include "me/packages/Package.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <crtdbg.h>
#else
#include <cctype>
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#endif

namespace me::editor {
namespace fs = std::filesystem;

namespace {
bool g_externalBlocked = false;
std::function<void(const std::string&)> g_externalReport;
// false (and the report) when windows of other programs may not open now
bool allowExternalWindow(const std::string& what) {
    if (!g_externalBlocked) return true;
    logInfo("background mode: not opened: {}", what);
    if (g_externalReport) g_externalReport(what);
    return false;
}
}  // namespace

void setExternalWindowsBlocked(bool blocked, std::function<void(const std::string& what)> report) {
    g_externalBlocked = blocked;
    g_externalReport = std::move(report);
}

bool externalWindowsBlocked() { return g_externalBlocked; }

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
    if (!allowExternalWindow("Explorer at " + pathToUtf8(path))) return;
    std::error_code ec;
    if (fs::is_directory(path, ec)) launchDetached("explorer " + quoted(path.lexically_normal().make_preferred()));
    else launchDetached("explorer /select," + quoted(path.lexically_normal().make_preferred()));
}

void openWithDefaultApp(const fs::path& path) {
    if (!allowExternalWindow("the default program for " + pathToUtf8(path))) return;
    launchDetached("start \"\" " + quoted(path.lexically_normal().make_preferred()));
}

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
                         std::string* error, std::function<void(std::string_view)> onLine) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    for (const auto& a : args) cmd += L" \"" + widen(a) + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring dir = workingDir.wstring();
    HANDLE readPipe = nullptr, writePipe = nullptr;
    DWORD flags = newConsole ? CREATE_NEW_CONSOLE : 0;
    if (onLine) {  // its output to us, no window
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
            if (error) *error = "CreatePipe failed";
            return false;
        }
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = writePipe;
        si.hStdError = writePipe;
        si.hStdInput = nullptr;
        flags = CREATE_NO_WINDOW;
    }
    if (!CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, onLine ? TRUE : FALSE, flags, nullptr, dir.c_str(), &si, &pi)) {
        if (error) *error = "CreateProcess failed (" + std::to_string(GetLastError()) + ")";
        if (readPipe) CloseHandle(readPipe), CloseHandle(writePipe);
        return false;
    }
    CloseHandle(pi.hThread);
    if (onLine) {
        CloseHandle(writePipe);
        std::thread([readPipe, onLine = std::move(onLine)] {  // until the process (and every handle to the pipe) is gone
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
        }).detach();
    }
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


// ---------------------------------------------------------------- PipeProcess (Windows)

namespace {
// One argument of a command line, quoted the way CommandLineToArgvW / the C runtime parse it.
std::wstring quoteArgument(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (size_t i = 0;; ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == arg.size()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}
}  // namespace

PipeProcess::~PipeProcess() {
    terminate();
    closeAll();
}

void PipeProcess::closeAll() {
    for (void** h : {&input_, &output_, &error_, &process_}) {
        if (*h) CloseHandle(static_cast<HANDLE>(*h));
        *h = nullptr;
    }
}

bool PipeProcess::start(const std::string& program, const std::vector<std::string>& args, const fs::path& workingDir, std::string* error) {
    terminate();
    closeAll();
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr, errRead = nullptr, errWrite = nullptr;
    auto fail = [&](const char* what) {
        if (error) *error = std::string(what) + " failed (" + std::to_string(GetLastError()) + ")";
        for (HANDLE h : {inRead, inWrite, outRead, outWrite, errRead, errWrite})
            if (h) CloseHandle(h);
        return false;
    };
    if (!CreatePipe(&inRead, &inWrite, &sa, 0) || !CreatePipe(&outRead, &outWrite, &sa, 0) || !CreatePipe(&errRead, &errWrite, &sa, 0))
        return fail("CreatePipe");
    // our ends must not be inherited, or the child keeps its own pipes open forever
    SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = quoteArgument(widen(program));
    for (const auto& a : args) cmd += L" " + quoteArgument(widen(a));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inRead;
    si.hStdOutput = outWrite;
    si.hStdError = errWrite;
    PROCESS_INFORMATION pi{};
    std::wstring dir = workingDir.wstring();
    // lpApplicationName = null: the program is looked up in PATH (dotnet), like a shell would
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr,
                        dir.empty() ? nullptr : dir.c_str(), &si, &pi))
        return fail("CreateProcess");
    CloseHandle(pi.hThread);
    CloseHandle(inRead);
    CloseHandle(outWrite);
    CloseHandle(errWrite);
    process_ = pi.hProcess;
    input_ = inWrite;
    output_ = outRead;
    error_ = errRead;
    return true;
}

size_t PipeProcess::readOutput(char* buffer, size_t size) {
    DWORD got = 0;
    if (!output_ || !ReadFile(static_cast<HANDLE>(output_), buffer, static_cast<DWORD>(size), &got, nullptr)) return 0;
    return got;
}

size_t PipeProcess::readError(char* buffer, size_t size) {
    DWORD got = 0;
    if (!error_ || !ReadFile(static_cast<HANDLE>(error_), buffer, static_cast<DWORD>(size), &got, nullptr)) return 0;
    return got;
}

bool PipeProcess::write(const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size > 0 && input_) {
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(input_), p, static_cast<DWORD>(size), &written, nullptr)) return false;
        p += written;
        size -= written;
    }
    return size == 0;
}

void PipeProcess::closeInput() {
    if (input_) CloseHandle(static_cast<HANDLE>(input_));
    input_ = nullptr;
}

bool PipeProcess::running() { return process_ && WaitForSingleObject(static_cast<HANDLE>(process_), 0) == WAIT_TIMEOUT; }

bool PipeProcess::wait(int milliseconds) {
    return !process_ || WaitForSingleObject(static_cast<HANDLE>(process_), static_cast<DWORD>(milliseconds)) == WAIT_OBJECT_0;
}

void PipeProcess::terminate() {
    if (running()) {
        TerminateProcess(static_cast<HANDLE>(process_), 1);
        WaitForSingleObject(static_cast<HANDLE>(process_), 2000);
    }
}

void openUrl(const std::string& url) {
    if (!allowExternalWindow("the browser at " + url)) return;
    std::string target = url;
    // ShellExecute drops "#anchor" from file URLs: go through a tiny page that redirects
    if (url.rfind("file:", 0) == 0 && url.find('#') != std::string::npos) {
        std::error_code ec;
        fs::path page = fs::temp_directory_path(ec) / "MultiEngineDocsLink.html";
        if (FILE* f = _wfopen(page.wstring().c_str(), L"wb")) {
            std::string html = "<!doctype html><meta charset=\"utf-8\"><meta http-equiv=\"refresh\" content=\"0; url=" + url +
                               "\"><script>location.replace(" + std::string("\"") + url + "\")</script>";
            std::fwrite(html.data(), 1, html.size(), f);
            std::fclose(f);
            target = pathToUtf8(page);
        }
    }
    std::wstring w = widen(target);
    ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

#else  // ---------------------------------------------------------------- Linux / macOS

void launchDetached(const std::string& commandLine) {
    std::string cmd = "(" + commandLine + ") >/dev/null 2>&1 &";
    if (std::system(cmd.c_str()) != 0) logError("cannot start: {}", commandLine);
}

void revealInFileManager(const fs::path& path) {
    if (!allowExternalWindow("the file manager at " + pathToUtf8(path))) return;
#ifdef __APPLE__
    launchDetached("open -R " + quoted(path));
#else
    std::error_code ec;
    launchDetached("xdg-open " + quoted(fs::is_directory(path, ec) ? path : path.parent_path()));
#endif
}

void openWithDefaultApp(const fs::path& path) {
    if (!allowExternalWindow("the default program for " + pathToUtf8(path))) return;
#ifdef __APPLE__
    launchDetached("open " + quoted(path));
#else
    launchDetached("xdg-open " + quoted(path));
#endif
}

#ifdef __APPLE__
bool moveToTrash(const fs::path& path, std::string* error) {
    // [[NSFileManager defaultManager] trashItemAtURL:url resultingItemURL:nil error:&e] through the Objective-C
    // runtime's C functions (no Objective-C++ file in the editor)
    using Send = id (*)(id, SEL);
    const std::string file = fs::absolute(path).lexically_normal().string();
    id manager = reinterpret_cast<Send>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSFileManager")), sel_registerName("defaultManager"));
    std::error_code ec;
    const BOOL directory = fs::is_directory(path, ec) ? YES : NO;
    id url = reinterpret_cast<id (*)(id, SEL, const char*, BOOL, id)>(objc_msgSend)(
        reinterpret_cast<id>(objc_getClass("NSURL")), sel_registerName("fileURLWithFileSystemRepresentation:isDirectory:relativeToURL:"),
        file.c_str(), directory, nullptr);
    id failure = nullptr;
    const BOOL ok = url && manager ? reinterpret_cast<BOOL (*)(id, SEL, id, id*, id*)>(objc_msgSend)(
                                         manager, sel_registerName("trashItemAtURL:resultingItemURL:error:"), url, nullptr, &failure)
                                   : NO;
    if (!ok && error) {
        *error = "the Finder's Trash refused it";
        if (failure) {
            id text = reinterpret_cast<Send>(objc_msgSend)(failure, sel_registerName("localizedDescription"));
            if (text) *error = reinterpret_cast<const char* (*)(id, SEL)>(objc_msgSend)(text, sel_registerName("UTF8String"));
        }
    }
    return ok == YES;
}
#else
namespace {
// "%"-encoding of a path for a .trashinfo file (the freedesktop.org Trash specification)
std::string trashUrlPath(const std::string& path) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else out += {'%', hex[c >> 4], hex[c & 15]};
    }
    return out;
}
}  // namespace

bool moveToTrash(const fs::path& path, std::string* error) {
    // The home trash of the freedesktop.org specification (what GNOME, KDE and other file managers show):
    // the file moves to Trash/files and Trash/info gets where it came from, so "Restore" puts it back.
    std::error_code ec;
    const fs::path source = fs::absolute(path, ec).lexically_normal();
    fs::path trash;
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) trash = fs::path(data) / "Trash";
    else if (const char* home = std::getenv("HOME"); home && *home) trash = fs::path(home) / ".local" / "share" / "Trash";
    if (!trash.empty()) {
        fs::create_directories(trash / "files", ec);
        fs::create_directories(trash / "info", ec);
        const std::string name = pathToUtf8(source.filename());
        for (int n = 1; n < 1000 && !ec; ++n) {
            const std::string candidate = n == 1 ? name : name + "." + std::to_string(n);
            const fs::path info = trash / "info" / (candidate + ".trashinfo");
            // O_EXCL: the name is ours even when another program trashes a file of the same name now
            const int fd = open(info.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd < 0) {
                if (errno == EEXIST) continue;
                break;
            }
            char when[32] = {};
            const std::time_t now = std::time(nullptr);
            if (std::tm* local = std::localtime(&now)) std::strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", local);
            const std::string text = "[Trash Info]\nPath=" + trashUrlPath(pathToUtf8(source)) + "\nDeletionDate=" + when + "\n";
            const bool written = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
            close(fd);
            if (written && std::rename(source.c_str(), (trash / "files" / candidate).c_str()) == 0) return true;
            fs::remove(info, ec);  // another file system (no rename across them): gio below
            break;
        }
    }
    // a trash on another drive: GLib's tool knows where (gio is on GNOME and most desktops)
    if (std::system(("gio trash -- " + quoted(source) + " >/dev/null 2>&1").c_str()) == 0) return true;
    if (error) *error = "no trash for " + pathToUtf8(source) + " (not in the home trash and gio could not move it)";
    return false;
}
#endif

int runCaptured(const std::string& commandLine, const std::function<void(std::string_view)>& onLine) {
    FILE* pipe = popen((commandLine + " 2>&1").c_str(), "r");
    if (!pipe) return -1;
    char chunk[2048];
    std::string line;  // a line longer than the chunk arrives in parts: one call per whole line (as on Windows)
    while (std::fgets(chunk, sizeof(chunk), pipe)) {
        line += chunk;
        if (line.back() != '\n') continue;
        std::string_view text(line);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
        onLine(text);
        line.clear();
    }
    if (!line.empty()) onLine(line);
    const int status = pclose(pipe);  // a wait status: the exit code as on Windows
    return status >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
ChildProcess::~ChildProcess() = default;

bool ChildProcess::start(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workingDir, bool,
                         std::string* error, std::function<void(std::string_view)> onLine) {
    int out[2] = {-1, -1};
    if (onLine && pipe(out) != 0) {
        if (error) *error = "pipe failed";
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (error) *error = "fork failed";
        return false;
    }
    if (pid == 0) {
        if (out[1] >= 0) {
            dup2(out[1], 1);
            dup2(out[1], 2);
            close(out[0]);
            close(out[1]);
        }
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
    if (out[1] >= 0) {
        close(out[1]);
        std::thread([fd = out[0], onLine = std::move(onLine)] {
            std::string pending;
            char buffer[4096];
            ssize_t got = 0;
            while ((got = read(fd, buffer, sizeof(buffer))) > 0) {
                pending.append(buffer, static_cast<size_t>(got));
                for (size_t nl; (nl = pending.find('\n')) != std::string::npos;) {
                    onLine(std::string_view(pending.data(), nl));
                    pending.erase(0, nl + 1);
                }
            }
            if (!pending.empty()) onLine(pending);
            close(fd);
        }).detach();
    }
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

// ---------------------------------------------------------------- PipeProcess (POSIX)

PipeProcess::~PipeProcess() {
    terminate();
    closeAll();
}

void PipeProcess::closeAll() {
    for (int* fd : {&input_, &output_, &error_}) {
        if (*fd >= 0) close(*fd);
        *fd = -1;
    }
}

bool PipeProcess::start(const std::string& program, const std::vector<std::string>& args, const fs::path& workingDir, std::string* error) {
    terminate();
    closeAll();
    int in[2], out[2], err[2];
    if (pipe(in) != 0 || pipe(out) != 0 || pipe(err) != 0) {
        if (error) *error = "pipe failed";
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (error) *error = "fork failed";
        return false;
    }
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        dup2(err[1], 2);
        for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) close(fd);
        if (!workingDir.empty() && chdir(workingDir.c_str()) != 0) _exit(127);
        std::vector<std::string> copy = args;
        std::string name = program;
        std::vector<char*> argv{name.data()};
        for (auto& a : copy) argv.push_back(a.data());
        argv.push_back(nullptr);
        execvp(name.c_str(), argv.data());
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    close(err[1]);
    pid_ = pid;
    input_ = in[1];
    output_ = out[0];
    error_ = err[0];
    signal(SIGPIPE, SIG_IGN);  // a dead server must not kill the editor on write
    return true;
}

size_t PipeProcess::readOutput(char* buffer, size_t size) {
    if (output_ < 0) return 0;
    ssize_t n = read(output_, buffer, size);
    return n > 0 ? static_cast<size_t>(n) : 0;
}

size_t PipeProcess::readError(char* buffer, size_t size) {
    if (error_ < 0) return 0;
    ssize_t n = read(error_, buffer, size);
    return n > 0 ? static_cast<size_t>(n) : 0;
}

bool PipeProcess::write(const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size > 0 && input_ >= 0) {
        ssize_t n = ::write(input_, p, size);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<size_t>(n);
    }
    return size == 0;
}

void PipeProcess::closeInput() {
    if (input_ >= 0) close(input_);
    input_ = -1;
}

bool PipeProcess::running() {
    if (pid_ <= 0) return false;
    int status = 0;
    if (waitpid(pid_, &status, WNOHANG) == 0) return true;
    pid_ = 0;
    return false;
}

bool PipeProcess::wait(int milliseconds) {
    for (int waited = 0; running(); waited += 10) {
        if (waited >= milliseconds) return false;
        usleep(10000);
    }
    return true;
}

void PipeProcess::terminate() {
    if (!running()) return;
    kill(pid_, SIGTERM);
    if (!wait(2000)) kill(pid_, SIGKILL);
    int status = 0;
    waitpid(pid_, &status, 0);
    pid_ = 0;
}

void openUrl(const std::string& url) {
    if (!allowExternalWindow("the browser at " + url)) return;
#ifdef __APPLE__
    launchDetached("open \"" + url + "\"");
#else
    launchDetached("xdg-open \"" + url + "\"");
#endif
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

fs::file_time_type projectLastChange(const fs::path& projectFile) {
    std::error_code ec;
    fs::file_time_type newest = fs::last_write_time(projectFile, ec);
    if (ec) newest = fs::file_time_type::min();
    for (const char* folder : {"ProjectSettings", "Assets", "Scripts", "Audio", "Packages"}) {
        std::error_code walk;
        fs::recursive_directory_iterator it(projectFile.parent_path() / folder, fs::directory_options::skip_permission_denied, walk);
        for (; !walk && it != fs::recursive_directory_iterator(); it.increment(walk)) {
            std::error_code one;
            if (!it->is_regular_file(one)) continue;
            const fs::file_time_type t = it->last_write_time(one);
            if (!one && t > newest) newest = t;
        }
    }
    return newest;
}

void openInScriptEditor(const std::string& editorCommand, const fs::path& projectRoot, const fs::path& file, int line,
                        int column) {
    if (!allowExternalWindow("the code editor at " + pathToUtf8(file) + (line > 0 ? ":" + std::to_string(line) : ""))) return;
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

#ifdef _WIN32
void lowerProcessPriority(bool eco) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (!eco) return;
    // EcoQoS (Windows 11): the scheduler prefers efficient cores and lower clocks for this process
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)))
        logWarn("EcoQoS is not available here (error {})", GetLastError());
}

void setEnvironment(const char* name, const char* value) { _putenv_s(name, value ? value : ""); }

void suppressErrorDialogs() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);  // inherited by child processes
    _set_error_mode(_OUT_TO_STDERR);                                                     // assert(): stderr, no box
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
    }
#endif
}

int currentProcessId() { return static_cast<int>(GetCurrentProcessId()); }

bool processRunning(int pid) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;  // there, but not ours to open
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}
#else
void lowerProcessPriority(bool) {
    errno = 0;
    if (nice(5) == -1 && errno != 0) logWarn("could not lower the process priority");
}

void setEnvironment(const char* name, const char* value) { setenv(name, value ? value : "", 1); }

void suppressErrorDialogs() {}

int currentProcessId() { return static_cast<int>(getpid()); }

bool processRunning(int pid) { return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM); }
#endif

// ---------------------------------------------------------------- FileLock

namespace {
std::string readSmallFile(const fs::path& file) {
    std::string text;
    char buffer[2048];
#ifdef _WIN32
    // the holder opened it with FILE_FLAG_DELETE_ON_CLOSE: readers must share delete too
    HANDLE h = CreateFileW(file.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        if (ReadFile(h, buffer, sizeof(buffer), &n, nullptr)) text.assign(buffer, n);
        CloseHandle(h);
    }
#else
    if (FILE* f = std::fopen(file.c_str(), "rb")) {
        const size_t n = std::fread(buffer, 1, sizeof(buffer), f);
        text.assign(buffer, n);
        std::fclose(f);
    }
#endif
    return text;
}
}  // namespace

#ifdef _WIN32
bool FileLock::acquire(const fs::path& file, const std::string& contents, std::string* holder) {
    release();
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    // only we write; others may read who holds it (and must share delete: it goes away with our handle)
    HANDLE h = CreateFileW(file.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (holder) *holder = readSmallFile(file);
        return false;
    }
    DWORD written = 0;
    WriteFile(h, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr);
    FlushFileBuffers(h);
    handle_ = h;
    file_ = file;
    return true;
}

void FileLock::release() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));  // FILE_FLAG_DELETE_ON_CLOSE removes the file
    handle_ = nullptr;
    file_.clear();
}

bool FileLock::held() const { return handle_ != nullptr; }
#else
bool FileLock::acquire(const fs::path& file, const std::string& contents, std::string* holder) {
    release();
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        if (holder) *holder = readSmallFile(file);
        return false;
    }
    if (ftruncate(fd, 0) == 0 && write(fd, contents.data(), contents.size()) < 0) logWarn("lock file {}: write failed", file.string());
    fd_ = fd;
    file_ = file;
    return true;
}

void FileLock::release() {
    if (fd_ >= 0) {
        std::error_code ec;
        fs::remove(file_, ec);
        close(fd_);  // the lock goes with the descriptor
    }
    fd_ = -1;
    file_.clear();
}

bool FileLock::held() const { return fd_ >= 0; }
#endif

// ---------------------------------------------------------------- FolderWatch

#ifdef _WIN32
void FolderWatch::watch(const fs::path& folder) {
    if (handle_ && folder == folder_) return;
    stop();
    if (folder.empty()) return;
    const HANDLE h = FindFirstChangeNotificationW(folder.wstring().c_str(), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME);
    if (h == INVALID_HANDLE_VALUE) return;
    handle_ = h;
    folder_ = folder;
}

void FolderWatch::stop() {
    if (handle_) FindCloseChangeNotification(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
    folder_.clear();
}

bool FolderWatch::changed() {
    if (!handle_ || WaitForSingleObject(static_cast<HANDLE>(handle_), 0) != WAIT_OBJECT_0) return false;
    // armed again: a change from now on signals the handle (one made meanwhile is kept by the system)
    if (!FindNextChangeNotification(static_cast<HANDLE>(handle_))) stop();  // the folder is gone: by age from now on
    return true;
}
#else
void FolderWatch::watch(const fs::path&) {}
void FolderWatch::stop() {}
bool FolderWatch::changed() { return false; }
#endif

fs::path installedEngineDir() {
    static const fs::path dir = [] {
        const fs::path engine = native::executableDirectory().parent_path();
        std::error_code ec;
        return fs::exists(engine / "cmake" / "MultiEngineConfig.cmake", ec) ? engine : fs::path();
    }();
    return dir;
}

}  // namespace me::editor
