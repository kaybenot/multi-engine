#include "me/runtime/CrashReport.h"

#ifdef __EMSCRIPTEN__
// In a browser a crash ends in the page's console, with the call stack the browser shows: nothing to install.
namespace me {
void installGameCrashHandler(const std::filesystem::path&, const std::string&, bool) {}
}  // namespace me
#else

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <format>
#include <fstream>

#include "me/core/Log.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// clang-format off
#include <dbghelp.h>
// clang-format on
#else
#include <execinfo.h>
#include <unistd.h>
#endif

namespace me {
namespace fs = std::filesystem;

namespace {

fs::path g_reportDir;
std::string g_product = "Game";
bool g_showMessage = false;
std::atomic<bool> g_crashing{false};

std::string stamp() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

#ifdef _WIN32

const char* exceptionName(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation (invalid pointer)";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "misaligned data";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "float division by zero";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction (a CPU without an instruction the build uses?)";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error (a file of the game could not be read)";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case 0xE06D7363: return "C++ exception";
        default: return "hardware exception";
    }
}

std::string moduleOf(const void* address, uintptr_t& offset) {
    HMODULE module = nullptr;
    offset = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &module))
        return "?";
    wchar_t name[MAX_PATH] = {};
    GetModuleFileNameW(module, name, MAX_PATH);
    offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
    return utf8(fs::path(name).filename());
}

// Call stack of the faulting thread: module+offset always, function names where a .pdb is next to the game.
std::string stackText(const CONTEXT* faultContext) {
    std::string text;
    HANDLE process = GetCurrentProcess();
    static const bool symbols = SymInitialize(process, nullptr, TRUE) != FALSE;
    CONTEXT ctx = faultContext ? *faultContext : CONTEXT{};
    if (!faultContext) RtlCaptureContext(&ctx);
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = ctx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 48; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
            break;
        if (!frame.AddrPC.Offset) break;
        uintptr_t offset = 0;
        const std::string module = moduleOf(reinterpret_cast<const void*>(frame.AddrPC.Offset), offset);
        std::string function;
        if (symbols) {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256] = {};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = 255;
            DWORD64 displacement = 0;
            if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol)) function = symbol->Name;
        }
        text += std::format("  #{:<2} {}+0x{:x}  {}\n", i, module, offset, function);
    }
    return text;
}

// Writes the report (and the minidump); returns the report's path and a one-line summary.
fs::path writeReport(EXCEPTION_POINTERS* ep, const std::string& what, std::string& summary) {
    std::error_code ec;
    fs::create_directories(g_reportDir, ec);
    const std::string base = "crash-" + stamp();
    const fs::path dump = g_reportDir / (base + ".dmp");
    HANDLE file = CreateFileW(dump.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), ep, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory), ep ? &info : nullptr, nullptr,
                          nullptr);
        CloseHandle(file);
    }
    summary = what;
    if (ep) {
        uintptr_t offset = 0;
        const std::string module = moduleOf(ep->ExceptionRecord->ExceptionAddress, offset);
        summary = std::format("{} (0x{:08x}) in {}+0x{:x}", exceptionName(ep->ExceptionRecord->ExceptionCode), ep->ExceptionRecord->ExceptionCode,
                              module, offset);
    }
    const fs::path report = g_reportDir / (base + ".txt");
    std::ofstream out(report, std::ios::trunc);
    out << g_product << " - " << what << "\n" << summary << "\n";
    if (ep && ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
        out << std::format("{} address 0x{:x}\n", ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
                           ep->ExceptionRecord->ExceptionInformation[1]);
    out << "\nCall stack:\n" << stackText(ep ? ep->ContextRecord : nullptr);
    out << "\nMinidump: " << utf8(dump) << "\n";
    return report;
}

void report(EXCEPTION_POINTERS* ep, const std::string& what) {
    std::string summary;
    const fs::path file = writeReport(ep, what, summary);
    // the log (client.log, the server's console): after the files, in case the crash came from inside the log
    logError("CRASH: {}. Report: {}", summary, utf8(file));
    if (g_showMessage) {
        const std::wstring product = fs::path(std::u8string(g_product.begin(), g_product.end())).wstring();
        const std::wstring text = product + L" crashed: " + fs::path(std::u8string(summary.begin(), summary.end())).wstring() + L"\n\nPlease send these files to the developers:\n" + file.wstring() + L"\n" +
                                  fs::path(file).replace_extension(".dmp").wstring();
        MessageBoxW(nullptr, text.c_str(), product.c_str(), MB_ICONERROR | MB_OK | MB_TOPMOST);
    }
}

LONG WINAPI unhandledFilter(EXCEPTION_POINTERS* ep) {
    if (g_crashing.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
    report(ep, "crash");
    return EXCEPTION_EXECUTE_HANDLER;  // end the process
}

void onAbort(int) {
    if (g_crashing.exchange(true)) return;
    report(nullptr, "abort (assertion or fatal error)");
}

#else  // POSIX

void onSignal(int sig) {
    if (g_crashing.exchange(true)) return;
    std::error_code ec;
    fs::create_directories(g_reportDir, ec);
    const fs::path file = g_reportDir / ("crash-" + stamp() + ".txt");
    if (FILE* f = std::fopen(file.c_str(), "w")) {
        std::fprintf(f, "%s - crash (signal %d)\n\nCall stack:\n", g_product.c_str(), sig);
        std::fflush(f);
        void* frames[64];
        const int n = backtrace(frames, 64);
        backtrace_symbols_fd(frames, n, fileno(f));
        std::fclose(f);
    }
    std::fprintf(stderr, "%s crashed (signal %d). Report: %s\n", g_product.c_str(), sig, file.c_str());
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

#endif

// The exception std::terminate was called for, as far as it is still there.
std::string uncaughtException() {
    std::string what = "std::terminate (a C++ exception nobody caught)";
    if (const std::exception_ptr error = std::current_exception()) {
        try {
            std::rethrow_exception(error);
        } catch (const std::exception& e) {
            what += std::string(": ") + e.what();
        } catch (...) {
        }
    }
    return what;
}

void onTerminate() {
    const std::string what = uncaughtException();
#ifdef _WIN32
    if (!g_crashing.exchange(true)) report(nullptr, what);
#else
    logError("CRASH: {}", what);
    onSignal(SIGABRT);
#endif
    std::_Exit(3);
}

}  // namespace

void installGameCrashHandler(const fs::path& reportDir, const std::string& productName, bool showMessage) {
    g_reportDir = reportDir;
    g_product = productName.empty() ? std::string("Game") : productName;
    g_showMessage = showMessage;
    std::set_terminate(onTerminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(unhandledFilter);
    std::signal(SIGABRT, onAbort);
    // no "the program stopped working" dialog of Windows on top of ours (it would also wait for the player)
    SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
#else
    for (int sig : {SIGSEGV, SIGFPE, SIGILL, SIGBUS, SIGABRT}) std::signal(sig, onSignal);
#endif
}

}  // namespace me
#endif  // __EMSCRIPTEN__
