#pragma once
// Every value of a quality level by its name, for a game's graphics menu (C#: GraphicsSettings.GetQuality / SetQuality).
// A level (Low .. Ultra) changes all of them at once: a menu that shows some of them can read and change the others too.
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "me/rendering/RenderingSettings.h"

namespace me {

/// A value of QualityLevel as a number: switches 0 / 1, names (anti-aliasing, ...) their place in the list.
struct QualityOption {
    const char* name;  ///< its key in ProjectSettings/Rendering.json; "ssrQuality" is 0 where screenSpaceReflections is off
    float (*get)(const QualityLevel&);
    void (*set)(QualityLevel&, float);
    // Where the player's choice is kept when it has a call of its own in C# (GraphicsSettings.AntiAliasing, ...), so that both say
    // the same; below 0: none. Both null: kept with the option.
    int* (*choice)() = nullptr;
    float* (*choiceReal)() = nullptr;
};

/// All of them but the level's name, "upscaler" and "frameGenerator", which are texts (UpscalingOverrides).
const std::vector<QualityOption>& qualityOptions();
const QualityOption* findQualityOption(std::string_view name);  ///< null: there is none

/// The player's choice of one value, above the quality level's (withQualityOverrides); nullopt: the level's.
std::optional<float> qualityChoice(const QualityOption& option);
void setQualityChoice(const QualityOption& option, std::optional<float> value);
/// Forgets the player's choices of everything a quality level holds, upscaling too: the level alone counts.
void resetQualityChoices();
/// Applies the choices that are kept with their options (withQualityOverrides calls it).
void applyQualityChoices(QualityLevel& level);

/// The project's quality levels, as this process loaded them (package me.rendering says them at start and when they change).
void setProjectQuality(std::vector<QualityLevel> levels, uint32_t defaultLevel);
const std::vector<QualityLevel>& projectQualityLevels();
/// The level the game uses now: activeQualityLevel(), or the project's default; always one of the project's.
uint32_t currentQualityLevel();

}  // namespace me
