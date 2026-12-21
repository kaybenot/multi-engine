#include "me/core/Profiler.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace me::profiling {

namespace {

std::atomic<Sink*> g_sink{nullptr};

// Several receivers at once (the recorder and performance watches): every zone goes to all.
// Receivers change only rarely (a recording starts, a watch is added): the list is a fixed array of
// atomic pointers, so zones on other threads never read freed memory while it changes.
class Router final : public Sink {
public:
    static constexpr size_t kMax = 16;
    void set(const std::vector<Sink*>& receivers) {
        const size_t n = std::min(receivers.size(), kMax);
        for (size_t i = 0; i < n; ++i) receivers_[i].store(receivers[i], std::memory_order_relaxed);
        count_.store(n, std::memory_order_release);
    }
    void begin(const ZoneDesc* zone) override {
        forEach([&](Sink* s) { s->begin(zone); });
    }
    void begin(const char* name) override {
        forEach([&](Sink* s) { s->begin(name); });
    }
    void end() override {
        forEach([](Sink* s) { s->end(); });
    }
    void arg(std::string_view text) override {
        forEach([&](Sink* s) { s->arg(text); });
    }
    void arg(double value) override {
        forEach([&](Sink* s) { s->arg(value); });
    }
    void alloc(int64_t bytes) override {
        forEach([&](Sink* s) { s->alloc(bytes); });
    }
    void counter(const char* name, double value) override {
        forEach([&](Sink* s) { s->counter(name, value); });
    }
    void frame(const char* track) override {
        forEach([&](Sink* s) { s->frame(track); });
    }
    void gpu(const GpuZone& zone) override {
        forEach([&](Sink* s) { s->gpu(zone); });
    }

private:
    template <class F>
    void forEach(F&& f) {
        const size_t n = count_.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i)
            if (Sink* s = receivers_[i].load(std::memory_order_relaxed)) f(s);
    }
    std::atomic<Sink*> receivers_[kMax] = {};
    std::atomic<size_t> count_{0};
};

std::mutex g_receiversMutex;
std::vector<Sink*>& receivers() {
    static auto* list = new std::vector<Sink*>();
    return *list;
}
Router& router() {
    static auto* r = new Router();  // never destroyed: zones may end during shutdown
    return *r;
}

void publish() {
    const std::vector<Sink*>& list = receivers();
    if (list.empty()) {
        g_sink.store(nullptr, std::memory_order_release);
    } else if (list.size() == 1) {
        g_sink.store(list[0], std::memory_order_release);
    } else {
        router().set(list);
        g_sink.store(&router(), std::memory_order_release);
    }
}

std::atomic<Controller*> g_controller{nullptr};

thread_local const char* t_threadName = nullptr;

}  // namespace

Sink* sink() { return g_sink.load(std::memory_order_acquire); }

void addReceiver(Sink* receiver) {
    if (!receiver) return;
    std::lock_guard lock(g_receiversMutex);
    std::vector<Sink*>& list = receivers();
    if (std::find(list.begin(), list.end(), receiver) == list.end()) list.push_back(receiver);
    publish();
}

void removeReceiver(Sink* receiver) {
    std::lock_guard lock(g_receiversMutex);
    std::vector<Sink*>& list = receivers();
    list.erase(std::remove(list.begin(), list.end(), receiver), list.end());
    publish();
}

bool hasReceiver(Sink* receiver) {
    std::lock_guard lock(g_receiversMutex);
    const std::vector<Sink*>& list = receivers();
    return std::find(list.begin(), list.end(), receiver) != list.end();
}

Controller* controller() { return g_controller.load(std::memory_order_acquire); }
void setController(Controller* c) { g_controller.store(c, std::memory_order_release); }

const char* intern(std::string_view name) {
    static std::mutex mutex;
    static auto* names = new std::unordered_set<std::string>();  // never freed: pointers must outlive everything
    std::lock_guard lock(mutex);
    return names->emplace(name).first->c_str();
}

