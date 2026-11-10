#include "me/core/Profiler.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>

namespace me::profiling {

namespace {
std::atomic<Sink*> g_sink{nullptr};
}

Sink* sink() { return g_sink.load(std::memory_order_acquire); }
void setSink(Sink* sink) { g_sink.store(sink, std::memory_order_release); }

namespace {
std::atomic<Controller*> g_controller{nullptr};
}
Controller* controller() { return g_controller.load(std::memory_order_acquire); }
void setController(Controller* c) { g_controller.store(c, std::memory_order_release); }

const char* intern(std::string_view name) {
    static std::mutex mutex;
    static auto* names = new std::unordered_set<std::string>();  // never freed: pointers must outlive everything
    std::lock_guard lock(mutex);
    return names->emplace(name).first->c_str();
}

}  // namespace me::profiling
