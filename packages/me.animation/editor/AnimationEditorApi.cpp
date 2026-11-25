// The editor's animation tools for C# editor code (MultiEngine.Editor.AnimationClips, Retargeting in the
// package's C# assembly): one entry point that runs the package's tool (animation_clip, animation_retarget,
// animation_pose, animation_controller) on the editor's main thread, as the MCP server would, and answers
// with JSON. C# calls it from editor windows, menu items and [EditorTool] methods (all on the main thread).
#include <cstring>
#include <string>

#include <nlohmann/json.hpp>

#include "me/core/Export.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorTools.h"

namespace me::editor {

namespace {
EditorContext* g_context = nullptr;
}

void setAnimationEditorContext(EditorContext* context) { g_context = context; }

}  // namespace me::editor

// {"ok": true, "result": <the tool's JSON or text>} or {"ok": false, "error": "..."}; the text stays valid
// until the next call on this thread.
extern "C" ME_EXPORT const char* meAnimationEditorCall(const char* toolUtf8, const char* argumentsUtf8) {
    using namespace me::editor;
    thread_local std::string answer;
    nlohmann::json out;
    try {
        const std::string tool = toolUtf8 ? toolUtf8 : "";
        if (tool.rfind("animation_", 0) != 0) throw std::runtime_error("not an animation tool: '" + tool + "'");
        if (!g_context) throw std::runtime_error("the editor's animation package is not running (editor only)");
        auto desc = g_context->tools().find(tool);
        if (!desc || !desc->handler) throw std::runtime_error("no tool '" + tool + "'");
        nlohmann::json args = argumentsUtf8 && *argumentsUtf8 ? nlohmann::json::parse(argumentsUtf8) : nlohmann::json::object();
        ToolCall call(tool, "csharp", ToolReply{});
        const ToolResult result = desc->handler(ToolArgs(std::move(args)), call);
        const std::string text = result.joinedText();
        if (result.isError) {
            out = {{"ok", false}, {"error", text}};
        } else {
            nlohmann::json parsed = nlohmann::json::parse(text, nullptr, false);
            out = {{"ok", true}, {"result", parsed.is_discarded() ? nlohmann::json(text) : std::move(parsed)}};
        }
    } catch (const std::exception& e) {
        out = {{"ok", false}, {"error", e.what()}};
    }
    answer = out.dump();
    return answer.c_str();
}
