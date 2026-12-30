// Edit > Project Settings: settings of the game (ProjectSettings/*.json). Core pages here,
// module pages (Physics, ...) come from the modules.
#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <type_traits>

#include <imgui.h>

#include "AssetPicker.h"
#include "MapService.h"
#include "MapsPanel.h"
#include "PlayService.h"
#include "ProjectSettingsPanel.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/packages/Package.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Widgets.h"
#include "me/core/Log.h"
#include "me/render/LoadingPicture.h"
#include "me/netcode/NetworkSettings.h"
#include "me/rendering/RenderingSettings.h"

namespace me::editor {

using nlohmann::json;

namespace {

bool inputText(const char* label, std::string& value, size_t capacity = 128) {
    std::vector<char> buf(capacity, 0);
    std::strncpy(buf.data(), value.c_str(), capacity - 1);
    if (!ImGui::InputText(label, buf.data(), capacity)) return false;
    value = buf.data();
    return true;
}

void help(const char* text) {
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
}

// A combo over a list of (value, label, tooltip).
template <class T>
struct Choice {
    T value;
    const char* label;
    const char* help;
};
template <class T, size_t N>
bool choiceCombo(const char* label, T& value, const Choice<T> (&choices)[N]) {
    const Choice<T>* current = &choices[0];
    for (const Choice<T>& c : choices)
        if (c.value == value) current = &c;
    bool changed = false;
    if (ImGui::BeginCombo(label, tr(current->label))) {
        for (const Choice<T>& c : choices) {
            if (ImGui::Selectable(tr(c.label), c.value == value)) {
                value = c.value;
                changed = true;
            }
            if (c.help && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(c.help));
        }
        ImGui::EndCombo();
    }
    if (current->help) help(tr(current->help));
    return changed;
}

// Project Settings > Rendering > Shadows (ShadowSettings in ProjectSettings.h).
bool drawShadowSettings(ShadowSettings& s) {
    bool changed = false;
    ImGui::Spacing();
    ImGui::SeparatorText(tr("Shadows"));
    changed |= ImGui::Checkbox(tr("Enable shadows"), &s.enabled);
    help(tr("Shadow maps of the main light (cascades) and of point, spot and area lights that have castShadows on."));
    ImGui::BeginDisabled(!s.enabled);

    static const Choice<ShadowFilter> filters[] = {
        {ShadowFilter::HardwarePCF, "Hardware PCF",
         "The GPU compares depths and blends 2x2 texels per sample. Fast, the default; the kernel below softens edges."},
        {ShadowFilter::PCSS, "PCSS (soft sun shadows)",
         "Percentage-closer soft shadows: sharp where an object touches the ground, softer farther away. About 32 samples per pixel for "
         "the main light; local lights use PCF."},
    };
    changed |= choiceCombo(tr("Filter"), s.filter, filters);
    static const Choice<uint32_t> kernels[] = {
        {1, "1 tap (hard)", nullptr}, {3, "3x3 (4 taps)", nullptr}, {5, "5x5 (9 taps)", nullptr}, {7, "7x7 (16 taps)", nullptr}};
    changed |= choiceCombo(tr("PCF kernel"), s.pcfKernel, kernels);
    help(tr("Texels blended at a shadow edge. Wider is softer and costs more samples per pixel and light."));
    static const Choice<ShadowPrecision> precisions[] = {
        {ShadowPrecision::Depth16, "16-bit", "16-bit halves the memory of the shadow maps; 32-bit avoids banding over long distances."},
        {ShadowPrecision::Depth32, "32-bit", "16-bit halves the memory of the shadow maps; 32-bit avoids banding over long distances."},
    };
    changed |= choiceCombo(tr("Depth precision"), s.precision, precisions);
    static const Choice<uint32_t> sizes[] = {{512, "512", nullptr},   {1024, "1024", nullptr}, {2048, "2048", nullptr},
                                             {4096, "4096", nullptr}, {8192, "8192", nullptr}, {16384, "16384", nullptr}};

    ImGui::SeparatorText(tr("Main light (cascades)"));
    int cascades = static_cast<int>(s.cascadeCount);
    if (ImGui::SliderInt(tr("Cascades"), &cascades, 1, 4)) {
        s.cascadeCount = static_cast<uint32_t>(cascades);
        changed = true;
    }
    help(tr("Slices of the view, each with its own shadow map: more cascades keep shadows sharp both near and far."));
    static const Choice<uint32_t> cascadeSizes[] = {{512, "512", nullptr}, {1024, "1024", nullptr}, {2048, "2048", nullptr},
                                                    {4096, "4096", nullptr}, {8192, "8192", nullptr}};
    changed |= choiceCombo(tr("Cascade resolution"), s.cascadeResolution, cascadeSizes);
    changed |= ui::sliderFloat(tr("Shadow distance"), &s.distance, 10.0f, 1000.0f, "%.0f m", 1.0f, 100000.0f, 1.0f);
    help(tr("No main light shadows beyond this distance from the camera. Shorter = sharper shadows."));
    changed |= ui::sliderFloat(tr("Cascade split"), &s.cascadeSplit, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f, 0.01f);
    help(tr("0: even slices, 1: logarithmic (much more detail near the camera)."));
    float fade = s.fadeRange * 100.0f;
    if (ui::sliderFloat(tr("Fade out"), &fade, 0.0f, 50.0f, "%.0f %%", 0.0f, 100.0f, 0.5f)) {
        s.fadeRange = fade / 100.0f;
        changed = true;
    }
    help(tr("Part of the shadow distance over which shadows fade out instead of ending abruptly."));
    ImGui::BeginDisabled(s.filter != ShadowFilter::PCSS);
    changed |= ui::sliderFloat(tr("Sun size"), &s.sunAngle, 0.1f, 5.0f, "%.2f°", 0.01f, 20.0f, 0.01f);
    help(tr("PCSS: the sun's apparent diameter. Bigger = softer penumbras (the real sun: about 0.5°)."));
    ImGui::EndDisabled();
    changed |= ImGui::Checkbox(tr("Fit cascades to the visible depth"), &s.fitToDepth);
    help(tr("The cascades cover only the depth range the camera really sees (measured on the GPU): much sharper shadows indoors, in forests "
            "and streets; outdoors with a far horizon the same as without."));
    static const Choice<CascadeUpdate> updates[] = {
        {CascadeUpdate::EveryFrame, "Every frame", "Every cascade is drawn every frame."},
        {CascadeUpdate::Staggered, "Staggered",
         "The nearest cascade every frame, the farther ones in turn (one per frame): cheaper, the same frame time every frame. Far "
         "shadows of moving objects lag a frame or two."},
    };
    changed |= choiceCombo(tr("Cascade updates"), s.cascadeUpdate, updates);
    changed |= ui::sliderFloat(tr("Sun direction step"), &s.sunDirectionStep, 0.0f, 2.0f, "%.2f°", 0.0f, 180.0f, 0.01f);
    help(tr("0: shadows follow the sun every frame. Above 0: the shadows' sun moves in steps of this angle, so shadow edges stand still under "
            "a slowly turning sun (day cycle) and move together at each step."));

    ImGui::SeparatorText(tr("Contact shadows"));
    changed |= ImGui::Checkbox(tr("Enable contact shadows"), &s.contact.enabled);
    help(tr("Short rays marched through the depth buffer towards the sun: small, sharp shadows where objects touch the ground. Turns on the "
            "depth prepass. Steps per quality level (Quality > Contact shadow steps)."));
    ImGui::BeginDisabled(!s.contact.enabled);
    changed |= ui::sliderFloat(tr("Ray length"), &s.contact.length, 0.05f, 2.0f, "%.2f m", 0.01f, 10000.0f, 0.01f);
    changed |= ui::sliderFloat(tr("Thickness"), &s.contact.thickness, 0.01f, 1.0f, "%.2f m", 0.005f, 10000.0f, 0.01f);
    help(tr("How thick objects are assumed to be. Lower it if thin things (leaves, fences) cast long false shadows; raise it if contact "
            "shadows break up under thick objects."));
    changed |= ui::sliderFloat(tr("Contact shadow distance"), &s.contact.distance, 5.0f, 200.0f, "%.0f m", 1.0f, 1000000.0f, 1.0f);
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("Point, spot and area lights"));
    changed |= choiceCombo(tr("Atlas size"), s.atlasSize, sizes);
    help(tr("One shadow texture shared by all local lights. A spot light takes one tile, a point or area light six."));
    int maxLocal = static_cast<int>(s.maxLocalShadows);
    if (ui::sliderInt(tr("Max shadowed lights"), &maxLocal, 0, 64, "%d", 0)) {
        s.maxLocalShadows = static_cast<uint32_t>(maxLocal);
        changed = true;
    }
    help(tr("Local lights with castShadows that get shadows in one view (the biggest on screen win); the others light without shadows."));
    changed |= ImGui::Checkbox(tr("Cache static shadows"), &s.cacheLocalShadows);
    help(tr("A light's shadow is redrawn only when something in its range moves or changes. Big win for many static lamps."));

    ImGui::SeparatorText(tr("Bias"));
    changed |= ui::sliderFloat(tr("Depth bias"), &s.depthBias, 0.0f, 5.0f, "%.2f", 0.0f, 10000.0f, 0.01f);
    help(tr("Pushes casters away from the light (in shadow-map texels). Raise it if lit surfaces show stripes (acne); too high detaches "
            "shadows from objects."));
    changed |= ui::sliderFloat(tr("Normal bias"), &s.normalBias, 0.0f, 5.0f, "%.2f", 0.0f, 20.0f, 0.01f);
    help(tr("Moves the shadow lookup off the surface along its normal (in texels). Fixes acne on slopes."));

