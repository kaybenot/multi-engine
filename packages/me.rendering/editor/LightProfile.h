#pragma once
// Light profiles (editor only): .ies files (IES LM-63), in which makers of lamps publish how bright one is in each
// direction, as the texture a light casts (docs/design/light-patterns.md).
#include <string>
#include <string_view>
#include <vector>

#include "me/assets/Texture.h"

namespace me {

struct LightProfile {
    std::vector<float> vertical;    // degrees from the lamp's axis (0: where it points), growing
    std::vector<float> horizontal;  // degrees around the axis; the last one says how the rest repeats (0, 90, 180, 360)
    std::vector<float> candela;     // vertical.size() values for each horizontal angle
    float most = 0.0f;              // the largest of them

    float at(float verticalDegrees, float horizontalDegrees) const;
};

bool readLightProfile(std::string_view text, LightProfile& out, std::string* error = nullptr);
/// A panorama of brightness, 1 in the brightest direction (TextureData::lightProfile): the lower edge is the lamp's axis.
TextureData lightProfileTexture(const LightProfile& profile);

}  // namespace me
