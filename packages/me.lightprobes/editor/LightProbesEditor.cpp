#include <memory>

#include "me/editor/EditorPackage.h"

namespace me::editor {
namespace {
class LightProbesEditor final : public EditorPackage {};
}  // namespace
std::unique_ptr<EditorPackage> createLightProbesEditor() { return std::make_unique<LightProbesEditor>(); }
}  // namespace me::editor
