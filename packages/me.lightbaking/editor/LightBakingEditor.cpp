// The editor's part of me.lightbaking: it brings the denoiser that bakes use (me/lightbaking/Denoise.h).
#include "OidnDenoiser.h"
#include "me/editor/EditorPackage.h"
#include "me/packages/Package.h"

namespace me::editor {
namespace {

class LightBakingEditor final : public EditorPackage {
public:
    LightBakingEditor() { lightbaking::setDenoiser(lightbaking::oidnDenoiser(native::executableDirectory() / "oidn" / "lib")); }
    ~LightBakingEditor() override { lightbaking::setDenoiser({}); }
};

}  // namespace

std::unique_ptr<EditorPackage> createLightBakingEditor() { return std::make_unique<LightBakingEditor>(); }

}  // namespace me::editor
