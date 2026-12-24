#pragma once
// The page's own thread, for the web build with threads (docs/design/web-builds.md, "Threads"). There the engine runs in a
// worker, which has no document, no window and no sound: what needs them runs with onPage(). In the build without threads,
// the engine is on the page's thread already and the call is a plain one. Only for code of the web build.
#ifdef __EMSCRIPTEN__
#include <type_traits>
#include <utility>

#ifdef __EMSCRIPTEN_PTHREADS__
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#endif

namespace me {

// Runs `fn` on the page's thread, waits for it and returns what it returned. `fn` must not wait for another thread.
template <class F>
auto onPage(F&& fn) -> std::invoke_result_t<F&> {
#ifdef __EMSCRIPTEN_PTHREADS__
    if (!emscripten_is_main_runtime_thread()) {
        using Result = std::invoke_result_t<F&>;
        const auto run = [](auto& work) {
            using Work = std::remove_reference_t<decltype(work)>;
            emscripten_proxy_sync(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
                                  [](void* w) { (*static_cast<Work*>(w))(); }, &work);
        };
        if constexpr (std::is_void_v<Result>) {
            run(fn);
            return;
        } else {
            Result result{};
            auto work = [&] { result = fn(); };
            run(work);
            return result;
        }
    }
#endif
    return fn();
}

}  // namespace me
#endif