    const double bytes = s.precision == ShadowPrecision::Depth16 ? 2.0 : 4.0;
    const double mb = (static_cast<double>(s.cascadeCount) * s.cascadeResolution * s.cascadeResolution +
                       static_cast<double>(s.atlasSize) * s.atlasSize) * bytes / (1024.0 * 1024.0);
    ImGui::TextDisabled("%s", trf("Shadow map memory: {:.0f} MB", mb).c_str());
    ImGui::EndDisabled();
    ui::hint(tr("Per light: castShadows and shadowStrength on the light components. Per object: Cast shadows on the Model."));
    return changed;
}

}  // namespace

json ProjectSettingsPanel::state() {
    json j = context_.editor.projectSettings().toJson();
    j.erase("Packages");  // enabling / installing packages is an action (Package Manager), not undone
    json maps = json::array();
    for (const MapDefinition& m : context_.maps.registry().maps()) {
        json one = m.toJson();
        one["$id"] = m.id;
        maps.push_back(std::move(one));
    }
    const MapDefinition* def = context_.maps.registry().defaultMap();
    return json{{"settings", std::move(j)}, {"maps", std::move(maps)}, {"defaultMap", def ? def->name : std::string()}};
}

void ProjectSettingsPanel::restore(const json& state) {
    if (state["maps"] != this->state()["maps"]) {
        std::vector<MapDefinition> maps;
        for (const json& one : state["maps"]) {
            MapDefinition m;
            std::string error;
            if (!m.fromJson(one, &error)) {
                logWarn("{}", error);
                continue;
            }
            m.id = one.value("$id", AssetId(0));
            maps.push_back(std::move(m));
        }
        std::string error;
        if (!context_.maps.save(maps, state.value("defaultMap", std::string()), &error)) logError("{}", error);
    }
    // exactly as captured: fromJson merges (keys and sections it is not given stay), undo must also take away what an
    // edit added (a section written for the first time)
    const json& all = state["settings"];
    const json known = ProjectSettings().toJson();  // the sections the engine knows (Player, ...): fromJson loads them
    auto& sections = context_.editor.projectSettings().sections;
    for (auto it = sections.begin(); it != sections.end();) {
        if (!known.contains(it->first) && !all.contains(it->first) && it->first != "Packages") it = sections.erase(it);
        else ++it;
    }
    for (const auto& [name, j] : all.items())
        if (!known.contains(name)) sections[name] = j;
    context_.editor.projectSettings().fromJson(all);
    context_.editor.saveProjectSettings();
    dirty_ = false;
}

void ProjectSettingsPanel::show(const std::string& page) {
    page_ = page;
    context_.editor.focusWindow("ProjectSettings");
}

bool ProjectSettingsPanel::drawIcon(uint64_t& icon) {
    const bool changed = assets_.field("icon", icon, 1u << static_cast<uint32_t>(AssetType::Texture));
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(tr("Icon"));
    help(tr("The picture of the game in builds: of its executable (Windows, macOS), window, taskbar button and, in a web build, browser tab. "
            "A square picture of 256 x 256 pixels or more, best with a transparent background; the build makes every size from it. "
            "None: the system's icon."));
    if (const AssetInfo* info = icon ? context_.editor.assets().find(icon) : nullptr) {
        // as a folder, the taskbar and a title bar show it
        const float scale = ImGui::GetFontSize() / 16.0f;
        for (const float size : {48.0f, 32.0f, 16.0f}) {
            const float side = std::round(size * scale);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            assets_.drawPicture(info, at, ImVec2(at.x + side, at.y + side), 0.0f);
            ImGui::Dummy(ImVec2(side, side));
            if (size > 16.0f) ImGui::SameLine();
        }
    }
    return changed;
}

bool ProjectSettingsPanel::drawLoadingScreen(LoadingScreenSettings& s) {
    bool changed = assets_.field("loadingScreen", s.document, 1u << static_cast<uint32_t>(AssetType::UiDocument));
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(tr("UI document"));
    help(tr("The game's UI document shown while a map loads or the game's code works behind the screen (C#: LoadingScreen.Run). It reads "
            "$progress (0 to 1), $busy, $step and $map. None: the engine draws the screen, with the look above. A map can have a document of its own."));
    if (!s.document) {
        changed |= ImGui::Checkbox(tr("Draw the engine's screen"), &s.builtIn);
        help(tr("Off: the engine draws nothing, the game's code does it from LoadingScreen.IsShown and LoadingScreen.Progress."));
    }
    changed |= ui::sliderFloat(tr("Fade in"), &s.fadeIn, 0.0f, 2.0f, "%.2f s", 0.0f, FLT_MAX, 0.05f);
    changed |= ui::sliderFloat(tr("Fade out"), &s.fadeOut, 0.0f, 2.0f, "%.2f s", 0.0f, FLT_MAX, 0.05f);
    changed |= ui::sliderFloat(tr("Longest wait for the picture"), &s.longestWait, 0.0f, 120.0f, s.longestWait > 0.0f ? "%.0f s" : tr("no limit"), 0.0f, FLT_MAX, 1.0f);
    help(tr("The screen stays until the models and textures in view are there, at most this long; what is missing then appears later. "
            "0: until everything is there."));
    changed |= ImGui::Checkbox(tr("A local game waits behind the screen"), &s.pauseLocalGame);
    help(tr("Alone in a local game: the world stands still until the player sees the new map. In a game with others the server never "
            "waits; its code hears of a player who sees the map with the event PlayerLoaded."));
    changed |= ImGui::Checkbox(tr("One picture on a split screen"), &s.shareScreen);
    help(tr("While everybody on this screen waits, one picture covers the whole window. Off: each player's part has its own."));
    if (ImGui::TreeNode(tr("Work in pieces (Work.Yield)"))) {
        changed |= ui::sliderFloat(tr("Work per frame"), &s.frameMs, 0.5f, 16.0f, "%.1f ms", 0.1f, FLT_MAX, 0.1f);
        help(tr("What the jobs of the game's client code that use Work.Yield get of a frame while the game is visible."));
        changed |= ui::sliderFloat(tr("Work per frame behind the screen"), &s.coveredFrameMs, 5.0f, 100.0f, "%.0f ms", 0.1f, FLT_MAX, 1.0f);
        help(tr("More is done sooner, but the picture of the loading screen moves less smoothly."));
        float share = s.tickShare * 100.0f;
        if (ui::sliderFloat(tr("Work per server tick"), &share, 5.0f, 100.0f, "%.0f %%", 0.1f, FLT_MAX, 1.0f)) {
            s.tickShare = share / 100.0f;
            changed = true;
        }
        help(tr("What the jobs of the server's code that use Work.Yield get of a tick."));
        changed |= ui::sliderFloat(tr("Wait for a player's screen"), &s.answerTimeout, 0.0f, 5.0f, "%.1f s", 0.0f, FLT_MAX, 0.1f);
        help(tr("Net.LoadingScreen: the server does its work once the player's picture is covered, after this time in any case."));
        changed |= ui::sliderFloat(tr("Longest loading of a player"), &s.loadingTimeout, 0.0f, 300.0f, s.loadingTimeout > 0.0f ? "%.0f s" : tr("no limit"), 0.0f, FLT_MAX, 1.0f);
        help(tr("After this time the server counts a player as playing (PlayerLoaded) even if their game says it still loads: nobody stays "
                "safe behind a loading screen for ever. 0: no limit."));
        ImGui::TreePop();
    }
    return changed;
}

bool ProjectSettingsPanel::drawStartScreen(StartScreenSettings& s, const ScreenLook& look) {
    bool changed = ImGui::Checkbox(tr("Show the engine's logo"), &s.engineLogo);
    help(tr("\"Made with Multi Engine\" when a built game starts, while it loads and prepares its shaders. The engine's license wants the logo "
            "in every published game: here, or in its main menu."));
    if (!s.engineLogo) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.3f, 1.0f));
        ImGui::TextWrapped("%s", tr("Put the logo in your main menu: the engine's license asks for it. The pictures and a ready UI document are in "
                                    "Package Manager > UI > Samples > Engine Logo."));
        ImGui::PopStyleColor();
        return changed;
    }
    changed |= assets_.field("startDocument", s.document, 1u << static_cast<uint32_t>(AssetType::UiDocument));
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(tr("UI document"));
    help(tr("A UI document of the game instead of the picture above, with animations and everything else a document can do; it reads $progress, "
            "$busy and $step like a loading screen. The engine's logo stays in its corner."));
    if (s.document || look.picture) {
        const char* corners[] = {tr("Bottom right"), tr("Bottom left"), tr("Top right"), tr("Top left")};
        int corner = static_cast<int>(s.corner);
        if (ImGui::Combo(tr("Engine's logo"), &corner, corners, 4)) {
            s.corner = static_cast<ScreenCorner>(corner);
            changed = true;
        }
        float size = s.logoSize * 100.0f;
        if (ui::sliderFloat(tr("Size of the engine's logo"), &size, 10.0f, 40.0f, "%.0f %%", 10.0f, 100.0f, 1.0f)) {
            s.logoSize = size / 100.0f;
            changed = true;
        }
        help(tr("Its width, as a part of the screen's."));
    }
    changed |= ui::sliderFloat(tr("Shown for at least"), &s.seconds, 1.0f, 10.0f, "%.1f s", 1.0f, FLT_MAX, 0.1f);
    help(tr("The game loads meanwhile. When that takes longer, the start screen gives way to the game's own loading screen, or stays when it has none. "
            "The whole logo is seen for a second in any case."));
    ImGui::PushID("start");  // (the loading screen has the same two)
    changed |= ui::sliderFloat(tr("Fade in"), &s.fadeIn, 0.0f, 2.0f, "%.2f s", 0.0f, FLT_MAX, 0.05f);
    changed |= ui::sliderFloat(tr("Fade out"), &s.fadeOut, 0.0f, 2.0f, "%.2f s", 0.0f, FLT_MAX, 0.05f);
    ImGui::PopID();
    return changed;
}

