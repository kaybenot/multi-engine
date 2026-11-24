// C++ sampling (docs/design/profiler-frame-debugger.md §6): a thread wakes about 1000 times a second,
// suspends each of the engine's named threads in turn (profiling::forEachThread), copies the top of
// its stack, resumes it and only then walks the copy (x64 unwind data: RtlLookupFunctionEntry /
// RtlVirtualUnwind), so nothing that takes a lock runs while another thread is stopped. Function
// names, files and lines come from the PDBs (DbgHelp) when the recording is turned into a Capture.
// Windows only; elsewhere sampling reports that it is not available.
#include "Sampler.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <unordered_map>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")
#endif

namespace me::profiler {

namespace {

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

#if defined(_WIN32) && defined(_M_X64)
constexpr size_t kStackCopy = 48 * 1024;  // the top of the stack: deeper frames are cut

// The highest address of a thread's stack (its TEB), once per thread.
uintptr_t stackBase(HANDLE thread) {
    using QueryFn = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<QueryFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    struct BasicInfo {
        LONG exitStatus;
        void* teb;
        void* clientId[2];
        ULONG_PTR affinity;
        LONG priority, basePriority;
    } info{};
    if (!query || query(thread, 0 /* ThreadBasicInformation */, &info, sizeof info, nullptr) != 0 || !info.teb) return 0;
    return reinterpret_cast<uintptr_t>(static_cast<NT_TIB*>(info.teb)->StackBase);
}

// Walks a stack copied from `rsp` (rebased to `copy`). SEH guards against unwind data reading past it.
uint32_t walk(CONTEXT ctx, uintptr_t rsp, const uint8_t* copy, size_t copied, uint64_t* out, uint32_t max) {
    uint32_t n = 0;
    out[n++] = ctx.Rip;
    const uintptr_t delta = reinterpret_cast<uintptr_t>(copy) - rsp;
    const uintptr_t lo = reinterpret_cast<uintptr_t>(copy), hi = lo + copied;
    ctx.Rsp += delta;
    if (ctx.Rbp >= rsp && ctx.Rbp < rsp + copied) ctx.Rbp += delta;
    __try {
        while (n < max) {
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
            if (!fn) {  // a leaf function: the return address is on top
                if (ctx.Rsp < lo || ctx.Rsp + 8 > hi) break;
                ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
                ctx.Rsp += 8;
            } else {
                void* handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fn, &ctx, &handlerData, &establisher, nullptr);
            }
            if (ctx.Rip == 0 || ctx.Rsp < lo || ctx.Rsp >= hi - 64) break;
            out[n++] = ctx.Rip;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return n;
}
#endif

}  // namespace

Sampler::~Sampler() { stop(); }

bool Sampler::available() {
#if defined(_WIN32) && defined(_M_X64)
    return true;
#else
    return false;
#endif
}

void Sampler::start(uint32_t hz) {
    if (running_ || !available()) return;
    interval_ = std::chrono::microseconds(1000000 / std::clamp<uint32_t>(hz, 10, 4000));
    {
        std::lock_guard lock(mutex_);
        head_ = 0;
        count_ = 0;
        if (ring_.empty()) ring_.resize(kCapacity);
    }
    running_ = true;
    thread_ = std::thread([this] { run(); });
}

void Sampler::stop() {
    if (!running_) return;
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void Sampler::run() {
    profiling::setThreadName("Profiler sampler");
#if defined(_WIN32) && defined(_M_X64)
    timeBeginPeriod(1);  // 1 ms sleeps
    std::vector<uint8_t> copy(kStackCopy + 4096, 0);  // padding: unwind reads never leave the allocation
    std::unordered_map<uint64_t, uintptr_t> bases;
    struct Target {
        uint64_t id;
        HANDLE handle;
    };
    std::vector<Target> targets;
    const uint64_t self = profiling::currentThreadId();
    auto next = std::chrono::steady_clock::now();
    while (running_) {
        targets.clear();
        profiling::forEachThread(
            [](const profiling::ThreadEntry& t, void* user) {
                auto* list = static_cast<std::vector<Target>*>(user);
                if (t.handle) list->push_back({t.id, static_cast<HANDLE>(t.handle)});
            },
            &targets);
        for (const Target& t : targets) {
            if (t.id == self) continue;
            uintptr_t& base = bases[t.id];
            if (!base) base = stackBase(t.handle);
            if (!base) continue;
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            if (SuspendThread(t.handle) == static_cast<DWORD>(-1)) continue;
            const int64_t time = steadyNs();
            size_t copied = 0;
            uintptr_t rsp = 0;
            if (GetThreadContext(t.handle, &ctx)) {
                rsp = ctx.Rsp;
                if (rsp && rsp < base) {
                    copied = std::min<size_t>(kStackCopy, base - rsp);
                    std::memcpy(copy.data(), reinterpret_cast<const void*>(rsp), copied);  // nothing else while it is stopped
                }
            }
            ResumeThread(t.handle);
            if (!copied) continue;
            RawSample s;
            s.thread = t.id;
            s.time = time;
            s.count = static_cast<uint8_t>(walk(ctx, rsp, copy.data(), copied, s.pcs, kMaxFrames));
            std::lock_guard lock(mutex_);
            ring_[head_] = s;
            head_ = (head_ + 1) % ring_.size();
            count_ = std::min(count_ + 1, ring_.size());
        }
        next += interval_;
        const auto now = std::chrono::steady_clock::now();
        if (next < now - interval_ * 20) next = now;  // fell behind (a debugger): do not catch up
        std::this_thread::sleep_until(next);
    }
    timeEndPeriod(1);
#endif
}

std::vector<Sampler::RawSample> Sampler::samples(int64_t from) const {
    std::lock_guard lock(mutex_);
    std::vector<RawSample> out;
    out.reserve(count_);
    for (size_t i = 0; i < count_; ++i) {
        const RawSample& s = ring_[(head_ + ring_.size() - count_ + i) % ring_.size()];
        if (s.time >= from) out.push_back(s);
    }
    return out;
}

// ---------------------------------------------------------------- symbols

bool Sampler::resolve(uint64_t pc, Symbol& out) {
#ifdef _WIN32
    static std::mutex m;  // DbgHelp is single-threaded
    static bool initialized = false;
    static std::unordered_map<uint64_t, Symbol> cache;
    std::lock_guard lock(m);
    if (auto it = cache.find(pc); it != cache.end()) {
        out = it->second;
        return !out.name.empty();
    }
    HANDLE process = GetCurrentProcess();
    if (!initialized) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
        initialized = SymInitialize(process, nullptr, TRUE) != FALSE;
    }
    Symbol sym;
    if (initialized) {
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512];
        auto* info = reinterpret_cast<SYMBOL_INFO*>(buffer);
        std::memset(buffer, 0, sizeof buffer);
        info->SizeOfStruct = sizeof(SYMBOL_INFO);
        info->MaxNameLen = 511;
        DWORD64 displacement = 0;
        if (SymFromAddr(process, pc, &displacement, info)) sym.name.assign(info->Name, info->NameLen);
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof line;
        DWORD lineDisplacement = 0;
        if (SymGetLineFromAddr64(process, pc, &lineDisplacement, &line) && line.FileName) {
            sym.file = line.FileName;
            sym.line = line.LineNumber;
        }
        IMAGEHLP_MODULE64 module{};
        module.SizeOfStruct = sizeof module;
        if (SymGetModuleInfo64(process, pc, &module)) sym.module = module.ModuleName;
    }
    cache.emplace(pc, sym);
    out = sym;
    return !sym.name.empty();
#else
    (void)pc;
    out = {};
    return false;
#endif
}

}  // namespace me::profiler
