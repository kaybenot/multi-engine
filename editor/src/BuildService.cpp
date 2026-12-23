#include "BuildService.h"

#include <utility>

#include "DotNetSdk.h"
#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/runtime/Project.h"

namespace me::editor {

// ============================================================================ BuildJob

bool BuildJob::start(std::function<bool()> work) {
    if (running()) return false;
    if (thread_.joinable()) thread_.join();
    state_ = kRunning;
    thread_ = std::thread([this, work = std::move(work)] { state_ = work() ? kSucceeded : kFailed; });
    return true;
}

std::optional<bool> BuildJob::takeResult() {
    const int state = state_.load();
    if (state != kSucceeded && state != kFailed) return std::nullopt;
    state_ = kIdle;
    if (thread_.joinable()) thread_.join();
    return state == kSucceeded;
}

void BuildJob::wait() {
    if (thread_.joinable()) thread_.join();
}

void BuildJob::discard() {
    wait();
    state_ = kIdle;
}

// ============================================================================ scripts

namespace {

void runWaiters(std::vector<BuildService::Waiter>& list, bool ok) {
    auto waiters = std::move(list);
    list.clear();
    for (auto& w : waiters) w(ok);
}

}  // namespace

void BuildService::Scripts::notify(bool ok) { runWaiters(waiters, ok); }
void BuildService::Game::notify(bool ok) { runWaiters(waiters, ok); }
void BuildService::NativePackages::notify(bool ok) { runWaiters(waiters, ok); }

std::vector<std::string> BuildService::NativePackages::messages() const {
    std::lock_guard lock(mutex_);
    return messages_;
}

void BuildService::NativePackages::clearMessages() {
    std::lock_guard lock(mutex_);
    messages_.clear();
}

void BuildService::NativePackages::addMessage(std::string_view line) {
    std::lock_guard lock(mutex_);
    if (messages_.size() < 500) messages_.emplace_back(line);
}

std::vector<std::string> BuildService::Scripts::messages() const {
    std::lock_guard lock(mutex_);
    return messages_;
}

void BuildService::Scripts::clearMessages() {
    std::lock_guard lock(mutex_);
    messages_.clear();
}

void BuildService::Scripts::addMessage(std::string_view line) {
    std::lock_guard lock(mutex_);
    if (messages_.size() < 500) messages_.emplace_back(line);
}

bool BuildService::startScripts(const Project& project) {
    if (scripts.job.running()) return false;
    scripts.errors = 0;
    scripts.sdkMissing = false;
    scripts.clearMessages();
    logInfo("{}", trf("Building scripts: {}", pathToUtf8(project.solution().filename())));
#ifdef _WIN32
    // vcvars may have set Platform=x64, which breaks "dotnet build" of a .sln (MSB4126)
    std::string cmd = "cmd.exe /d /s /c \"cd /d " + quoted(project.root) + " && set Platform=&& dotnet build " + quoted(project.solution()) +
                      " -nologo -v:minimal -clp:NoSummary\"";
#else
    std::string cmd = "cd " + quoted(project.root) + " && dotnet build " + quoted(project.solution()) + " -nologo -v:minimal -clp:NoSummary";
#endif
    return scripts.job.start([this, cmd] {
        if (const DotNetSdks sdks = findDotNetSdks(); !sdks.enough()) {
            const std::string problem = dotNetSdkProblem(sdks) + " " + dotNetSdkUrl();
            scripts.sdkMissing = true;
            ++scripts.errors;
            logError("{}", problem);
            scripts.addMessage(problem);
            return false;
        }
        const int rc = runCaptured(cmd, [this](std::string_view line) {
            if (line.empty()) return;
            if (line.find(": error ") != std::string_view::npos) {
                ++scripts.errors;
                logError("{}", line);
                scripts.addMessage(line);
            } else if (line.find(": warning ") != std::string_view::npos) {
                logWarn("{}", line);
                scripts.addMessage(line);
            } else {
                logInfo("[dotnet] {}", line);
            }
        });
        return rc == 0 && scripts.errors == 0;
    });
}

// ============================================================================ running games

void BuildService::addRunning(RunningGame started) {
    if (started.clientIndex >= 0) {
        std::lock_guard lock(endpointsMutex_);
        endpoints_[started.clientIndex] = started.automationFile;
    }
    running.push_back(std::move(started));
}

void BuildService::stopRunning() {
    for (RunningGame& g : running) g.process->terminate();
    running.clear();
    std::lock_guard lock(endpointsMutex_);
    endpoints_.clear();
}

void BuildService::reapExited(const std::function<void(const RunningGame&)>& onExit) {
    for (auto it = running.begin(); it != running.end();) {
        if (it->process->running()) {
            ++it;
            continue;
        }
        if (onExit) onExit(*it);
        if (it->clientIndex >= 0) {
            std::lock_guard lock(endpointsMutex_);
            endpoints_.erase(it->clientIndex);
        }
        it = running.erase(it);
    }
}

std::map<int, std::filesystem::path> BuildService::clientEndpoints() const {
    std::lock_guard lock(endpointsMutex_);
    return endpoints_;
}

}  // namespace me::editor