namespace {

bool colorEdit(const char* label, uint32_t& value) {
    float rgb[] = {static_cast<float>((value >> 16) & 0xFF) / 255.0f, static_cast<float>((value >> 8) & 0xFF) / 255.0f, static_cast<float>(value & 0xFF) / 255.0f};
    if (!ImGui::ColorEdit3(label, rgb, ImGuiColorEditFlags_DisplayHex)) return false;
    value = 0;
    for (const float part : rgb) value = value << 8 | static_cast<uint32_t>(std::lround(std::clamp(part, 0.0f, 1.0f) * 255.0f));
    return true;
}

bool percentSlider(const char* label, float& value, float least) {
    float shown = value * 100.0f;
    if (!ui::sliderFloat(label, &shown, least, 100.0f, "%.0f %%", least, 100.0f, 1.0f)) return false;
    value = shown / 100.0f;
    return true;
}

}  // namespace

// The bar and what is written around it.
bool ProjectSettingsPanel::drawScreenBar(ScreenLook& s) {
    bool changed = false;
    ScreenBarLook& b = s.bar;
    const char* kinds[] = {tr("Bar"), tr("Along the lower edge"), tr("None")};
    int kind = static_cast<int>(b.kind);
    if (ImGui::Combo(tr("Progress"), &kind, kinds, 3)) {
        b.kind = static_cast<ScreenProgress>(kind);
        changed = true;
    }
    changed |= percentSlider(tr("Height on the screen"), b.y, 0.0f);
    help(tr("Where the bar and its captions are: 0 % is the upper edge, 100 % the lower one."));
    if (b.kind != ScreenProgress::Off) {
        if (b.kind == ScreenProgress::Bar) changed |= percentSlider(tr("Width of the bar"), b.width, 2.0f);
        changed |= ui::sliderFloat(tr("Thickness of the bar"), &b.thickness, 1.0f, 40.0f, "%.0f px", 1.0f, FLT_MAX, 1.0f);
        help(tr("On a screen 900 pixels high; it grows with the screen."));
        if (b.kind == ScreenProgress::Bar) changed |= percentSlider(tr("Round ends"), b.rounding, 0.0f);
        changed |= ImGui::Checkbox(tr("Bar in its own colors"), &b.ownColors);
        help(tr("Off: the bar has the accent color, on a faint line."));
        if (b.ownColors) {
            changed |= colorEdit(tr("Color of the bar"), b.color);
            changed |= colorEdit(tr("Color behind the bar"), b.trackColor);
        }
    }
    if (!ImGui::TreeNodeEx(tr("Captions"), ImGuiTreeNodeFlags_DefaultOpen)) return changed;
    ScreenTextLook& t = s.text;
    changed |= ImGui::Checkbox(tr("Say what loads"), &t.steps);
    changed |= ImGui::Checkbox(tr("Percent"), &t.percent);
    changed |= ImGui::Checkbox(tr("Explain the first launch"), &t.firstLaunch);
    help(tr("The line below the bar while the first launch prepares its shaders, which takes longer than any launch after it."));
    if (t.steps || t.percent || t.firstLaunch) {
        changed |= assets_.field("captionFont", t.font, 1u << static_cast<uint32_t>(AssetType::Font));
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(tr("Font"));
        help(tr("None: the engine's font. Needs the package UI (me.ui)."));
        changed |= ui::sliderFloat(tr("Text size"), &t.size, 8.0f, 60.0f, "%.0f px", 4.0f, FLT_MAX, 1.0f);
        help(tr("On a screen 900 pixels high; it grows with the screen."));
        changed |= ImGui::Checkbox(tr("Text in its own color"), &t.ownColor);
        if (t.ownColor) changed |= colorEdit(tr("Text color"), t.color);
        ImGui::TextDisabled("%s", tr("Your own words (empty: the engine's, @key: a text of your translations)"));
        const auto words = [&](const char* id, const char* label, const char* engine, std::string& text) {
            ImGui::PushID(id);
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
            if (ImGui::InputTextWithHint(label, render::loadingStepText(engine).c_str(), buffer, sizeof(buffer))) {
                text = buffer;
                changed = true;
            }
            ImGui::PopID();
        };
        ScreenCaptions& c = t.captions;
        if (t.steps) {
            words("files", tr("Map files"), "Map files", c.files);
            words("map", tr("Map"), "Map", c.map);
            words("models", tr("Models"), "Models", c.models);
            words("world", tr("World"), "World", c.world);
            words("shaders", tr("Shaders"), "Shaders", c.shaders);
            words("loading", tr("Anything else"), "Loading", c.loading);
        }
        if (t.firstLaunch) words("firstLaunch", tr("First launch"), render::firstLaunchNote().c_str(), c.firstLaunch);
    }
    ImGui::TreePop();
    return changed;
}

bool ProjectSettingsPanel::drawScreenLook(ScreenLook& s) {
    bool changed = false;
    const auto texture = [&](const char* id, uint64_t& value, const char* label) {
        changed |= assets_.field(id, value, 1u << static_cast<uint32_t>(AssetType::Texture));
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(label);
    };
    const auto percent = [&](const char* label, float& value, float least) { changed |= percentSlider(label, value, least); };
    const auto color = [&](const char* label, uint32_t& value) { changed |= colorEdit(label, value); };
    const auto choice = [&](const char* label, auto& value, std::initializer_list<const char*> names) {
        int index = static_cast<int>(value);
        if (!ImGui::Combo(label, &index, names.begin(), static_cast<int>(names.size()))) return;
        value = static_cast<std::remove_reference_t<decltype(value)>>(index);
        changed = true;
    };
    texture("screenPicture", s.picture, tr("Your picture"));
    help(tr("The game's logo or title in the middle of the start screen and the loading screen, best with a transparent background. "
            "\"Made with Multi Engine\" is then a small one in a corner of the start screen. None: the engine's logo is in the middle."));
    if (s.picture) {
        percent(tr("Size"), s.pictureSize, 5.0f);
        help(tr("The part of the screen the picture fills at most, across and down."));
        choice(tr("Movement"), s.motion, {tr("Still"), tr("Zoom"), tr("Rise"), tr("Breathe")});
    }
    texture("screenBackground", s.background, tr("Background picture"));
    help(tr("Covers the whole screen; what does not fit is cut off. It gets darker towards the edge with the bar, in the color below."));
    if (s.background) changed |= ImGui::Checkbox(tr("Comes slowly closer"), &s.backgroundDrift);
    color(tr("Background color"), s.backgroundColor);
    help(tr("Texts and the engine's logo are light on a dark color and dark on a light one."));
    color(tr("Accent color"), s.accentColor);
    if (!s.background) percent(tr("Glow"), s.glow, 0.0f);
    changed |= drawScreenBar(s);
    return changed;
}

