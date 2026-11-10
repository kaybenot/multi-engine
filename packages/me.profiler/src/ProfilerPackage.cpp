// Runtime object of package me.profiler: while the package is enabled, the engine (and game
// runtimes: F9 in the client, --profile on the server) can start and stop recordings.
#include "me/packages/Package.h"
#include "me/profiler/Recorder.h"

namespace me {

namespace {

class ProfilerPackage final : public Package {
public:
    ProfilerPackage() { profiling::setController(&profiler::Recorder::instance()); }
    ~ProfilerPackage() override {
        profiler::Recorder::instance().stop();
        if (profiling::controller() == &profiler::Recorder::instance()) profiling::setController(nullptr);
    }
};

}  // namespace

std::unique_ptr<Package> createProfilerPackage() { return std::make_unique<ProfilerPackage>(); }

}  // namespace me
