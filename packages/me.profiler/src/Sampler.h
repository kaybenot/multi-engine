#pragma once
// C++ call stack sampling of the engine's named threads (Sampler.cpp). Used by the Recorder while
// sampling is on; the samples become Capture::samples with function names from the PDBs.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace me::profiler {

class Sampler {
public:
    static constexpr uint32_t kMaxFrames = 30;
    static constexpr size_t kCapacity = 120000;  // the newest samples kept (~10 s of 12 threads at 1 kHz, 30 MB)
    struct RawSample {
        uint64_t thread = 0;  // the OS thread id
        int64_t time = 0;     // steady_clock ns since its epoch
        uint8_t count = 0;
        uint64_t pcs[kMaxFrames] = {};  // innermost first
    };
    struct Symbol {
        std::string name, module, file;
        uint32_t line = 0;
    };

    ~Sampler();
    static bool available();  // Windows x64
    void start(uint32_t hz);
    void stop();
    bool running() const { return running_; }
    std::chrono::microseconds interval() const { return interval_; }
    // The samples taken since `from` (steady_clock ns), oldest first.
    std::vector<RawSample> samples(int64_t from) const;
    // A code address as a function (from the PDBs); false when unknown (managed code, no symbols).
    static bool resolve(uint64_t pc, Symbol& out);

private:
    void run();
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::chrono::microseconds interval_{1000};
    mutable std::mutex mutex_;
    std::vector<RawSample> ring_;
    size_t head_ = 0, count_ = 0;
};

}  // namespace me::profiler