void ProjectSettingsPanel::draw() {
    const Project& project = context_.editor.project();
    ImGui::SetNextWindowSize(ImVec2(760, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Project Settings", "ProjectSettings").c_str(), &context_.editor.windowOpen("ProjectSettings"))) {
        ImGui::End();
        return;
    }
    undoService().bind(undo_);
    // pages: the engine's, then those of the enabled modules
    struct Page {
        std::string name;
        EditorPackage* module;
        std::string package{};  // of C# pages: whose
    };
    std::vector<Page> pages = {{"Player", nullptr},     {"Maps", nullptr},      {"Input", nullptr},   {"Network", nullptr},
                               {"Prediction", nullptr}, {"Rendering", nullptr}, {"Packages", nullptr}};
    context_.forEachPackage("settingsPages", [&](EditorPackage& m) {
        for (auto& n : m.settingsPages()) pages.push_back({n, &m});
    });
    // pages of the game's (and packages') C# editor code: ProjectSettingsPage
    const size_t firstManaged = pages.size();
    const std::vector<ManagedPage>& managed = host_.managedPages();
    for (const ManagedPage& p : managed)
        if (std::none_of(pages.begin(), pages.end(), [&](const Page& q) { return q.name == p.name; })) pages.push_back({p.name, nullptr, p.package});
    if (std::none_of(pages.begin(), pages.end(), [&](const Page& p) { return p.name == page_; })) page_ = "Player";

    if (ImGui::BeginChild("pages", ImVec2(170, 0), ImGuiChildFlags_Borders)) {
        for (size_t i = 0; i < pages.size(); ++i) {
            const Page& p = pages[i];
            if (i == firstManaged) ImGui::Separator();  // the game's own pages
            // the game's pages keep their names (no translation of the engine's texts); a package translates its own
            const char* label = i < firstManaged ? tr(p.name.c_str()) : p.package.empty() ? p.name.c_str() : trIn(p.package.c_str(), p.name.c_str());
            if (ImGui::Selectable(label, page_ == p.name)) page_ = p.name;
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("page");
    const bool managedPage = std::any_of(pages.begin() + static_cast<std::ptrdiff_t>(firstManaged), pages.end(),
                                         [&](const Page& p) { return p.name == page_; });
    ImGui::TextUnformatted(managedPage ? page_.c_str() : tr(page_.c_str()));
    ImGui::Separator();
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);

    ProjectSettings& s = context_.editor.projectSettings();
    bool changed = false;
    if (page_ == "Player") {
        ImGui::TextWrapped("%s", tr("How the game presents itself: the name players see and the game window."));
        changed |= inputText(tr("Product name"), s.player.productName);
        help(tr("Window title and the name of the game. Empty: the project name."));
        changed |= inputText(tr("Company"), s.player.company);
        changed |= inputText(tr("Version"), s.player.version, 32);
        changed |= drawIcon(s.player.icon);
        ImGui::SeparatorText(tr("Game type"));
        {
            const char* types[] = {tr("Multiplayer (dedicated server)"), tr("Singleplayer (local server)"), tr("Both")};
            int type = static_cast<int>(s.player.gameType);
            if (ImGui::Combo(tr("Game type"), &type, types, 3)) {
                s.player.gameType = static_cast<GameType>(type);
                changed = true;
                host_.gameTypeChanged();
            }
            help(tr("Multiplayer: a dedicated server and clients; the server's code never reaches players. Singleplayer: the game client runs "
                    "the server in its own process (a local server), the build has no server. Both: a local game and a dedicated server. "
                    "The game's code is the same in every case (Scripts/Shared, Server, Client)."));
            const char* modes[] = {tr("Auto"), tr("Menu (the game's code decides)")};
            int mode = static_cast<int>(s.player.startMode);
            if (ImGui::Combo(tr("Start mode"), &mode, modes, 2)) {
                s.player.startMode = static_cast<StartMode>(mode);
                changed = true;
                host_.startModeChanged();
            }
            help(tr("Auto: a singleplayer game starts a local game on the default map, a multiplayer game connects to the server at once. "
                    "Menu: the client stays offline and the game's code calls Session.StartLocal or Session.Connect (a main menu)."));
            const char* playModes[] = {tr("As the game"), tr("Auto"), tr("Menu (the game's code decides)")};
            int playMode = s.player.playStartModeSet ? 1 + static_cast<int>(s.player.playStartMode) : 0;
            if (ImGui::Combo(tr("Start mode in play mode"), &playMode, playModes, 3)) {
                s.player.playStartModeSet = playMode > 0;
                s.player.playStartMode = playMode == 2 ? StartMode::Menu : StartMode::Auto;
                changed = true;
            }
            help(tr("Play mode (F5) only. As the game: like Start mode. E.g. the game opens its main menu (Start mode: Menu) while "
                    "F5 puts every test client into the game at once (Auto)."));
            if (s.player.gameType == GameType::Singleplayer) {
                changed |= ImGui::Checkbox(tr("Host co-op"), &s.player.hostCoop);
                help(tr("The player may open their local game to friends (Session.OpenToNetwork), and friends join it with Session.Connect. "
                        "The build stays the client alone; the game's server code is in it anyway. A game of type Both always may."));
            }
        }
        ImGui::SeparatorText(tr("Window"));
        changed |= ImGui::DragInt(tr("Width"), &s.player.windowWidth, 4.0f, 320, 16384);
        changed |= ImGui::DragInt(tr("Height"), &s.player.windowHeight, 4.0f, 240, 16384);
        changed |= ImGui::Checkbox(tr("Fullscreen"), &s.player.fullscreen);
        changed |= ImGui::Checkbox(tr("V-Sync"), &s.player.vsync);
        help(tr("Wait for the monitor's refresh: no tearing, frame rate limited to the refresh rate."));
        changed |= ImGui::Checkbox(tr("HDR"), &s.player.hdr);
        help(tr("Show the game in HDR on displays that have it (HDR10 or scRGB; it must be on in the system's settings too), else as an ordinary "
                "picture. The player's own choice comes first (C#: DisplaySettings.ApplyHdr). The editor's views are never HDR."));
        if (s.player.hdr) {
            const auto nits = [&](const char* label, float& value, const char* zero) {
                if (ImGui::DragFloat(label, &value, 1.0f, 0.0f, 10000.0f, value > 0.0f ? "%.0f nits" : zero)) {
                    value = std::max(value, 0.0f);
                    changed = true;
                }
            };
            nits(tr("Paper white"), s.player.hdrPaperWhite, tr("as the display"));
            help(tr("How bright a white surface in the scene is, and with it the whole picture. 0: the system's white for ordinary windows."));
            nits(tr("Peak brightness"), s.player.hdrPeak, tr("as the display"));
            help(tr("How bright the brightest highlights get. 0: what the display reports, 1000 nits when it reports nothing."));
            nits(tr("UI brightness"), s.player.hdrUi, tr("as paper white"));
            help(tr("How bright the UI's white is. 0: as paper white."));
        }
        if (ImGui::DragInt(tr("Frame rate limit"), &s.player.frameRateLimit, 1.0f, 0, INT_MAX, s.player.frameRateLimit > 0 ? "%d FPS" : tr("none"))) {
            s.player.frameRateLimit = std::max(s.player.frameRateLimit, 0);
            changed = true;
        }
        help(tr("The most frames per second a game client draws, and the editor in play mode. 0: no limit. "
                "The game can change it while it runs (C#: DisplaySettings.FrameRateLimit), e.g. from its settings menu."));
        ImGui::SeparatorText(tr("Look of the start and loading screens"));
        screenPreview_.draw(s.player, std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 34.0f), context_.editor.packages(), context_.editor.renderer());
        changed |= drawScreenLook(s.player.loadingScreen.look);
        ImGui::SeparatorText(tr("Start screen"));
        if (drawStartScreen(s.player.startScreen, s.player.loadingScreen.look)) {
            changed = true;
            host_.startModeChanged();  // AGENTS.md says where the logo is
        }
        ImGui::SeparatorText(tr("Loading screen"));
        changed |= drawLoadingScreen(s.player.loadingScreen);
        ImGui::SeparatorText(tr("Prefs (local settings)"));
        changed |= ImGui::Checkbox(tr("Prefs in the game folder"), &s.player.prefsInGameFolder);
        help(tr("Off: each player's settings (Prefs in C#) are in their user folder, e.g. %APPDATA%\\Company\\Game\\prefs.json. "
                "On: in Saved/prefs.json next to the game, for portable games. The game folder may be read-only (Program Files) "
                "and is replaced by updates, so leave it off unless the game is portable."));
        ImGui::SeparatorText(tr("Content in builds"));
        changed |= ImGui::Checkbox(tr("Pack content"), &s.player.packContent);
        help(tr("On: a game build's content (scenes, meshes, textures, sounds, shaders) is packed into a few compressed .mepak "
                "files next to the executable: smaller, quicker to copy and install, and nobody edits the files by accident. "
                "Off: loose files, as in the project, for looking into a build."));
        if (s.player.packContent) {
            changed |= ImGui::SliderInt(tr("Compression"), &s.player.contentCompression, 1, 19);
            help(tr("1: fast builds, larger files. 19: the smallest files, slow builds. The game unpacks every level equally fast."));
        }
        ImGui::SeparatorText(tr("Web builds"));
        changed |= ImGui::Checkbox(tr("Threads in the browser"), &s.player.webThreads);
        help(tr("On: the site also gets a build of the engine with threads: physics, animation and loading use several processor cores. "
                "Browsers allow it only when the web server sends the headers Cross-Origin-Opener-Policy: same-origin and "
                "Cross-Origin-Embedder-Policy: require-corp; without them the game plays the build without threads. "
                "Building takes about twice as long, players download one of the two."));
        ImGui::SeparatorText(tr("Diagnostics"));
        changed |= ImGui::Checkbox(tr("Name and FPS in builds"), &s.player.infoLineInBuilds);
        help(tr("A line in the top-left corner of a game build: the game's name, where it plays and the frames per second. "
                "Off: only while the debug overlay is open (F3 in the game)."));
        changed |= ImGui::Checkbox(tr("Debug HUD in builds"), &s.player.debugHudInBuilds);
        help(tr("The debug HUD (C# DebugHud) and overlays built on it, such as a performance overlay players open with a key to "
                "report a problem with numbers. The editor always has it; off, a game build shows it only when started with --debug-hud."));
        changed |= ImGui::Checkbox(tr("Remote profiler in builds"), &s.player.remoteProfiler);
        help(tr("The editor's Profiler (Remote) can record a running game client or dedicated server and read its performance "
                "statistics: HTTP on this computer only, with a token the game prints at start. Off: only with --remote-profiler."));
        if (s.player.remoteProfiler) changed |= ImGui::DragInt(tr("Remote profiler port"), &s.player.remoteProfilerPort, 1.0f, 1024, 65535);
    } else if (page_ == "Maps") {
        maps_.drawPage();  // writes the .map files and this section itself
    } else if (page_ == "Input") {
        ImGui::TextWrapped("%s", tr("Input actions: what the player does (Jump, Move, Look) and the keys, buttons and sticks bound to it, with hold / tap interactions and composites for axes. Client systems read them with Input.Action(\"Name\")."));
        if (ui::button(tr("Open Input Actions"))) context_.editor.focusWindow("InputActions");
        ImGui::Spacing();
        if (const nlohmann::json* input = s.findSection("Input"); input && input->contains("maps") && (*input)["maps"].is_array()) {
            for (const auto& map : (*input)["maps"]) {
                if (!map.is_object()) continue;
                const size_t actions = map.contains("actions") && map["actions"].is_array() ? map["actions"].size() : 0;
                ImGui::BulletText("%s", trf("{}: {} actions", map.value("name", std::string("?")), actions).c_str());
            }
        } else {
            ImGui::TextDisabled("%s", tr("No actions yet."));
        }
    } else if (page_ == "Network") {
        NetworkSettings n = s.get<NetworkSettings>();
        // Singleplayer: no network between players, so the port, the player limit, the snapshot budget, the
        // interpolation over the network and the handshake do not apply (Local game below does).
        const bool networked = s.player.connectsOverNetwork();  // singleplayer with host co-op: friends come over the network
        ImGui::TextWrapped("%s", tr("The authoritative server and replication. Used in play mode and by game builds."));
        if (!networked)
            ui::hint(tr("Singleplayer game (Player > Game type): settings of the network between players are hidden; the local server uses Local game below."));
        if (networked) {
        int port = n.port;
        if (ImGui::InputInt(tr("UDP port"), &port, 0) && port > 0 && port < 65536) {
            n.port = static_cast<uint16_t>(port);
            changed = true;
        }
        int tick = static_cast<int>(n.tickRate);
        if (ui::sliderInt(tr("Tick rate"), &tick, 5, 128, "%d Hz", 1, 10000)) {
            n.tickRate = static_cast<uint32_t>(tick);
            changed = true;
        }
        help(tr("Server simulation and send rate. Higher: smoother and more responsive, more CPU and bandwidth."));
        }  // networked
        changed |= ui::sliderFloat(tr("View distance"), &n.interestRadius, 10.0f, 2000.0f, "%.0f m", 1.0f, FLT_MAX, 1.0f);
        help(tr("Clients receive entities closer than this to their player (interest management)."));
        changed |= ui::sliderFloat(tr("World size"), &n.positionRange, 1024.0f, 131072.0f, "±%.0f m", 16.0f, FLT_MAX, 16.0f);
        help(tr("Entities keep their positions up to this far from the world's origin on every axis; the network sends positions farther out "
                "as the edge. A bigger world costs a bit per axis every time it doubles."));
        float positionMm = n.positionPrecision * 1000.0f;
        if (ui::sliderFloat(tr("Position precision"), &positionMm, 0.5f, 50.0f, "%.2f mm", 0.001f, 100000.0f, 0.01f)) {
            n.positionPrecision = positionMm / 1000.0f;
            changed = true;
        }
        help(tr("The step positions are rounded to when they are sent. Coarser: fewer bits for each moving entity."));
        if (networked) {
        int maxClients = static_cast<int>(n.maxClients);
        if (ImGui::DragInt(tr("Max players"), &maxClients, 1.0f, 1, INT_MAX)) {
            n.maxClients = static_cast<uint32_t>(std::max(1, maxClients));
            changed = true;
        }
        int budget = static_cast<int>(n.snapshotBudgetBytes);
        if (ImGui::DragInt(tr("Snapshot budget (bytes per tick)"), &budget, 10.0f, 0, INT_MAX, budget == 0 ? tr("no limit") : "%d")) {
            n.snapshotBudgetBytes = budget <= 0 ? 0u : static_cast<uint32_t>(std::max(budget, 200));
            changed = true;
        }
        help(tr("Unreliable data per client per tick (0: no limit). About one network packet (1200) is safe on the internet."));
        if (n.snapshotBudgetBytes != 0) {
            changed |= ImGui::Checkbox(tr("Adapt the budget to each player"), &n.adaptiveBudget.enabled);
            help(tr("Every player starts with the snapshot budget. It grows while there is more to send than fits and the connection takes it, "
                    "and shrinks when packets are lost or start to queue up."));
            if (n.adaptiveBudget.enabled) {
                changed |= ui::sliderFloat(tr("Least per player"), &n.adaptiveBudget.minKilobytesPerSecond, 1.0f, 100.0f, "%.0f KB/s", 0.0f, FLT_MAX, 1.0f);
                changed |= ui::sliderFloat(tr("Most per player"), &n.adaptiveBudget.maxKilobytesPerSecond, 0.0f, 1000.0f,
                                           n.adaptiveBudget.maxKilobytesPerSecond > 0.0f ? "%.0f KB/s" : tr("no limit"), 0.0f, FLT_MAX, 1.0f);
                help(tr("Snapshots only. What the server's own connection has to carry: this times the number of players in crowded places."));
            }
        }
        float delayMs = n.interpolationDelay * 1000.0f;
        if (ui::sliderFloat(tr("Interpolation delay"), &delayMs, 0.0f, 500.0f, "%.0f ms", 0.0f, 60000.0f, 1.0f)) {
            n.interpolationDelay = delayMs / 1000.0f;
            changed = true;
        }
        help(tr("How far behind the server clients show other entities. About two ticks hides lost packets."));
        ImGui::TextDisabled("%s", trf("Two ticks at {} Hz = {:.0f} ms", n.tickRate, 2000.0f / static_cast<float>(std::max(1u, n.tickRate))).c_str());
        }  // networked
        ImGui::SeparatorText(tr("Sleeping cells"));
        changed |= ImGui::Checkbox(tr("Sleep cells without players"), &n.sleepCells);
        help(tr("Parts of the world without players are not simulated: NPC characters stand still, game code skips them (Simulation.ShouldTick) and catches up when a player comes (the CellWoke event)."));
        ImGui::BeginDisabled(!n.sleepCells);
        changed |= ui::sliderFloat(tr("Simulation cell size"), &n.simulationCellSize, 32.0f, 1024.0f, "%.0f m", 1.0f, FLT_MAX, 1.0f);
        changed |= ui::sliderFloat(tr("Sleep delay"), &n.sleepDelay, 0.0f, 120.0f, "%.0f s", 0.0f, FLT_MAX, 1.0f);
        help(tr("How long a cell stays awake after the last player left it."));
        int farInterval = static_cast<int>(n.farTickInterval);
        if (ui::sliderInt(tr("Far tick interval"), &farInterval, 1, 20, "%d", 1)) {
            n.farTickInterval = static_cast<uint32_t>(farInterval);
            changed = true;
        }
        help(tr("Awake cells that no player sees: Simulation.ShouldTick is true every Nth tick there."));
        ImGui::EndDisabled();
        ImGui::SeparatorText(tr("Map instances"));
        int threads = static_cast<int>(n.instanceThreads);
        if (ui::sliderInt(tr("Instance threads"), &threads, 0, 32, threads == 0 ? tr("auto (CPU cores)") : "%d", 0, 1024)) {
            n.instanceThreads = static_cast<uint32_t>(threads);
            changed = true;
        }
        help(tr("Map instances tick side by side, each on one thread at a time. What game code asks of the server (moving players, opening instances, kicks) happens after every instance ticked. 1: one after another."));
        int emptyInterval = static_cast<int>(n.emptyInstanceTickInterval);
        if (ui::sliderInt(tr("Empty instance tick interval"), &emptyInterval, 1, 20, "%d", 1)) {
            n.emptyInstanceTickInterval = static_cast<uint32_t>(emptyInterval);
            changed = true;
        }
        help(tr("An instance without players ticks every Nth tick: its time runs N times slower until a player comes."));
        if (networked) {
        ImGui::SeparatorText(tr("Network time and input stream"));
        changed |= ImGui::Checkbox(tr("Always on"), &n.realtime.enabled);
        help(tr("Clients synchronize their clock with the server and send the input stream (input actions marked Network, with exact times) "
                "from the start. Off: only when a package or game code uses them (NetTime, Inputs, actions, interactions)."));
        changed |= ui::sliderFloat(tr("Input packets per second"), &n.realtime.inputSendRate, 30.0f, 240.0f, "%.0f", 1.0f, 10000.0f, 1.0f);
        help(tr("At most this many input stream packets a second (one per frame below that). Each repeats what the server has not confirmed."));
        changed |= ui::sliderFloat(tr("Max input age"), &n.realtime.maxInputAgeMs, 100.0f, 1000.0f, "%.0f ms", 0.0f, 3600000.0f, 1.0f);
        help(tr("An input may be at most this much older than the server's time when it arrives (less for players with a steady connection: "
                "their measured lag plus a margin). An older one is moved up: holding packets back gives no advantage."));
        changed |= ui::sliderFloat(tr("Input future tolerance"), &n.realtime.inputFutureMs, 0.0f, 200.0f, "%.0f ms", 0.0f, 3600000.0f, 1.0f);
        help(tr("An input from later than the server's time by more than this (a client clock running fast) is moved back."));
        changed |= ui::sliderFloat(tr("Input events per second"), &n.realtime.inputRatePerSecond, 0.0f, 240.0f, "%.0f", 0.0f, FLT_MAX, 1.0f);
        help(tr("The most events of one input channel a second (measured on their own times), more are not used and are counted in the "
                "telemetry. 0: no limit. Game code can set a channel's own rate (Inputs.SetRate)."));
        changed |= ui::sliderFloat(tr("Input events at once"), &n.realtime.inputRateBurst, 1.0f, 64.0f, "%.0f", 1.0f, FLT_MAX, 1.0f);
        help(tr("How many events of a channel may come at once before the rate applies."));
        changed |= ImGui::Checkbox(tr("Movement waits for inputs"), &n.realtime.commandsWaitForInputs);
        help(tr("The server moves a player's character by a movement command only once game code has seen every input up to the command's "
                "time (at most one tick later). An action started from an input (a dash, a jump off an enemy) then drives the same steps "
                "the player's client predicted: no correction."));
        ImGui::SeparatorText(tr("Handshake"));
        changed |= ui::sliderFloat(tr("Hello timeout"), &n.helloTimeout, 1.0f, 60.0f, "%.0f s", 0.1f, FLT_MAX, 1.0f);
        help(tr("A new connection that sends no Hello in this time is dropped."));
        changed |= ui::sliderFloat(tr("Auth timeout"), &n.authTimeout, 1.0f, 60.0f, "%.0f s", 0.1f, FLT_MAX, 1.0f);
        help(tr("How long verifying a player's sign-in may take (package me.auth: Steam, a token service) before the player is refused."));
        int pending = static_cast<int>(n.maxPendingConnections);
        if (ui::sliderInt(tr("Max pending connections"), &pending, 1, 1024, "%d", 1)) {
            n.maxPendingConnections = static_cast<uint32_t>(pending);
            changed = true;
        }
        help(tr("Connections still in the handshake at once; more are refused (server full). Protects against floods of connections that never sign in."));
        ImGui::SeparatorText(tr("Security"));
        changed |= ui::sliderFloat(tr("RPCs per second"), &n.security.rpcsPerSecond, 0.0f, 500.0f, "%.0f", 0.0f, FLT_MAX, 1.0f);
        help(tr("How many RPCs a player may call a second (0: no limit). More are dropped, and each one dropped is a strike."));
        changed |= ui::sliderFloat(tr("RPCs at once"), &n.security.rpcBurst, 1.0f, 1000.0f, "%.0f", 1.0f, FLT_MAX, 1.0f);
        help(tr("How many RPCs may come at once before the rate applies."));
        changed |= ui::sliderFloat(tr("Upload per player"), &n.security.kilobytesPerSecond, 0.0f, 2048.0f, "%.0f KB/s", 0.0f, FLT_MAX, 1.0f);
        help(tr("What a player may send a second (0: no limit). More is dropped, and each message dropped is a strike."));
        int maxMessage = static_cast<int>(std::min<uint32_t>(n.security.maxMessageKilobytes, INT_MAX));
        if (ui::sliderInt(tr("Biggest message from a player"), &maxMessage, 16, 4096, "%d KB", 1)) {
            n.security.maxMessageKilobytes = static_cast<uint32_t>(maxMessage);
            changed = true;
        }
        help(tr("A bigger message is refused before the server keeps it in memory. An RPC with its arguments is one message."));
        changed |= ui::sliderFloat(tr("Strikes before a kick"), &n.security.maxStrikes, 0.0f, 100.0f, "%.0f", 0.0f, FLT_MAX, 1.0f);
        help(tr("A malformed message or an unknown RPC is 5 points, a dropped RPC 1, a dropped message up to 2; points fade at 1 a second. "
                "At this many the player is removed (Reject code protocol). 0: never. The player of a local game has no limits."));
        int perAddress = static_cast<int>(n.security.maxConnectionsPerAddress);
        if (ui::sliderInt(tr("Connections per IP address"), &perAddress, 0, 64, perAddress == 0 ? tr("no limit") : "%d", 0, 4095)) {
            n.security.maxConnectionsPerAddress = static_cast<uint32_t>(perAddress);
            changed = true;
        }
        help(tr("Connections from one IP address at once. Players behind one router (a LAN party, a dormitory) share an address."));
        changed |= ui::sliderFloat(tr("Max rewind"), &n.security.maxRewindMs, 0.0f, 500.0f, "%.0f ms", 0.0f, 60000.0f, 1.0f);
        help(tr("Lag compensation (History.Raycast): a hitscan shot sees targets where the shooter's screen showed them, but never further "
                "back than this. A player with a higher ping must lead its targets."));
        changed |= ImGui::Checkbox(tr("Encrypt connections"), &n.security.encryption);
        help(tr("Every connection starts with a key exchange and every packet is encrypted and signed. The dedicated server keeps its key in "
                "server.key and writes the public half to server.pub: put it in client.json (\"serverKey\") so clients refuse any other server. "
                "Off: plain UDP (debugging with a packet sniffer); server and clients must agree."));
        ImGui::SeparatorText(tr("WebSocket (browsers)"));
        changed |= ImGui::Checkbox(tr("Listen for browsers"), &n.webSocket.enabled);
        help(tr("The dedicated server also takes WebSocket connections on a TCP port: players of the game's Web build join over it, in "
                "the same game as everyone over UDP (package me.net.websocket). A page served over https needs wss://: put a TLS proxy "
                "in front of the port. Also --websocket-port on the server's command line."));
        if (n.webSocket.enabled) {
            int wsPort = n.webSocket.port;
            if (ImGui::InputInt(tr("WebSocket port"), &wsPort)) {
                n.webSocket.port = static_cast<uint16_t>(std::clamp(wsPort, 1, 65535));
                changed = true;
            }
            std::string origins;
            for (const std::string& o : n.webSocket.allowedOrigins) origins += (origins.empty() ? "" : ", ") + o;
            if (inputText(tr("Allowed pages"), origins)) {
                n.webSocket.allowedOrigins.clear();
                size_t at = 0;
                while (at <= origins.size()) {
                    size_t comma = origins.find(',', at);
                    if (comma == std::string::npos) comma = origins.size();
                    std::string o = origins.substr(at, comma - at);
                    o.erase(0, o.find_first_not_of(" \t"));
                    o.erase(o.find_last_not_of(" \t") + 1);
                    if (!o.empty()) n.webSocket.allowedOrigins.push_back(o);
                    at = comma + 1;
                }
                changed = true;
            }
            help(tr("Where the game's page may be served from, comma separated (https://game.example.com): a browser on another site cannot "
                    "connect. Empty: any page. Clients outside a browser are not affected."));
        }
        ImGui::SeparatorText(tr("Crowds"));
        changed |= ImGui::Checkbox(tr("Send differences"), &n.crowd.deltaCompression);
        help(tr("Numbers (integers, positions and other quantized values) go as the difference to the value the player's client confirmed, "
                "when that is shorter. Helps most with many entities that move a little every tick."));
        changed |= ui::sliderFloat(tr("Full rate distance"), &n.crowd.fullRateDistance, 0.0f, 500.0f, "%.0f m", 0.0f, FLT_MAX, 1.0f);
        help(tr("Entities closer than this to the player are sent every tick; farther ones less often (Far send interval)."));
        int farInterval = static_cast<int>(n.crowd.farSendInterval);
        if (ui::sliderInt(tr("Far send interval"), &farInterval, 1, 8, farInterval == 1 ? tr("every tick") : "%d", 1)) {
            n.crowd.farSendInterval = static_cast<uint32_t>(farInterval);
            changed = true;
        }
        help(tr("At the view distance an entity is sent every Nth tick, in between it goes from every tick to that. Clients show such "
                "entities a little further back, so they still move smoothly. Entities of high-fidelity groups, with a HistoryShape "
                "(lag compensation) and the player's own are always sent every tick."));
        changed |= ui::sliderFloat(tr("Simplify distance"), &n.crowd.simplifyDistance, 0.0f, 500.0f,
                                   n.crowd.simplifyDistance > 0.0f ? "%.0f m" : tr("off"), 0.0f, FLT_MAX, 1.0f);
        help(tr("Entities with a CrowdMember component farther than this from a player are sent simplified: only the components that make up "
                "their look, and their places a few times a second, together with everybody's around them (about 4 bytes each). For crowds of "
                "hundreds and thousands."));
        int crowdInterval = static_cast<int>(n.crowd.simplifiedInterval);
        if (ui::sliderInt(tr("Simplified send interval"), &crowdInterval, 1, 40, trf("%d ticks ({:.1f} times a second)",
                          static_cast<float>(n.tickRate) / static_cast<float>(std::max(1, crowdInterval))).c_str(), 1)) {
            n.crowd.simplifiedInterval = static_cast<uint32_t>(crowdInterval);
            changed = true;
        }
        help(tr("The places of simplified entities come every Nth tick; clients show them that much further back, so they walk smoothly."));
        changed |= ui::sliderFloat(tr("Simplified precision"), &n.crowd.simplifiedPrecision, 0.02f, 1.0f, "%.2f m", 0.001f, FLT_MAX, 0.01f);
        help(tr("Their places are rounded to this. Smaller costs a little more: their records cover less ground."));
        ImGui::TextDisabled("%s", tr("Look of simplified entities"));
        help(tr("Component types simplified entities keep on clients, besides the ones the engine's packages name (Transform, Model, "
                "MaterialValues, Animator, lights, effects...). Add your own that change what far entities look like."));
        for (size_t i = 0; i < n.crowd.lookComponents.size();) {
            ImGui::PushID(static_cast<int>(i) + 10000);
            const bool remove = ui::smallButton("x", tr("Remove"));
            ImGui::SameLine();
            ImGui::TextUnformatted(n.crowd.lookComponents[i].c_str());
            ImGui::PopID();
            if (remove) {
                n.crowd.lookComponents.erase(n.crowd.lookComponents.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
            } else {
                ++i;
            }
        }
        if (ImGui::BeginCombo("##addLook", tr("Add a component type..."))) {
            const ComponentRegistry& components = context_.editor.registry();
            for (size_t i = 0; i < components.count(); ++i) {
                const ComponentDesc& desc = components.get(static_cast<ComponentId>(i));
                if (!desc.replicated() || desc.crowdLook) continue;
                const auto& look = n.crowd.lookComponents;
                if (std::find(look.begin(), look.end(), desc.name) == look.end() && ImGui::Selectable(desc.name.c_str())) {
                    n.crowd.lookComponents.push_back(desc.name);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        changed |= ImGui::Checkbox(tr("Spread spawns over ticks"), &n.spawns.spread);
        help(tr("When many entities come into a player's view at once (joining, entering a city), the closest appear first and the rest follow "
                "over the next ticks, as fast as the player's connection takes them. Entities attached to each other come together; the "
                "player's own and always relevant ones come at once. Off: everything in one tick."));
        if (n.spawns.spread) {
            changed |= ui::sliderFloat(tr("Spawn rate at the start"), &n.spawns.startKilobytesPerSecond, 10.0f, 1000.0f, "%.0f KB/s", 1.0f, FLT_MAX, 1.0f);
            help(tr("Per player. It grows within a few ticks while the connection keeps up, and drops when confirmations come late."));
            changed |= ui::sliderFloat(tr("Highest spawn rate"), &n.spawns.maxKilobytesPerSecond, 0.0f, 4000.0f,
                                       n.spawns.maxKilobytesPerSecond > 0.0f ? "%.0f KB/s" : tr("no limit"), 0.0f, FLT_MAX, 1.0f);
        }
        ImGui::TextDisabled("%s", tr("Component priorities"));
        help(tr("When a player's snapshot budget runs out, entities whose changed components have a higher priority go first (1: normal). "
                "An entity that waited long enough comes anyway. In C# a component sets its own with [Component(NetPriority = ...)]; a value here "
                "wins over it."));
        for (size_t i = 0; i < n.crowd.priorities.size();) {
            auto& [component, priority] = n.crowd.priorities[i];
            ImGui::PushID(static_cast<int>(i));
            const bool remove = ui::smallButton("x", tr("Remove"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.35f);
            changed |= ui::sliderFloat("##priority", &priority, 0.1f, 10.0f, "%.2f", 0.01f, FLT_MAX, 0.01f);
            ImGui::SameLine();
            ImGui::TextUnformatted(component.c_str());
            ImGui::PopID();
            if (remove) {
                n.crowd.priorities.erase(n.crowd.priorities.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
            } else {
                ++i;
            }
        }
        if (ImGui::BeginCombo("##addPriority", tr("Add a component type..."))) {
            const ComponentRegistry& components = context_.editor.registry();
            for (size_t i = 0; i < components.count(); ++i) {
                const ComponentDesc& desc = components.get(static_cast<ComponentId>(i));
                if (!desc.replicated()) continue;
                const bool listed = std::any_of(n.crowd.priorities.begin(), n.crowd.priorities.end(), [&](const auto& p) { return p.first == desc.name; });
                if (!listed && ImGui::Selectable(desc.name.c_str())) {
                    n.crowd.priorities.emplace_back(desc.name, desc.netPriority != 1.0f ? desc.netPriority : 2.0f);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        }  // networked
        ImGui::SeparatorText(tr("Local game"));
        ImGui::TextWrapped("%s", tr("A local game (Player > Game type singleplayer or both): the client runs the server and the network is in memory, "
                                    "so there is no lag to hide and no bandwidth to save."));
        int localTick = static_cast<int>(n.local.tickRate);
        if (ui::sliderInt(tr("Local tick rate"), &localTick, 5, 128, "%d Hz", 1, 10000)) {
            n.local.tickRate = static_cast<uint32_t>(localTick);
            changed = true;
        }
        int friends = static_cast<int>(std::min<uint32_t>(n.local.maxFriends, INT_MAX));
        if (ui::sliderInt(tr("Max friends"), &friends, 0, 64, friends == 0 ? tr("no limit") : "%d", 0)) {
            n.local.maxFriends = static_cast<uint32_t>(friends);
            changed = true;
        }
        help(tr("Co-op with a host (Session.OpenToNetwork): how many friends can play at once, next to the host. 0: no limit. How many a game "
                "really carries depends on what it does and on the host's computer and connection."));
        {
            const char* loops[] = {tr("In the frame"), tr("Own thread"), tr("Right after the player's commands")};
            int loop = static_cast<int>(n.local.serverLoop);
            if (ImGui::Combo(tr("Server loop"), &loop, loops, 3)) {
                n.local.serverLoop = static_cast<LocalServerLoop>(loop);
                changed = true;
            }
            help(tr("In the frame: the server ticks on the game's thread before the client, simple and deterministic. Own thread: the "
                    "server ticks at its rate on a thread of its own, so a slow frame does not slow the game's simulation (client and "
                    "server code run at the same time: shared static data in Scripts/Shared must be thread-safe). Right after the "
                    "player's commands: the server ticks after the client sent its input and the frame shows the result at once, with "
                    "no interpolation (action games; the local interpolation below is not used). Play mode ticks in the frame with Own thread."));
        }
        changed |= ImGui::Checkbox(tr("Forward the port on the router"), &n.local.mapPort);
        help(tr("Co-op with a host (Session.OpenToNetwork): ask the player's router to forward the port (NAT-PMP, UPnP) while the game is open, "
                "so friends on the internet can join. The log shows the address to give them, or why it did not work."));
        changed |= inputText(tr("Rendezvous service"), n.local.rendezvous);
        help(tr("Co-op with a host over the internet: host[:port] of the game's rendezvous service (MultiEngineRendezvous, run it on a server "
                "with a public address). The host gets a code (Session.JoinCode), friends join with Session.Connect(\"code:<code>\"): both "
                "routers are punched through, no port forwarding needed. Empty: friends need the host's address."));
        if (!n.local.rendezvous.empty()) {
            changed |= ImGui::Checkbox(tr("Relay when there is no direct path"), &n.local.relay);
            help(tr("Friends whose router (or the host's) does not let a direct connection through (symmetric or carrier-grade NAT) play "
                    "through the rendezvous service, which forwards the game's packets. They stay encrypted; the service's bandwidth is used."));
        }
        changed |= ui::sliderFloat(tr("Local interpolation (ticks)"), &n.local.interpolationTicks, 0.0f, 4.0f, "%.1f", 0.0f, 10000.0f, 0.1f);
        help(tr("How far behind the server the client shows other entities, in ticks. 1.5 ticks at 60 Hz = 25 ms."));
        ImGui::TextDisabled("%s", trf("= {:.0f} ms", 1000.0f * n.local.interpolationTicks / static_cast<float>(std::max(1u, n.local.tickRate))).c_str());
        bool localBudget = n.local.snapshotBudgetBytes != 0;
        if (ImGui::Checkbox(tr("Limit the local snapshot size"), &localBudget)) {
            n.local.snapshotBudgetBytes = localBudget ? 60000u : 0u;
            changed = true;
        }
        if (localBudget) {
            int lb = static_cast<int>(n.local.snapshotBudgetBytes);
            if (ImGui::DragInt(tr("Local snapshot budget (bytes per tick)"), &lb, 100.0f, 200, 1 << 24)) {
                n.local.snapshotBudgetBytes = static_cast<uint32_t>(std::clamp(lb, 200, 1 << 24));
                changed = true;
            }
        }
        if (changed) s.set(n);
    } else if (page_ == "Prediction") {
        PredictionSettings p = s.get<PredictionSettings>();
        ImGui::TextWrapped("%s", tr("Client-side prediction: the player's own character moves immediately on the client; the server checks every input and corrects the client when they disagree. Needs the physics package (CharacterController)."));
        changed |= ImGui::Checkbox(tr("Predict the player's character"), &p.enabled);
        ImGui::BeginDisabled(!p.enabled);
        float threshold = p.correctionThreshold * 100.0f;
        if (ui::sliderFloat(tr("Correction threshold"), &threshold, 0.1f, 50.0f, "%.2f cm", 0.0f, 100000.0f, 0.05f)) {
            p.correctionThreshold = threshold / 100.0f;
            changed = true;
        }
        help(tr("A difference to the server smaller than this is ignored."));
        changed |= ui::sliderFloat(tr("Correction smoothing"), &p.correctionSmoothing, 0.0f, 50.0f, "%.2f /s", 0.0f, 10000.0f, 0.05f);
        help(tr("How fast a correction is blended into what the player sees (0 = jumps at once)."));
        changed |= ui::sliderFloat(tr("Snap distance"), &p.snapDistance, 0.1f, 50.0f, "%.2f m", 0.0f, 100000.0f, 0.05f);
        help(tr("Bigger corrections (teleports) are applied at once instead of blended."));
        ImGui::EndDisabled();
        if (changed) s.set(p);
    } else if (page_ == "Rendering") {
        RenderingSettings r = s.get<RenderingSettings>();
        ui::hint(tr("Field of view and background are set on each camera (the Camera component)."));
        ImGui::Spacing();
        // Render path: how lights reach the pixels. Paths other than clustered forward come from packages
        // (lighting paths, me/render/LightingPath.h): Deferred from me.render.deferred.
        struct PathItem {
            RenderPath path;
            const char* label;
            const char* help;
        };
        static const PathItem paths[] = {
            {RenderPath::ClusteredForward, "Clustered Forward",
             "The view is split into a 3D grid of clusters; each frame lights are assigned to the clusters they reach and every pixel "
             "only evaluates the lights of its own cluster. Handles thousands of point, spot and area lights, works with transparent "
             "materials and any shader graph."},
            {RenderPath::Deferred, "Deferred",
             "Lit opaque materials write their surface into a G-buffer and one full-screen pass lights it, with the same light clusters, "
             "shadows, sky and screen-space effects as Clustered Forward: the same look, each pixel lit once however many objects overlap. "
             "Transparent, unlit and custom-depth materials, terrains, water and particles stay forward. "
             "Needs the package Deferred Rendering."},
        };
        const PathItem* current = &paths[0];
        for (const PathItem& p : paths)
            if (p.path == r.renderPath) current = &p;
        if (ImGui::BeginCombo(tr("Render path"), tr(current->label))) {
            for (const PathItem& p : paths)
                if (ImGui::Selectable(tr(p.label), p.path == r.renderPath)) {
                    r.renderPath = p.path;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        help(tr(current->help));
        if (r.renderPath == RenderPath::Deferred && !context_.editor.packages().enabled("me.render.deferred"))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The package Deferred Rendering is off: the scene is lit with Clustered Forward."));
        int maxLights = static_cast<int>(r.maxLights);
        if (ui::sliderInt(tr("Max lights"), &maxLights, 16, 8192, "%d", 1)) {
            r.maxLights = static_cast<uint32_t>(maxLights);
            changed = true;
        }
        help(tr("Most lights drawn at once in one view (the nearest win). Directional lights count too."));
        {
            const char* modes[] = {tr("Auto"), tr("CPU"), tr("GPU")};
            int light = static_cast<int>(r.lightAssignment);
            if (ImGui::Combo(tr("Light assignment"), &light, modes, 3)) {
                r.lightAssignment = static_cast<GpuWork>(light);
                changed = true;
            }
            help(tr("Where lights are sorted into clusters. Auto uses a compute shader when a view has many lights; "
                    "the GPU keeps up to 256 lights per cluster."));
            int culling = static_cast<int>(r.gpuCulling);
            if (ImGui::Combo(tr("Culling"), &culling, modes, 3)) {
                r.gpuCulling = static_cast<GpuWork>(culling);
                changed = true;
            }
            help(tr("Where objects outside the camera, the shadow cascades and the shadows of local lights are dropped. GPU culling "
                    "draws with multi-draw indirect; Auto uses it for large scenes on GPUs that support it (not on WebGPU)."));
            const char* occlusionModes[] = {tr("Auto"), tr("Off"), tr("On")};
            int occlusion = static_cast<int>(r.occlusionCulling);
            if (ImGui::Combo(tr("Occlusion culling"), &occlusion, occlusionModes, 3)) {
                r.occlusionCulling = static_cast<GpuWork>(occlusion);
                changed = true;
            }
            help(tr("Objects and terrain hidden behind others (walls, buildings, hills) are not drawn, and what the sun or a lamp cannot see is left "
                    "out of its shadows; the picture stays the same. Works where the GPU culls. Auto uses it from 1024 objects or 1 million triangles; in open scenes, where little is hidden, it can cost more than it saves."));
            int depthPrepass = static_cast<int>(r.depthPrepass);
            if (ImGui::Combo(tr("Depth first"), &depthPrepass, occlusionModes, 3)) {
                r.depthPrepass = static_cast<GpuWork>(depthPrepass);
                changed = true;
            }
            help(tr("Draws the depth of the opaque objects first, so that only the surfaces one sees are lit; the picture stays the same. Ambient "
                    "occlusion, reflections, contact shadows and global illumination on the screen always need it. Without them, Auto uses it for "
                    "scenes with alpha-clipped materials (leaves, fences) or from 4 lamps."));
            int arena = static_cast<int>(std::min<uint32_t>(r.meshArenaMB, INT_MAX));
            if (ui::sliderInt(tr("Mesh arena"), &arena, 0, 512, "%d MB", 0)) {
                r.meshArenaMB = static_cast<uint32_t>(arena);
                changed = true;
            }
            help(tr("Static meshes share vertex and index buffers, so GPU culling draws different meshes of one material with one "
                    "call. How big a shared buffer gets before another one is added (vertices and indices each); a bigger mesh gets "
                    "a buffer of its size. 0: every mesh has its own buffers."));
            int meshMemory = static_cast<int>(std::min<uint32_t>(r.meshMemoryMB, INT_MAX));
            if (ui::sliderInt(tr("Mesh memory"), &meshMemory, 0, 4096, "%d MB", 0)) {
                r.meshMemoryMB = static_cast<uint32_t>(meshMemory);
                changed = true;
            }
            help(tr("When the meshes on the GPU take more than this, those that nothing has shown for some seconds are dropped and loaded "
                    "again when they are needed. Meshes in use always stay. 0: no limit."));
            changed |= ImGui::Checkbox(tr("Texture streaming"), &r.textureStreaming);
            help(tr("Textures start with their small levels; the sharp ones are loaded in the background only for what is near or large on the "
                    "screen. How much memory they may take is set per quality level (Texture memory). Off: every texture is loaded whole."));
            if (r.textureStreaming) {
                int upload = static_cast<int>(std::min<uint32_t>(r.textureUploadMB, INT_MAX));
                if (ui::sliderInt(tr("Texture upload per frame"), &upload, 1, 64, "%d MB", 1)) {
                    r.textureUploadMB = static_cast<uint32_t>(upload);
                    changed = true;
                }
                help(tr("How much of the sharper levels is copied to the graphics card in one frame. Higher: textures are sharp sooner, frames take longer "
                        "while they load."));
            }
            int placedDecals = static_cast<int>(std::min<uint32_t>(r.maxPlacedDecals, INT_MAX));
            if (ui::sliderInt(tr("Placed decals"), &placedDecals, 0, 8192, "%d", 0)) {
                r.maxPlacedDecals = static_cast<uint32_t>(placedDecals);
                changed = true;
            }
            help(tr("How many decals left by code (C#: Decals.Place: bullet holes, blood, footprints) a world keeps. When there are more, "
                    "the oldest fade out. Decals placed in the scene do not count. 0: no limit."));
            changed |= ImGui::Checkbox(tr("Material batching"), &r.materialBatching);
            help(tr("Objects whose materials use the same shader graph are drawn with one call; each keeps the values and textures of its "
                    "own material. Without texture tables (WebGPU, older GPUs) only materials with the same textures share a call. "
                    "The picture stays the same."));
        }
        changed |= drawShadowSettings(r.shadows);
        ImGui::Spacing();
        changed |= drawRendererFeatures(r.features);

        ImGui::SeparatorText(tr("Graphics API (game builds)"));
        const char* apis[] = {tr("Auto (Vulkan, else WebGPU)"), tr("Vulkan first"), tr("WebGPU first")};
        int api = static_cast<int>(r.graphicsApi);
        if (ImGui::Combo(tr("Graphics API"), &api, apis, 3)) {
            r.graphicsApi = static_cast<GraphicsApi>(api);
            changed = true;
        }
        help(tr("What a game client tries first. When it cannot run on the player's computer the client uses the other API "
                "(WebGPU needs the package Graphics (WebGPU)). A player's choice in the game's settings (C#: GraphicsSettings.SetApi) "
                "and --rhi on the command line come before this. The editor always draws with Vulkan."));
        if (r.graphicsApi == GraphicsApi::WebGPU && !context_.editor.packages().enabled("me.graphics.webgpu"))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The package Graphics (WebGPU) is off: game builds use Vulkan."));
        changed |= ImGui::Checkbox(tr("Full tier"), &r.fullTier);
        help(tr("Off: game clients use the Compat tier on every computer (simpler clouds, water and fog, no GTAO or SSR, at most 2 shadow "
                "cascades), to test how the game looks on older graphics cards. The editor: Preferences > Graphics > Compat tier preview."));
        changed |= drawShaderWarmup(r.shaderWarmup);
        if (changed) s.set(r);
    } else if (page_ == "Packages") {
        ImGui::TextWrapped("%s", tr("Packages used by this project are managed in the Package Manager."));
        if (ui::button(tr("Open Package Manager"))) context_.editor.focusWindow("PackageManager");
        ImGui::Spacing();
        for (const std::string& id : context_.editor.packages().enabledIds()) ImGui::BulletText("%s", id.c_str());
        for (const auto& p : s.packages.installed) ImGui::BulletText("%s  (%s)", p.id.c_str(), p.source.c_str());
        ImGui::Spacing();
        if (ImGui::Checkbox(tr("Only signed packages may load C++ code"), &s.packages.requireSigned)) {
            context_.editor.saveProjectSettings();
            host_.reloadPackages();
        }
        help(tr("Project packages whose files are not signed by their publisher (signature.json) load no native libraries. A package with "
                "an invalid signature, signed with a key the registry revoked, or installed signed from the registry and changed since, never "
                "loads them."));
    } else if (managedPage) {
        changed |= host_.drawManagedPage(page_, s);
        for (const ManagedPage& p : managed)
            if (p.name == page_)
                ImGui::TextDisabled("%s", trf("Section {} (C#: ProjectSettings.Get(\"{}\", ...))", p.section, p.section).c_str());
    } else {
        for (const Page& p : pages)
            if (p.name == page_ && p.module)
                context_.forEachPackage("Project settings", [&](EditorPackage& m) {
                    if (&m == p.module) changed |= m.drawSettingsPage(p.name, s);
                });
    }
    ImGui::PopItemWidth();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("%s", trf("Saved in {}", pathToUtf8(project.settingsDir().lexically_relative(project.root))).c_str());
    if (context_.play.running()) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Changes apply the next time you press Play."));
    ImGui::EndChild();
    // written when the edit is finished (not every frame of a drag)
    if (changed) dirty_ = true;
    if (dirty_ && !ImGui::IsAnyItemActive()) {
        dirty_ = false;
        context_.editor.saveProjectSettings();
    }
    ImGui::End();
}

}  // namespace me::editor
