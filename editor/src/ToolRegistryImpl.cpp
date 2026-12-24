#include "ToolRegistryImpl.h"

#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

#include "me/core/Log.h"

namespace me::editor {
using nlohmann::json;

namespace {

constexpr size_t kMaxRecords = 200;

std::string shorten(std::string text, size_t max) {
    if (const size_t nl = text.find('\n'); nl != std::string::npos) text.resize(nl);
    if (text.size() > max) {
        text.resize(max);
        // do not cut a UTF-8 sequence in half
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
        if (!text.empty() && (static_cast<unsigned char>(text.back()) & 0x80)) text.pop_back();
        text += "...";
    }
    return text;
}

}  // namespace

EditorToolRegistry::EditorToolRegistry() = default;

EditorToolRegistry::~EditorToolRegistry() { shutdown(); }

bool EditorToolRegistry::validName(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

void EditorToolRegistry::setOwner(std::string owner) {
    std::lock_guard lock(mutex_);
    owner_ = std::move(owner);
}

void EditorToolRegistry::add(ToolDesc tool) {
    if (!validName(tool.name)) {
        logError("editor tool '{}': a name has 1-64 letters, digits, '_' or '-'", tool.name);
        return;
    }
    if (!tool.handler) {
        logError("editor tool '{}' has no handler", tool.name);
        return;
    }
    std::lock_guard lock(mutex_);
    if (tool.package.empty()) tool.package = owner_;
    const std::string name = tool.name;
    tools_[name] = std::make_shared<const ToolDesc>(std::move(tool));
    ++version_;
}

void EditorToolRegistry::remove(const std::string& name) {
    std::lock_guard lock(mutex_);
    if (tools_.erase(name)) ++version_;
}

void EditorToolRegistry::removeOwner(const std::string& owner) {
    std::vector<Queued> failed;
    {
        std::lock_guard lock(mutex_);
        bool changed = false;
        for (auto it = tools_.begin(); it != tools_.end();) {
            if (it->second->package == owner) {
                it = tools_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        if (changed) ++version_;
        for (auto it = queue_.begin(); it != queue_.end();) {
            if (it->tool->package == owner) {
                failed.push_back(std::move(*it));
                it = queue_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (Queued& q : failed) q.reply.finish(ToolResult::error("The package " + owner + " was switched off before the call ran."));
    joinFinishedWorkers(true, &owner);
}

std::vector<std::shared_ptr<const ToolDesc>> EditorToolRegistry::list() const {
    std::lock_guard lock(mutex_);
    std::vector<std::shared_ptr<const ToolDesc>> out;
    out.reserve(tools_.size());
    for (const auto& [name, tool] : tools_) out.push_back(tool);
    return out;
}

std::shared_ptr<const ToolDesc> EditorToolRegistry::find(const std::string& name) const {
    std::lock_guard lock(mutex_);
    auto it = tools_.find(name);
    return it == tools_.end() ? nullptr : it->second;
}

void EditorToolRegistry::call(const std::string& name, json arguments, std::string caller, std::function<void(ToolResult)> done) {
    std::shared_ptr<const ToolDesc> tool;
    bool closed = false;
    {
        std::lock_guard lock(mutex_);
        closed = closed_;
        auto it = tools_.find(name);
        if (it != tools_.end()) tool = it->second;
    }
    if (closed) {
        done(ToolResult::error("The editor is closing."));
        return;
    }
    if (!tool) {
        done(ToolResult::error("Unknown tool '" + name + "'. The list of tools changes with the enabled packages: list the tools again."));
        return;
    }

    // The reply records the call (activity log) and hands the result on, exactly once.
    const auto started = Clock::now();
    std::string argsText = shorten(arguments.dump(-1, ' ', false, json::error_handler_t::replace), 200);
    ToolReply reply([this, started, name, caller, argsText, done = std::move(done)](ToolResult result) {
        ToolCallRecord r;
        r.tool = name;
        r.caller = caller;
        r.arguments = argsText;
        r.ok = !result.isError;
        r.summary = shorten(result.joinedText(), 160);
        if (r.summary.empty() && !result.content.empty()) r.summary = "(image)";
        r.milliseconds = std::chrono::duration<float, std::milli>(Clock::now() - started).count();
        r.when = std::chrono::system_clock::now();
        record(std::move(r));
        done(std::move(result));
    });

    lastCall_ = started;
    std::unique_lock lock(mutex_);
    const float timeout = std::max(tool->timeoutSeconds, 1.0f);
    deadlines_.push_back({reply, started + std::chrono::milliseconds(static_cast<int64_t>(timeout * 1000.0f)), name});
    if (tool->thread == ToolThread::Main) {
        queue_.push_back({tool, std::move(arguments), std::move(caller), reply});
        lock.unlock();
        if (wake_) wake_();  // a main loop waiting between frames runs it now
        return;
    }
    auto finished = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([this, tool, arguments = std::move(arguments), caller = std::move(caller), reply, finished]() {
        run(*tool, arguments, caller, reply, false);
        finished->store(true);
    });
    workers_.push_back({std::move(thread), finished, tool->package});
}

namespace {

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& n : names) out += (out.empty() ? "" : ", ") + n;
    return out;
}

// A value of a property with a fixed list: the list's spelling, whatever the case. Throws when it is not on the list.
void checkChoice(const std::string& name, const json& property, json& value) {
    if (property.is_object() && value.is_array() && property.contains("items")) {
        for (json& item : value) checkChoice(name, property["items"], item);
        return;
    }
    if (!property.is_object() || !property.contains("enum") || !property["enum"].is_array() || !value.is_string()) return;
    const std::string given = value.get<std::string>();
    if (given.empty()) return;  // clients that send every argument: the same as leaving it out
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    std::vector<std::string> choices;
    for (const json& choice : property["enum"]) {
        if (!choice.is_string()) return;
        choices.push_back(choice.get<std::string>());
        if (choices.back() == given) return;
    }
    for (const std::string& choice : choices)
        if (lower(choice) == lower(given)) {
            value = choice;
            return;
        }
    throw ToolError("argument '" + name + "' cannot be '" + given + "'; it takes: " + joined(choices));
}

// Checks a call against the tool's schema, so that a misspelled argument or choice is told and not silently replaced by a
// default. Returns a note about arguments the tool does not have (empty: none).
std::string checkArguments(const json& schema, json& arguments) {
    if (!schema.is_object() || !arguments.is_object()) return {};
    const json properties = schema.value("properties", json::object());
    for (const json& name : schema.value("required", json::array()))
        if (name.is_string() && (!arguments.contains(name.get<std::string>()) || arguments[name.get<std::string>()].is_null()))
            throw ToolError("missing argument '" + name.get<std::string>() + "'");
    std::vector<std::string> unknown, known;
    for (auto& [name, value] : arguments.items()) {
        if (auto p = properties.find(name); p != properties.end()) checkChoice(name, *p, value);
        else unknown.push_back(name);
    }
    if (unknown.empty() || schema.contains("additionalProperties")) return {};
    for (auto& [name, property] : properties.items()) known.push_back(name);
    return "Note: this tool has no argument " + joined(unknown) + " (ignored). It takes: " + (known.empty() ? "no arguments" : joined(known)) + ".";
}

}  // namespace

void EditorToolRegistry::run(const ToolDesc& tool, const json& arguments, const std::string& caller, const ToolReply& reply, bool mainThread) {
    ToolCall call(tool.name, caller, reply);
    ToolResult result;
    std::string note;
    bool produced = false;
    auto body = [&] {
        try {
            json checked = arguments;
            note = checkArguments(tool.input.schema(), checked);
            result = tool.handler(ToolArgs(std::move(checked)), call);
        } catch (const ToolError& e) {
            result = ToolResult::error(e.what());
        } catch (const json::exception& e) {
            std::string why = e.what();  // "[json.exception.type_error.302] type must be number, but is null"
            if (const size_t end = why.find("] "); why.starts_with('[') && end != std::string::npos) why.erase(0, end + 2);
            result = ToolResult::error("Invalid arguments: " + why);
        } catch (const std::exception& e) {
            result = ToolResult::error(std::string("The tool failed: ") + e.what());
        }
        produced = true;
    };
    struct Running {  // names the undo steps the tool makes; a tool on a worker thread leaves the name alone (null)
        std::string* name;
        std::string previous;
        Running(std::string* n, const std::string& tool) : name(n) {
            if (name) previous = std::exchange(*name, tool);
        }
        ~Running() {
            if (name) *name = std::move(previous);
        }
    } running(mainThread ? &running_ : nullptr, tool.name);
    if (mainThread && guard_) {
        // a crash in a tool (SEH on Windows) is contained like one in a window
        if (!guard_("Editor tool", body) && !produced) result = ToolResult::error("The tool crashed (see the editor console).");
    } else {
        try {
            body();
        } catch (...) {
            result = ToolResult::error("The tool failed with an unknown error.");
        }
    }
    // A deferred call answers later, unless the handler failed before it could.
    if (!note.empty() && (!call.deferred() || result.isError)) result.addText(note);
    if (!call.deferred() || result.isError) reply.finish(std::move(result));
}

void EditorToolRegistry::pump() {
    std::vector<Queued> queue;
    std::vector<Deadline> expired;
    {
        std::lock_guard lock(mutex_);
        queue.swap(queue_);
        const auto now = Clock::now();
        for (auto it = deadlines_.begin(); it != deadlines_.end();) {
            if (it->reply.finished()) {
                it = deadlines_.erase(it);
            } else if (now >= it->at) {
                expired.push_back(std::move(*it));
                it = deadlines_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (Deadline& d : expired)
        d.reply.finish(ToolResult::error("'" + d.tool + "' did not finish in time. It may still complete in the editor: check its state and call it again if needed."));
    for (Queued& q : queue) {
        if (q.reply.finished()) continue;  // timed out while queued
        run(*q.tool, q.arguments, q.caller, q.reply, true);
    }
    joinFinishedWorkers(false);
}

void EditorToolRegistry::joinFinishedWorkers(bool all, const std::string* owner) {
    std::vector<Worker> joinable;
    {
        std::lock_guard lock(mutex_);
        for (auto it = workers_.begin(); it != workers_.end();) {
            const bool match = !owner || it->owner == *owner;
            if (match && (all || it->done->load())) {
                joinable.push_back(std::move(*it));
                it = workers_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (Worker& w : joinable)
        if (w.thread.joinable()) w.thread.join();
}

void EditorToolRegistry::shutdown() {
    std::vector<Queued> queue;
    std::vector<Deadline> pending;
    {
        std::lock_guard lock(mutex_);
        if (closed_ && workers_.empty()) return;
        closed_ = true;
        queue.swap(queue_);
        pending.swap(deadlines_);
    }
    for (Queued& q : queue) q.reply.finish(ToolResult::error("The editor is closing."));
    for (Deadline& d : pending) d.reply.finish(ToolResult::error("The editor is closing."));
    joinFinishedWorkers(true);
    std::lock_guard lock(mutex_);
    tools_.clear();
}

void EditorToolRegistry::record(ToolCallRecord r) {
    std::lock_guard lock(mutex_);
    r.id = nextRecord_++;
    records_.push_back(std::move(r));
    while (records_.size() > kMaxRecords) records_.pop_front();
}

size_t EditorToolRegistry::pendingCalls() const {
    std::lock_guard lock(mutex_);
    size_t open = 0;  // every call keeps its deadline until pump() sees it answered
    for (const Deadline& d : deadlines_) open += d.reply.finished() ? 0 : 1;
    return open;
}

std::vector<ToolCallRecord> EditorToolRegistry::recentCalls() const {
    std::lock_guard lock(mutex_);
    return {records_.begin(), records_.end()};
}

}  // namespace me::editor
