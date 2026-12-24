// The value types of the editor tool API (me/editor/EditorTools.h): schemas, arguments,
// results and deferred replies. The registry itself is ToolRegistryImpl.cpp.
#include "me/editor/EditorTools.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <mutex>

namespace me::editor {
using Json = nlohmann::json;

// ============================================================================ ToolSchema

ToolSchema::ToolSchema() : schema_{{"type", "object"}, {"properties", Json::object()}} {}

ToolSchema& ToolSchema::add(const char* name, Json schema, bool required) {
    schema_["properties"][name] = std::move(schema);
    if (required) schema_["required"].push_back(name);
    return *this;
}

ToolSchema& ToolSchema::string(const char* name, const char* description, bool required) {
    return add(name, {{"type", "string"}, {"description", description}}, required);
}
ToolSchema& ToolSchema::integer(const char* name, const char* description, bool required) {
    return add(name, {{"type", "integer"}, {"description", description}}, required);
}
ToolSchema& ToolSchema::number(const char* name, const char* description, bool required) {
    return add(name, {{"type", "number"}, {"description", description}}, required);
}
ToolSchema& ToolSchema::boolean(const char* name, const char* description, bool required) {
    return add(name, {{"type", "boolean"}, {"description", description}}, required);
}
ToolSchema& ToolSchema::choice(const char* name, const char* description, std::vector<std::string> values, bool required) {
    return add(name, {{"type", "string"}, {"enum", std::move(values)}, {"description", description}}, required);
}
ToolSchema& ToolSchema::vec3(const char* name, const char* description, bool required) {
    return add(name, {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}, {"description", description}},
               required);
}
ToolSchema& ToolSchema::stringArray(const char* name, const char* description, bool required) {
    return add(name, {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", description}}, required);
}
ToolSchema& ToolSchema::integerArray(const char* name, const char* description, bool required) {
    return add(name, {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", description}}, required);
}
ToolSchema& ToolSchema::object(const char* name, const char* description, bool required) {
    return add(name, {{"type", "object"}, {"description", description}}, required);
}
ToolSchema& ToolSchema::property(const char* name, Json schema, bool required) { return add(name, std::move(schema), required); }

ToolSchema ToolSchema::fromJson(Json schema) {
    ToolSchema s;
    if (schema.is_object()) {
        s.schema_ = std::move(schema);
        if (!s.schema_.contains("type")) s.schema_["type"] = "object";
        if (!s.schema_.contains("properties")) s.schema_["properties"] = Json::object();
    }
    return s;
}

// ============================================================================ ToolArgs

namespace {
const Json& nullJson() {
    static const Json value;
    return value;
}
[[noreturn]] void wrongType(const char* name, const char* expected) {
    throw ToolError(std::string("argument '") + name + "' must be " + expected);
}
}  // namespace

ToolArgs::ToolArgs(Json args) : args_(args.is_object() ? std::move(args) : Json::object()) {}

bool ToolArgs::has(const char* name) const {
    auto it = args_.find(name);
    return it != args_.end() && !it->is_null();
}

const Json& ToolArgs::get(const char* name) const {
    auto it = args_.find(name);
    return it == args_.end() ? nullJson() : *it;
}

std::string ToolArgs::string(const char* name) const {
    if (!has(name)) throw ToolError(std::string("missing argument '") + name + "'");
    return string(name, {});
}
std::string ToolArgs::string(const char* name, const std::string& fallback) const {
    const Json& v = get(name);
    if (v.is_null()) return fallback;
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number() || v.is_boolean()) return v.dump();  // lenient: 5 -> "5"
    wrongType(name, "a string");
}

int64_t ToolArgs::integer(const char* name) const {
    if (!has(name)) throw ToolError(std::string("missing argument '") + name + "'");
    return integer(name, 0);
}
int64_t ToolArgs::integer(const char* name, int64_t fallback) const {
    const Json& v = get(name);
    if (v.is_null()) return fallback;
    if (v.is_number_integer()) return v.get<int64_t>();
    if (v.is_number_unsigned()) return static_cast<int64_t>(v.get<uint64_t>());
    if (v.is_number_float()) {
        const double d = v.get<double>();
        if (d >= -9.0e18 && d <= 9.0e18) return static_cast<int64_t>(d);  // outside: a cast has no defined value
    }
    if (v.is_string()) {  // "42" from clients that send everything as text
        try {
            return std::stoll(v.get<std::string>());
        } catch (...) {
        }
    }
    wrongType(name, "an integer");
}

double ToolArgs::number(const char* name) const {
    if (!has(name)) throw ToolError(std::string("missing argument '") + name + "'");
    return number(name, 0);
}
double ToolArgs::number(const char* name, double fallback) const {
    const Json& v = get(name);
    if (v.is_null()) return fallback;
    if (v.is_number()) return v.get<double>();
    if (v.is_string()) {
        try {
            return std::stod(v.get<std::string>());
        } catch (...) {
        }
    }
    wrongType(name, "a number");
}

bool ToolArgs::boolean(const char* name, bool fallback) const {
    const Json& v = get(name);
    if (v.is_null()) return fallback;
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (s == "true") return true;
        if (s == "false") return false;
    }
    wrongType(name, "true or false");
}

Vec3 ToolArgs::vec3(const char* name) const {
    if (!has(name)) throw ToolError(std::string("missing argument '") + name + "'");
    return vec3(name, {});
}
Vec3 ToolArgs::vec3(const char* name, Vec3 fallback) const {
    const Json& v = get(name);
    if (v.is_null()) return fallback;
    try {
        if (v.is_array() && v.size() == 3) return {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
        if (v.is_object()) return {v.value("x", 0.0f), v.value("y", 0.0f), v.value("z", 0.0f)};
    } catch (const Json::exception&) {
    }
    wrongType(name, "[x, y, z] (three numbers)");
}

std::vector<std::string> ToolArgs::strings(const char* name) const {
    const Json& v = get(name);
    std::vector<std::string> out;
    if (v.is_null()) return out;
    if (v.is_string()) {
        out.push_back(v.get<std::string>());
        return out;
    }
    if (!v.is_array()) wrongType(name, "an array of strings");
    for (const Json& item : v) {
        if (!item.is_string()) wrongType(name, "an array of strings");
        out.push_back(item.get<std::string>());
    }
    return out;
}

// ============================================================================ ToolResult

ToolResult ToolResult::text(std::string text) {
    ToolResult r;
    r.addText(std::move(text));
    return r;
}

namespace {
// Floats come from 32-bit fields: 5.449999809265137 is 5.45 written with too many digits.
// Seven significant digits (and 0 for tiny values like -2e-8) are easier to read and cheaper.
void roundFloats(Json& j) {
    if (j.is_number_float()) {
        const double d = j.get<double>();
        if (!std::isfinite(d)) return;
        if (std::fabs(d) < 1e-6) {
            j = 0.0;
            return;
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.7g", d);
        j = std::strtod(buf, nullptr);
    } else if (j.is_structured()) {
        for (Json& v : j) roundFloats(v);
    }
}

// Compact JSON for an AI to read: no indentation (every space and line break is paid for in
// tokens), but a list of objects gets one object per line, which keeps long lists of entities,
// files or log lines easy to scan and count.
void writeCompact(std::string& out, const Json& j, int depth) {
    const auto dump = [](const Json& v) { return v.dump(-1, ' ', false, Json::error_handler_t::replace); };
    if (j.is_object() && depth < 2) {
        out += '{';
        bool first = true;
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!first) out += ',';
            first = false;
            out += dump(Json(it.key()));
            out += ':';
            writeCompact(out, it.value(), depth + 1);
        }
        out += '}';
        return;
    }
    if (j.is_array() && depth < 3 && j.size() > 1 && std::all_of(j.begin(), j.end(), [](const Json& v) { return v.is_structured(); })) {
        out += "[\n";
        bool first = true;
        for (const Json& v : j) {
            if (!first) out += ",\n";
            first = false;
            out += dump(v);
        }
        out += "\n]";
        return;
    }
    out += dump(j);
}
}  // namespace

std::string compactJson(const nlohmann::json& value) {
    std::string out;
    writeCompact(out, value, 0);
    return out;
}

ToolResult ToolResult::json(const nlohmann::json& value) {
    ToolResult r;
    Json rounded = value;
    roundFloats(rounded);
    r.addText(compactJson(rounded));
    if (rounded.is_object()) r.structured = std::move(rounded);
    return r;
}

ToolResult ToolResult::error(std::string message) {
    ToolResult r;
    r.addText(std::move(message));
    r.isError = true;
    return r;
}

ToolResult ToolResult::image(std::string bytes, std::string mimeType, std::string caption) {
    ToolResult r;
    r.addImage(std::move(bytes), std::move(mimeType));
    if (!caption.empty()) r.addText(std::move(caption));
    return r;
}

ToolResult& ToolResult::addText(std::string text) {
    ToolContent c;
    c.kind = ToolContent::Kind::Text;
    c.text = std::move(text);
    content.push_back(std::move(c));
    return *this;
}

ToolResult& ToolResult::addImage(std::string bytes, std::string mimeType) {
    ToolContent c;
    c.kind = ToolContent::Kind::Image;
    c.data = std::move(bytes);
    c.mimeType = std::move(mimeType);
    content.push_back(std::move(c));
    return *this;
}

std::string ToolResult::joinedText() const {
    std::string out;
    for (const ToolContent& c : content) {
        if (c.kind != ToolContent::Kind::Text) continue;
        if (!out.empty()) out += '\n';
        out += c.text;
    }
    return out;
}

// ============================================================================ ToolReply

struct ToolReply::State {
    std::function<void(ToolResult)> finish;
    std::atomic<bool> done{false};
};

ToolReply::ToolReply(std::function<void(ToolResult)> finish) : state_(std::make_shared<State>()) { state_->finish = std::move(finish); }

void ToolReply::finish(ToolResult result) const {
    if (!state_ || state_->done.exchange(true)) return;  // exactly once
    if (state_->finish) state_->finish(std::move(result));
    state_->finish = nullptr;  // drop what it captured
}

bool ToolReply::finished() const { return !state_ || state_->done.load(); }

// ============================================================================ ToolRegistry

ToolResult ToolRegistry::callAndWait(const std::string& name, nlohmann::json arguments, std::string caller) {
    struct Wait {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        ToolResult result;
    };
    auto wait = std::make_shared<Wait>();
    call(name, std::move(arguments), std::move(caller), [wait](ToolResult r) {
        std::lock_guard lock(wait->mutex);
        wait->result = std::move(r);
        wait->done = true;
        wait->cv.notify_all();
    });
    std::unique_lock lock(wait->mutex);
    wait->cv.wait(lock, [&] { return wait->done; });
    return std::move(wait->result);
}

}  // namespace me::editor
