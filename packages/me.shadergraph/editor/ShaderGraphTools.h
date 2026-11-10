#pragma once
// Tools of the shader graph package for AI assistants (MCP), see ShaderGraphTools.cpp.
#include <functional>

#include "me/editor/EditorTools.h"

namespace me::editor {
class EditorContext;
void registerShaderGraphTools(ToolRegistry& tools, EditorContext& context, std::function<void()> rescanNodes);
}  // namespace me::editor