const char* zoneName(const ZoneDesc* zone) {
    if (!zone) return "?";
    if (zone->name) return zone->name;
    // the function's name: "void __cdecl me::Foo::bar(int)" -> "me::Foo::bar"
    static std::mutex mutex;
    static auto* names = new std::unordered_map<const ZoneDesc*, const char*>();
    std::lock_guard lock(mutex);
    if (auto it = names->find(zone); it != names->end()) return it->second;
    // Clang: "void (anonymous namespace)::foo(int)", GCC: "void {anonymous}::foo(int)": the parameter list is the last
    // bracket group, the return type ends at the last space outside brackets
    std::string_view f = zone->function ? zone->function : "";
    auto lastTopLevel = [](std::string_view text, auto isWanted) -> size_t {
        int depth = 0;
        for (size_t i = text.size(); i-- > 0;) {
            const char c = text[i];
            if (c == ')' || c == '>') ++depth;
            else if (c == '(' || c == '<') {
                if (--depth == 0 && isWanted(c)) return i;
            } else if (depth == 0 && isWanted(c)) {
                return i;
            }
        }
        return std::string_view::npos;
    };
    if (const size_t paren = lastTopLevel(f, [](char c) { return c == '('; }); paren != std::string_view::npos) f = f.substr(0, paren);
    if (const size_t space = lastTopLevel(f, [](char c) { return c == ' '; }); space != std::string_view::npos) f = f.substr(space + 1);
    const char* name = intern(f.empty() ? std::string_view("?") : f);
    names->emplace(zone, name);
    return name;
}

const ZoneDesc* zoneSite(std::string_view name, std::string_view file, uint32_t line, std::string_view function, uint32_t flags) {
    struct Key {
        const char* name;
        const char* file;
        uint32_t line;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key& k) const { return std::hash<const void*>()(k.name) ^ (std::hash<const void*>()(k.file) << 1) ^ k.line; }
    };
    static std::mutex mutex;
    static auto* sites = new std::unordered_map<Key, ZoneDesc*, KeyHash>();  // never freed: zones keep pointers
    const Key key{intern(name), intern(file), line};
    std::lock_guard lock(mutex);
    if (auto it = sites->find(key); it != sites->end()) return it->second;
    auto* d = new ZoneDesc{key.name, key.file, intern(function), line, 0, flags};
    sites->emplace(key, d);
    return d;
}

namespace {
std::mutex& threadsMutex() {
    static auto* m = new std::mutex();
    return *m;
}
std::vector<ThreadEntry>& threadList() {
    static auto* list = new std::vector<ThreadEntry>();
    return *list;
}
// Registers the calling thread once; its destructor (thread exit) takes it out again.
struct ThreadRegistration {
    bool registered = false;
    void add(const char* name) {
        std::lock_guard lock(threadsMutex());
        if (registered) {
            for (ThreadEntry& t : threadList())
                if (t.id == currentThreadId()) t.name = name;
            return;
        }
        ThreadEntry e;
        e.id = currentThreadId();
        e.name = name;
#ifdef _WIN32
        HANDLE h = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
            e.handle = h;
#endif
        threadList().push_back(e);
        registered = true;
    }
    ~ThreadRegistration() {
        if (!registered) return;
        std::lock_guard lock(threadsMutex());
        auto& list = threadList();
        const uint64_t id = currentThreadId();
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].id == id) {
#ifdef _WIN32
                if (list[i].handle) CloseHandle(list[i].handle);
#endif
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                break;
            }
    }
};
thread_local ThreadRegistration t_registration;
}  // namespace

uint64_t currentThreadId() {
#ifdef _WIN32
    return GetCurrentThreadId();
#elif defined(__APPLE__)
    uint64_t id = 0;  // pthread_t is a pointer on macOS; this is the system's thread id
    pthread_threadid_np(nullptr, &id);
    return id;
#else
    return static_cast<uint64_t>(pthread_self());
#endif
}

void forEachThread(void (*fn)(const ThreadEntry& thread, void* user), void* user) {
    std::lock_guard lock(threadsMutex());
    for (const ThreadEntry& t : threadList()) fn(t, user);
}

void setThreadName(const char* name) {
    t_threadName = name ? intern(name) : nullptr;
    if (!name) return;
    t_registration.add(t_threadName);
#ifdef _WIN32
    const std::string utf8(name);
    std::wstring wide(utf8.begin(), utf8.end());
    SetThreadDescription(GetCurrentThread(), wide.c_str());
#elif defined(__linux__)
    char shortName[16] = {};  // Linux: at most 15 characters
    std::strncpy(shortName, name, 15);
    pthread_setname_np(pthread_self(), shortName);
#elif defined(__APPLE__)
    pthread_setname_np(name);  // macOS: only the calling thread, up to 63 characters
#endif
}

const char* threadName() { return t_threadName; }

namespace {
std::atomic<bool> g_gpuTimeline{false};
std::atomic<const char*> g_gpuClockNote{""};
}  // namespace

bool gpuTimeline() { return g_gpuTimeline.load(std::memory_order_relaxed); }
void setGpuTimeline(bool on) { g_gpuTimeline.store(on, std::memory_order_relaxed); }
const char* gpuClockNote() { return g_gpuClockNote.load(std::memory_order_relaxed); }
void setGpuClockNote(const char* note) { g_gpuClockNote.store(note ? note : "", std::memory_order_relaxed); }

}  // namespace me::profiling
