// Runtime part of the profiler module: while the module is enabled, the engine (and game
// runtimes: F9 in the client, --profile on the server) can start and stop recordings.
#include "me/modules/Module.h"
#include "me/profiler/Recorder.h"

namespace me {

namespace {

class ProfilerModule final : public RuntimeModule {
public:
    ProfilerModule() { profiling::setController(&profiler::Recorder::instance()); }
    ~ProfilerModule() override {
        profiler::Recorder::instance().stop();
        if (profiling::controller() == &profiler::Recorder::instance()) profiling::setController(nullptr);
    }
};

}  // namespace

std::unique_ptr<RuntimeModule> createProfilerModule() { return std::make_unique<ProfilerModule>(); }

}  // namespace me
