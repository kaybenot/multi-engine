#include "LightProfile.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <locale>
#include <optional>
#include <sstream>
#include <utility>

namespace me {
namespace {

// Where v lies between the angles: the one before it and how far it is towards the next.
std::pair<size_t, float> between(const std::vector<float>& angles, float v) {
    const size_t next = static_cast<size_t>(std::upper_bound(angles.begin(), angles.end(), v) - angles.begin());
    if (next == 0) return {0, 0.0f};
    if (next >= angles.size()) return {angles.size() - 1, 0.0f};
    return {next - 1, (v - angles[next - 1]) / (angles[next] - angles[next - 1])};
}

}  // namespace

float LightProfile::at(float v, float h) const {
    if (vertical.empty() || v < vertical.front() - 0.01f || v > vertical.back() + 0.01f) return 0.0f;  // (no light where nothing was measured)
    // the part that was measured, mirrored or repeated around the lamp
    h = std::fmod(std::fmod(h, 360.0f) + 360.0f, 360.0f);
    const float first = horizontal.front(), last = horizontal.back();
    if (horizontal.size() == 1) h = first;
    else if (first >= 90.0f - 0.01f && last <= 270.0f + 0.01f) h = h < 90.0f ? 180.0f - h : h > 270.0f ? 540.0f - h : h;  // (halves of the other plane)
    else {
        if (last <= 180.0f + 0.01f && h > 180.0f) h = 360.0f - h;
        if (last <= 90.0f + 0.01f && h > 90.0f) h = 180.0f - h;
    }
    const auto [v0, vt] = between(vertical, v);
    const auto [h0, ht] = between(horizontal, h);
    const size_t v1 = std::min(v0 + 1, vertical.size() - 1), h1 = std::min(h0 + 1, horizontal.size() - 1), n = vertical.size();
    const float a = std::lerp(candela[h0 * n + v0], candela[h0 * n + v1], vt), b = std::lerp(candela[h1 * n + v0], candela[h1 * n + v1], vt);
    return std::lerp(a, b, ht);
}

bool readLightProfile(std::string_view text, LightProfile& out, std::string* error) {
    out = LightProfile{};
    const auto fail = [&](const char* why) {
        if (error) *error = std::string("not a light profile: ") + why;
        return false;
    };
    const size_t tilt = text.find("TILT=");
    if (tilt == std::string_view::npos) return fail("no TILT line");
    size_t at = text.find('\n', tilt);
    if (at == std::string_view::npos) return fail("it ends after TILT");
    std::string_view how = text.substr(tilt + 5, at - tilt - 5);
    while (!how.empty() && (how.back() == '\r' || how.back() == ' ')) how.remove_suffix(1);
    // numbers from here on, apart by spaces, line ends or commas
    constexpr std::string_view kApart = " \t\r\n,";
    const auto number = [&]() -> std::optional<float> {
        at = std::min(text.find_first_not_of(kApart, at), text.size());
        const size_t end = std::min(text.find_first_of(kApart, at), text.size());
        // a stream, not std::from_chars: Apple's libc++ has from_chars for floats only from macOS 26 (nor strtof: the language's decimal point)
        std::istringstream in{std::string(text.substr(at, end - at))};
        in.imbue(std::locale::classic());
        float v = 0;
        if (!(in >> v) || in.peek() != std::istringstream::traits_type::eof() || !std::isfinite(v)) return std::nullopt;
        at = end;
        return v;
    };
    const auto skip = [&](int count) {
        for (int i = 0; i < count; ++i)
            if (!number()) return false;
        return true;
    };
    if (how == "INCLUDE") {  // how the lamp dims when it is tilted: not used
        const auto geometry = number(), pairs = number();
        if (!geometry || !pairs || *pairs < 0 || *pairs > 1000 || !skip(static_cast<int>(*pairs) * 2)) return fail("broken TILT data");
    }
    // lamps, lumens, multiplier, vertical and horizontal angles, type, units, width, length, height; ballast, future use, watts
    float head[13];
    for (float& v : head) {
        const auto n = number();
        if (!n) return fail("the numbers after TILT are missing");
        v = *n;
    }
    if (head[3] < 1 || head[4] < 1 || head[3] > 10000 || head[4] > 10000) return fail("no angles");
    if (static_cast<int>(head[5]) != 1) return fail("only type C photometry (lamps, street lights) is read, not types A and B (headlights, floodlights)");
    const auto angles = [&](size_t count, std::vector<float>& to) {
        for (size_t i = 0; i < count; ++i) {
            const auto n = number();
            if (!n || (!to.empty() && *n <= to.back())) return false;
            to.push_back(*n);
        }
        return true;
    };
    if (!angles(static_cast<size_t>(head[3]), out.vertical) || !angles(static_cast<size_t>(head[4]), out.horizontal)) return fail("broken angles");
    const size_t values = out.vertical.size() * out.horizontal.size();
    out.candela.reserve(values);
    for (size_t i = 0; i < values; ++i) {
        const auto n = number();
        if (!n) return fail("it ends before the last value");
        out.candela.push_back(std::max(*n, 0.0f));
        out.most = std::max(out.most, out.candela.back());
    }
    return out.most > 0.0f || fail("it gives no light");
}

TextureData lightProfileTexture(const LightProfile& profile) {
    TextureData t;
    t.width = profile.horizontal.size() > 1 ? 256 : 1;
    t.height = 256;
    t.format = TextureFormat::RGBA16F;
    t.srgb = false;
    t.lightProfile = true;
    std::vector<uint8_t> pixels;
    pixels.reserve(size_t{t.width} * t.height * 8);
    for (uint32_t y = 0; y < t.height; ++y)
        for (uint32_t x = 0; x < t.width; ++x) {
            const float v = 180.0f * (1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(t.height));
            const float h = 360.0f * ((static_cast<float>(x) + 0.5f) / static_cast<float>(t.width) - 0.5f);
            const uint16_t light = floatToHalf(profile.at(v, h) / profile.most), one = floatToHalf(1.0f);
            for (const uint16_t c : {light, light, light, one}) {
                pixels.push_back(static_cast<uint8_t>(c & 0xff));
                pixels.push_back(static_cast<uint8_t>(c >> 8));
            }
        }
    t.mips.push_back(std::move(pixels));
    return t;
}

}  // namespace me
