// Editor part of package me.audio: the project's Audio/ folder (created with the project's first
// open), the Audio Designer window (events as timelines: tracks,
// instruments, parameters, automation, loop region - see AudioDesigner.h), the Audio Event inspector
// (a simple event's sounds and the macros: volume and pitch with randomization, bus, 3D, voices)
// with previews, previews of sound files, the Audio Mixer window (buses and snapshots of Mixer.json,
// the engine's state), Project Settings > Audio (output, global parameters, Steam Audio), distance
// circles of the selected emitter in the scene view, and the audio_event / audio_status tools.
#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "AudioDesigner.h"
#include "AudioUi.h"
#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/AudioSystem.h"
#include "me/audio/SoundFile.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/PlaySession.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {

using audioui::inputText;
using audioui::isUnder;
using audioui::uniqueFile;

class AudioEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        // events and sounds edited outside (or by the editor's own windows) are heard at the next play
        AudioEngine::instance().setHotReload(true);
        // The sound project of the game: Audio/ next to Assets/.
        if (ensureAudioProject(context.project().audioDir())) {
            logInfo("{}", tr("Created the project's Audio/ folder: sounds go into Audio/Sources, audio events into Audio/Events."));
            context.refreshAssets();
        }
    }

    void detach() override {
        AudioEngine::instance().stopOwner(previewOwner(), true);
        designer_.stopPreview();
        AudioEngine::instance().setFocus(nullptr);
    }

    void update(float /*dt*/) override {
        AudioEngine& engine = AudioEngine::instance();
        // the editor in the background (an AI assistant working while the user does something else) is silent
        engine.setMuted(context_->audioMuted());
        // In play mode only the client in the Game view is heard; previews always are.
        ClientHost* client = context_->playSession() ? context_->viewedClient() : nullptr;
        engine.setFocus(client ? static_cast<Owner>(&client->world()) : nullptr);
        engine.setListener(previewOwner(), Listener{});
        if (preview_ && engine.playing(preview_) && previewIn3d_) engine.setPosition(preview_, previewPosition(), {0, 0, -1});
        if (!context_->windowOpen("AudioDesigner")) designer_.stopPreview();
        engine.update();
    }

    // A game build: the client's Audio/ folder. Sounds are written as ADPCM at the project's sample rate unless
    // their events stream them or keep them lossless (me/audio/SoundFile.h); the server plays nothing and gets
    // nothing.
    bool buildContent(BuildContent& build, std::string* error) override {
        if (!build.client) return true;
        AudioBuildReport report;
        bool compress = true;
        nlohmann::json j;
        if (readJsonFile(build.projectRoot / "Audio" / "audio.project.json", j) && j.is_object()) compress = j.value("compressInBuilds", true);
        if (!buildAudioFolder(build.projectRoot / "Audio", build.content / "Audio", compress, report, error)) return false;
        build.files += report.files;
        if (report.compressed > 0 && build.log)
            build.log("build:   audio: " + std::to_string(report.compressed) + " sounds compressed, " + std::to_string(report.bytesBefore / 1024) + " kB -> " +
                      std::to_string(report.bytesAfter / 1024) + " kB");
        return true;
    }

    void onEvent(EditorEvent event) override {
        if (event != EditorEvent::FilesChanged) return;
        AudioEngine::instance().reloadProject();
        designer_.reloadIfChanged(*context_, designer_.file());
        reloadInspectedIfChanged();
        settingsLoaded_ = false;
        mixerLoaded_ = false;
    }

    // ---- files
    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Audio Event"))) createEvent(folder, {});
    }

    void drawFileContextMenu(const AssetInfo& asset) override {
        if (asset.type == AssetType::Audio && ImGui::MenuItem(tr("Create Audio Event"))) createEvent(asset.path.parent_path(), {asset.id});
        if ((asset.type == AssetType::Audio || asset.type == AssetType::AudioEvent) && ImGui::MenuItem(tr("Play"))) playPreview(asset);
    }

    bool openAsset(const AssetInfo& asset) override {
        if (asset.type == AssetType::AudioEvent) {  // double-click: the event in the Audio Designer
            openDesigner(asset.path);
            return true;
        }
        if (asset.type != AssetType::Audio) return false;
        context_->selectFile(asset.path);
        playPreview(asset);
        return true;
    }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type == AssetType::Audio) return drawSoundInspector(info);
        if (info.type == AssetType::AudioEvent) return drawEventInspector(info);
        return false;
    }

    // ---- components
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* /*data*/, FieldWidget& out) override {
        if (c.name == kAcousticGeometryName) {
            if (f.name == "material") {
                out.kind = FieldWidget::Kind::Enum;
                for (uint32_t i = 0; i < acousticMaterialCount(); ++i) out.options.push_back(acousticMaterial(i).name);
                out.tooltip = TR_NOOP("What the surface is made of: how much sound it absorbs, scatters and lets through.");
            } else if (f.name == "size") {
                out.tooltip = TR_NOOP("The box in meters (times the Transform's scale): a wall, a floor, a ceiling, an obstacle.");
            }
            return true;
        }
        if (c.name == kAudioParametersName) {  // hashes: drawComponentExtras shows the event's parameters by name
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if (c.name != kAudioEmitterName) return false;
        if (f.name == "flags" || f.name == "sequence") {
            out.kind = FieldWidget::Kind::Hidden;  // drawComponentExtras shows the flags as checkboxes
            return true;
        }
        if (f.name == "event") {
            out.tooltip = TR_NOOP("The .audioevent to play (Audio/Events). Drag one here from the Audio folder.");
            return true;
        }
        if (f.name == "volume") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.0f;
            out.max = 2.0f;
            out.tooltip = TR_NOOP("Multiplies the event's volume (1 = as designed).");
            return true;
        }
        if (f.name == "pitch") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.25f;
            out.max = 4.0f;
            out.tooltip = TR_NOOP("Multiplies the event's pitch (2 = an octave up).");
            return true;
        }
        return false;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name == kAudioParametersName) return drawParametersComponent(world, e);
        if (c.name != kAudioEmitterName) return false;
        auto* em = static_cast<AudioEmitter*>(world.get(world.registry().idOf(kAudioEmitterName), e));
        if (!em) return false;
        bool changed = false;
        auto flag = [&](const char* label, uint32_t bit, const char* tooltip) {
            bool on = (em->flags & bit) != 0;
            if (ImGui::Checkbox(tr(label), &on)) {
                em->flags = on ? em->flags | bit : em->flags & ~bit;
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(tooltip));
        };
        flag(TR_NOOP("Play on start"), kAudioEmitterPlayOnStart, TR_NOOP("Plays as soon as a client has the entity (scene load, spawn). Off: only Audio.Play starts it."));
        flag(TR_NOOP("Finish on destroy"), kAudioEmitterFinishOnDestroy,
             TR_NOOP("When the entity goes away its sounds play to their end (loops end after the current round). Off: they fade out."));
        if (const AssetInfo* info = em->event ? context_->assets().find(em->event) : nullptr) {
            if (ui::button(tr("Preview"), ui::Icon::Play)) playPreview(*info);
            ImGui::SameLine();
            if (ui::button(tr("Open in Audio Designer"))) openDesigner(info->path);
        } else {
            ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Choose an audio event (Audio/Events)."));
        }
        return changed;
    }

    void windows(std::vector<WindowEntry>& out) const override {
        out.push_back({"AudioDesigner", tr("Audio"), tr("Audio Designer")});
        out.push_back({"AudioMixer", tr("Audio"), tr("Audio Mixer")});
    }
    void drawMenu(Menu menu) override {
        if (menu == Menu::Entity && ImGui::BeginMenu(tr("Audio"))) {
            if (ImGui::MenuItem(tr("Audio Emitter"))) createEntityWith(TR_NOOP("Audio Emitter"), kAudioEmitterName);
            if (ImGui::MenuItem(tr("Audio Listener"))) createEntityWith(TR_NOOP("Audio Listener"), kAudioListenerName);
            if (ImGui::MenuItem(tr("Acoustic Geometry"))) createEntityWith(TR_NOOP("Acoustic Wall"), kAcousticGeometryName);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("A box sound meets (wall, floor, obstacle): with Steam Audio it muffles sounds behind it and gives rooms their reverb."));
            ImGui::EndMenu();
        }
    }

    void drawWindows() override {
        if (bool& open = context_->windowOpen("AudioDesigner"); open) {
            designer_.drawWindow(*context_, open, focusDesigner_);
            focusDesigner_ = false;
        }
        if (bool& open = context_->windowOpen("AudioMixer"); open) {
            ImGui::SetNextWindowSize(ImVec2(460, 520), ImGuiCond_FirstUseEver);
            if (ImGui::Begin(windowTitle("Audio Mixer", "AudioMixer").c_str(), &open)) {
                ::me::editor::undoService().bind(mixerUndo_);  // Mixer.json: Ctrl+Z / Ctrl+Y here
                drawMixer();
            }
            ImGui::End();
        }
    }

    // Min / max distance of the selected emitter's event: circles on the ground plane.
    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world || view.selected == kInvalidEntity) return;
        const ComponentRegistry& reg = view.world->registry();
        const ComponentId emitterId = reg.idOf(kAudioEmitterName), transformId = reg.idOf(kTransformName);
        if (transformId == kInvalidComponent) return;
        drawAcousticBox(view, reg.idOf(kAcousticGeometryName), transformId);
        if (emitterId == kInvalidComponent) return;
        const auto* em = static_cast<const AudioEmitter*>(view.world->get(emitterId, view.selected));
        const auto* t = static_cast<const Transform*>(view.world->get(transformId, view.selected));
        if (!em || !t || !em->event) return;
        const auto desc = AudioEngine::instance().event(em->event);
        if (!desc || !desc->spatial) return;
        auto circle = [&](float radius, ImU32 color) {
            constexpr int kSegments = 48;
            for (int i = 0; i < kSegments; ++i) {
                const float a0 = 6.2831853f * static_cast<float>(i) / kSegments, a1 = 6.2831853f * static_cast<float>(i + 1) / kSegments;
                view.line(t->position + Vec3{std::cos(a0) * radius, 0, std::sin(a0) * radius},
                          t->position + Vec3{std::cos(a1) * radius, 0, std::sin(a1) * radius}, color, 1.5f);
            }
        };
        circle(desc->minDistance, IM_COL32(250, 170, 90, 230));
        circle(desc->maxDistance, IM_COL32(250, 120, 90, 140));
    }

    // The selected AcousticGeometry box: its 12 edges.
    void drawAcousticBox(const SceneOverlay& view, ComponentId geometryId, ComponentId transformId) {
        if (geometryId == kInvalidComponent) return;
        const auto* g = static_cast<const AcousticGeometry*>(view.world->get(geometryId, view.selected));
        const auto* t = static_cast<const Transform*>(view.world->get(transformId, view.selected));
        if (!g || !t) return;
        const AcousticBox box = acousticBoxOf(*g, *t);
        Vec3 corner[8];
        for (int c = 0; c < 8; ++c) {
            Vec3 p = box.center;
            for (int a = 0; a < 3; ++a) p = p + box.axes[a] * (((c >> a) & 1) ? 1.0f : -1.0f);
            corner[c] = p;
        }
        const ImU32 color = IM_COL32(120, 200, 255, 220);
        for (int c = 0; c < 8; ++c)
            for (int a = 0; a < 3; ++a)
                if (!((c >> a) & 1)) view.line(corner[c], corner[c | (1 << a)], color, 1.5f);
    }

    // ---- Project Settings > Audio: Audio/audio.project.json
    std::vector<std::string> settingsPages() const override { return {"Audio"}; }

    bool drawSettingsPage(const std::string& page, ProjectSettings& /*settings*/) override {
        if (page != "Audio") return false;
        const fs::path file = context_->project().audioDir() / "audio.project.json";
        if (!settingsLoaded_) {
            nlohmann::json j;
            if (readJsonFile(file, j)) settings_ = AudioProjectSettings::fromJson(j);
            settingsLoaded_ = true;
        }
        ImGui::TextWrapped("%s", tr("Saved in Audio/audio.project.json (the project's sound project). Changes apply when the audio restarts."));
        ImGui::Spacing();
        bool changed = false;
        int rate = static_cast<int>(settings_.sampleRate);
        const int rates[] = {44100, 48000, 96000};
        if (ImGui::BeginCombo(tr("Sample rate"), std::to_string(rate).c_str())) {
            for (int r : rates)
                if (ImGui::Selectable(std::to_string(r).c_str(), r == rate)) settings_.sampleRate = static_cast<uint32_t>(r), changed = true;
            ImGui::EndCombo();
        }
        int frame = static_cast<int>(settings_.frameSize);
        const int frames[] = {256, 512, 1024};
        if (ImGui::BeginCombo(tr("Block size (samples)"), std::to_string(frame).c_str())) {
            for (int f : frames)
                if (ImGui::Selectable(std::to_string(f).c_str(), f == frame)) settings_.frameSize = static_cast<uint32_t>(f), changed = true;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Samples mixed (and spatialized) at once. Smaller: less delay, more CPU. 512 at 48 kHz is about 11 ms."));
        changed |= ui::sliderInt(tr("Max voices"), &settings_.maxVoices, 16, 512, "%d", 1, 4096);
        changed |= drawGlobalParameters();
        if (context_->packages().enabled("me.audio.steamaudio")) {
            ImGui::SeparatorText("Steam Audio");
            nlohmann::json& s = settings_.spatializer;
            std::string hrtf = s.value("hrtf", std::string("default"));
            if (inputText(tr("HRTF (SOFA file)"), hrtf)) s["hrtf"] = hrtf, changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("\"default\" = Steam Audio's own. Or a .sofa file under Audio/ (e.g. Acoustics/HRTF/Mine.sofa)."));
            bool bilinear = s.value("interpolation", std::string("nearest")) == "bilinear";
            if (ImGui::Checkbox(tr("Smooth HRTF interpolation (bilinear)"), &bilinear)) s["interpolation"] = bilinear ? "bilinear" : "nearest", changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Smoother movement of noisy sounds (fire, static) around the head, for more CPU."));
            changed |= drawAcousticsSettings(s);
        }
        if (changed) {
            std::string error;
            if (!writeJsonFile(file, settings_.toJson(), &error)) logError("{}", error);
        }
        ImGui::Spacing();
        if (ui::button(tr("Restart audio"), ui::Icon::Refresh)) AudioEngine::instance().shutdown();  // starts again with the next sound
        return false;  // nothing in ProjectSettings/ changed
    }

    // ---- tools for AI assistants
    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "audio_event",
            .title = "Create / change an audio event",
            .description =
                "Writes an .audioevent under Audio/ (the project's sound project; sounds live in Audio/Sources, events in Audio/Events). "
                "An event is what game code plays: Audio.PlayOneShot(eventRef, position), Audio.Start(eventRef, entity), or the "
                "AudioEmitter component (Audio.Play(entity) on the server). Give only what changes. A simple event (one instrument): "
                "sounds (paths of wav/ogg/flac/mp3 under Audio/, or asset ids; replaces the list), playlist (random | shuffle | "
                "sequential), loop. Macros in settings: volumeDb, volumeRandomDb, pitchSemitones, pitchRandomSemitones, stream (music / "
                "long ambiences), bus (a bus of Audio/Mixer.json: Music, SFX, Ambience, UI, ...; empty = Master), spatial (false = 2D: "
                "UI, music), spatialBlend 0..1, minDistance / maxDistance (m), rolloff (inverse | linear | none), hrtf, airAbsorption, "
                "occlusion, reverb (Steam Audio, from AcousticGeometry), maxInstances (0 = unlimited), stealing (oldest | none), cooldown (s), fadeIn / fadeOut (s). A timeline event "
                "in settings: parameters [{name, min, max, default, seekSpeed}], tracks [{name, volumeDb, mute, instruments: "
                "[{name, start, length (0 = the sound's), sounds: [{source: path or id, weight}], playlist, loop, volumeDb, "
                "volumeRandomDb, pitchSemitones, pitchRandomSemitones, fadeIn, fadeOut, probability 0..1, condition: {parameter, min, "
                "max}}], automation: [{target: volume | pitch, parameter, points: [[x, dB or semitones], ...]}]}], loopRegion {start, "
                "end} (null = none). Game code sets parameters with AudioInstance.SetParameter / Audio.SetParameter(entity, ...). "
                "Returns the event with its asset id.",
            .input = ToolSchema()
                         .string("path", "The .audioevent, e.g. 'Audio/Events/Footsteps.audioevent' (created if missing)", true)
                         .stringArray("sounds", "Sound files, e.g. ['Audio/Sources/step1.wav', 'Audio/Sources/step2.wav']")
                         .object("settings", "Any other keys of the event (see the description), e.g. {\"volumeDb\": -6, \"pitchRandomSemitones\": 1}")
                         .boolean("preview", "Play it once in the editor"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runEventTool(args); },
        });
        tools.add({
            .name = "audio_status",
            .title = "Audio state",
            .description = "The audio engine: device, sample rate, spatializer (Steam Audio or the built-in panner), sounds playing, buses of "
                           "Audio/Mixer.json and its snapshots, global parameters, and every audio event of the project with its sounds, "
                           "parameters and whether it is a timeline.",
            .input = ToolSchema(),
            .readOnly = true,
            .handler = [this](const ToolArgs&, ToolCall&) { return runStatusTool(); },
        });
    }

private:
    Owner previewOwner() const { return this; }

    // AudioParameters: the local parameters of the entity's AudioEmitter event, by name.
    bool drawParametersComponent(World& world, EntityId e) {
        const ComponentRegistry& reg = world.registry();
        auto* params = static_cast<AudioParameters*>(world.get(reg.idOf(kAudioParametersName), e));
        const auto* em = static_cast<const AudioEmitter*>(world.get(reg.idOf(kAudioEmitterName), e));
        if (!params) return false;
        const auto desc = em && em->event ? AudioEngine::instance().event(em->event) : nullptr;
        if (!desc || desc->parameters.empty()) {
            ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s",
                               tr("Values of the parameters of this entity's AudioEmitter event: give the entity an AudioEmitter whose event has parameters."));
            return false;
        }
        bool changed = false;
        uint32_t* names = &params->name0;
        float* values = &params->value0;
        for (const AudioParameterDesc& p : desc->parameters) {
            const uint32_t hash = parameterHash(p.name);
            int slot = params->find(hash);
            float v = slot >= 0 ? values[slot] : p.defaultValue;
            if (!ui::sliderFloat(p.name.c_str(), &v, p.min, p.max, "%.2f", p.min, p.max)) continue;
            if (slot < 0)  // the first free slot
                for (int i = 0; i < AudioParameters::kSlots && slot < 0; ++i)
                    if (names[i] == 0) slot = i, names[i] = hash;
            if (slot < 0) continue;  // all 8 in use
            values[slot] = v;
            changed = true;
        }
        ui::hint(tr("Server code: Audio.SetParameter(entity, \"Name\", value). It replicates and drives the event on every client."));
        return changed;
    }

    void openDesigner(const fs::path& file) {
        context_->windowOpen("AudioDesigner") = true;
        focusDesigner_ = true;
        designer_.open(*context_, file);
    }

    // The inspected event changed on disk (the Audio Designer, a tool): show what is there now.
    void reloadInspectedIfChanged() {
        if (path_.empty()) return;
        AudioEventDesc disk;
        std::string error;
        if (!readAudioEvent(path_, disk, &error)) return;
        if (!loaded_ || disk.toJson() != event_.toJson()) event_ = std::move(disk), loaded_ = true;
    }

    // Steam Audio's acoustics: occlusion / transmission and reverb from AcousticGeometry.
    bool drawAcousticsSettings(nlohmann::json& s) {
        ImGui::SeparatorText(tr("Acoustics"));
        ui::hint(tr("From the Acoustic Geometry boxes of the scene: walls muffle sounds behind them (occlusion), let some through (transmission), and rooms get their reverb."));
        bool changed = false;
        bool on = s.value("acoustics", true);
        if (ImGui::Checkbox(tr("Simulate acoustics"), &on)) s["acoustics"] = on, changed = true;
        if (!on) return changed;
        int volumetric = s.value("occlusion", std::string("volumetric")) == "raycast" ? 1 : 0;
        const char* kinds[] = {TR_NOOP("Volumetric (soft edges)"), TR_NOOP("Raycast (cheaper)")};
        if (audioui::combo(tr("Occlusion"), volumetric, kinds, 2)) s["occlusion"] = volumetric ? "raycast" : "volumetric", changed = true;
        if (volumetric == 0) {
            float radius = s.value("occlusionRadius", 0.5f);
            if (ui::sliderFloat(tr("Source radius (m)"), &radius, 0.05f, 3.0f, "%.2f", 0.01f, 10.0f)) s["occlusionRadius"] = radius, changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How big sound sources are: a source half hidden behind a corner is half muffled."));
        }
        bool reverb = s.value("reverb", true);
        if (ImGui::Checkbox(tr("Reverb from the geometry"), &reverb)) s["reverb"] = reverb, changed = true;
        if (reverb) {
            float gain = s.value("reverbGain", 0.6f);
            if (ui::sliderFloat(tr("Reverb level"), &gain, 0.0f, 2.0f, "%.2f", 0.0f, 4.0f)) s["reverbGain"] = gain, changed = true;
            int rays = s.value("reverbRays", 4096);
            if (ui::sliderInt(tr("Rays"), &rays, 1024, 16384, "%d", 256, 32768)) s["reverbRays"] = rays, changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Rays traced from the listener for the reverb (on a thread of its own): more = steadier, for more CPU."));
            int bounces = s.value("reverbBounces", 16);
            if (ui::sliderInt(tr("Bounces"), &bounces, 2, 32, "%d", 1, 64)) s["reverbBounces"] = bounces, changed = true;
            float duration = s.value("reverbDuration", 2.0f);
            if (ui::sliderFloat(tr("Longest reverb (s)"), &duration, 0.5f, 5.0f, "%.1f", 0.1f, 10.0f)) s["reverbDuration"] = duration, changed = true;
        }
        return changed;
    }

    // Global parameters (audio.project.json): every event can use them; game code sets them with
    // Audio.SetGlobalParameter("TimeOfDay", 0.5f).
    bool drawGlobalParameters() {
        ImGui::SeparatorText(tr("Global parameters"));
        ui::hint(tr("Values every event can use for automation and conditions (time of day, danger). Game code: Audio.SetGlobalParameter(name, value)."));
        bool changed = false;
        int remove = -1;
        auto& params = settings_.globalParameters;
        for (size_t i = 0; i < params.size(); ++i) {
            AudioParameterDesc& p = params[i];
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::TreeNodeEx(p.name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth)) {
                std::string name = p.name;
                if (inputText(tr("Name"), name) && !name.empty() &&
                    std::none_of(params.begin(), params.end(), [&](const AudioParameterDesc& o) { return o.name == name; }))
                    p.name = name, changed = true;
                changed |= ImGui::DragFloat(tr("Min"), &p.min, 0.05f);
                changed |= ImGui::DragFloat(tr("Max"), &p.max, 0.05f);
                if (p.max < p.min) p.max = p.min;
                changed |= ImGui::SliderFloat(tr("Default"), &p.defaultValue, p.min, p.max, "%.2f");
                changed |= ImGui::DragFloat(tr("Seek speed (per s)"), &p.seekSpeed, 0.05f, 0.0f, 1000.0f, "%.2f");
                if (ui::button(tr("Delete parameter"), ui::Icon::Close)) remove = static_cast<int>(i);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (remove >= 0) {
            params.erase(params.begin() + remove);
            changed = true;
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        inputText("##newglobal", newGlobal_);
        ImGui::SameLine();
        ImGui::BeginDisabled(newGlobal_.empty() ||
                             std::any_of(params.begin(), params.end(), [&](const AudioParameterDesc& o) { return o.name == newGlobal_; }));
        if (ui::button(tr("+ Parameter"))) {
            AudioParameterDesc p;
            p.name = newGlobal_;
            params.push_back(p);
            newGlobal_.clear();
            changed = true;
        }
        ImGui::EndDisabled();
        return changed;
    }

    Vec3 previewPosition() const {
        const float a = previewAngle_ * 0.0174532925f;
        return {std::sin(a) * previewDistance_, 0.0f, -std::cos(a) * previewDistance_};
    }

    void playPreview(const AssetInfo& asset) {
        AudioEngine& engine = AudioEngine::instance();
        engine.stop(preview_, true);
        PlayParams p;
        p.owner = previewOwner();
        if (asset.type == AssetType::Audio) {
            preview_ = engine.playSound(asset.id, p);
        } else {
            p.positioned = previewIn3d_;
            p.position = previewPosition();
            preview_ = engine.play(asset.id, p);
        }
        if (!preview_ && !engine.running()) logWarn("{}", tr("No sound: the audio device could not be opened (see the console)."));
    }

    // Preview of the event being edited (its unsaved state too).
    void playEditedPreview() {
        AudioEngine& engine = AudioEngine::instance();
        engine.stop(preview_, true);
        PlayParams p;
        p.owner = previewOwner();
        p.positioned = previewIn3d_;
        p.position = previewPosition();
        preview_ = engine.play(eventAsset_, std::make_shared<AudioEventDesc>(event_), p);
    }

    void createEntityWith(const char* name, const char* component) {
        const EntityId e = context_->createEntity(tr(name));
        World& world = context_->editWorld();
        const ComponentId id = world.registry().idOf(component);
        if (e == kInvalidEntity || id == kInvalidComponent) return;
        world.add(id, e);  // the component's defaults
        context_->markSceneChanged();
    }

    void createEvent(const fs::path& folder, std::vector<AssetId> sounds) {
        const fs::path audioDir = context_->project().audioDir();
        const fs::path target = isUnder(folder, audioDir / "Events") ? folder : audioDir / "Events";
        AudioEventDesc d;
        AudioInstrument& in = d.simpleInstrument();
        for (AssetId id : sounds) in.sounds.push_back({id, 1.0f});
        std::string stem = "New Audio Event";
        if (!sounds.empty())
            if (const AssetInfo* s = context_->assets().find(sounds.front())) stem = pathToUtf8(s->path.stem());
        const fs::path file = uniqueFile(target, stem, ".audioevent");
        std::string error;
        if (!writeAudioEvent(file, d, &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
    }

    bool drawSoundInspector(const AssetInfo& info) {
        ImGui::SeparatorText(tr("Sound"));
        std::error_code ec;
        ImGui::TextDisabled("%s", trf("{} KB", fs::file_size(info.path, ec) / 1024).c_str());
        if (!isUnder(info.path, context_->project().audioDir()))
            ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Sounds belong in Audio/Sources: move it there (Tools > Check Project Layout)."));
        drawTransport(info);
        if (ui::button(tr("Create Audio Event"))) createEvent(context_->project().audioDir() / "Events", {info.id});
        ui::hint(tr("Game code plays audio events, not sound files: an event names the sounds and how they play."));
        return true;
    }

    void drawTransport(const AssetInfo& info) {
        AudioEngine& engine = AudioEngine::instance();
        const bool playing = preview_ && engine.playing(preview_);
        if (ui::button(playing ? tr("Stop") : tr("Play"), playing ? ui::Icon::Stop : ui::Icon::Play)) {
            if (playing) engine.stop(preview_);
            else if (info.type == AssetType::AudioEvent && info.id == eventAsset_ && loaded_) playEditedPreview();
            else playPreview(info);
        }
    }

    bool drawEventInspector(const AssetInfo& info) {
        if (path_ != info.path) {  // another file: (re)load it
            path_ = info.path;
            eventAsset_ = info.id;
            std::string error;
            loaded_ = readAudioEvent(path_, event_, &error);
            error_ = error;
            reloadBuses();
        }
        if (!loaded_) {
            ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", error_.c_str());
            return true;
        }
        AudioEventDesc& d = event_;
        bool changed = false;

        // ---- preview
        ImGui::SeparatorText(tr("Preview"));
        drawTransport(info);
        ImGui::SameLine();
        ImGui::Checkbox(tr("3D"), &previewIn3d_);
        if (previewIn3d_) {
            ui::sliderFloat(tr("Direction (degrees)"), &previewAngle_, -180.0f, 180.0f, "%.0f", -180.0f, 180.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Where the sound is around you: 0 = ahead, 90 = right, -90 = left, 180 = behind."));
            ui::sliderFloat(tr("Distance (m)"), &previewDistance_, 0.0f, std::max(10.0f, d.maxDistance * 1.2f), "%.1f", 0.0f, 10000.0f);
        }

        if (ui::button(tr("Open in Audio Designer"))) openDesigner(info.path);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The timeline: tracks, instruments in time, parameters, automation, a loop region."));

        // ---- sounds: a simple event here, a timeline in the Audio Designer
        ImGui::SeparatorText(tr("Sounds"));
        if (d.isSimple()) {
            AudioInstrument& in = d.simpleInstrument();
            changed |= audioui::soundsList(*context_, in, [](void* self, AssetId id) {
                auto* editor = static_cast<AudioEditor*>(self);
                if (const AssetInfo* s = editor->context_->assets().find(id)) editor->playPreview(*s);
            }, this);
            changed |= ImGui::Checkbox(tr("Loop"), &in.loop);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays again and again until stopped (Audio.Stop, the entity goes away)."));
        } else {
            size_t instruments = 0;
            for (const AudioTrack& t : d.tracks) instruments += t.instruments.size();
            ImGui::TextDisabled("%s", trf("Timeline: {} tracks, {} instruments, {} parameters{}", d.tracks.size(), instruments, d.parameters.size(),
                                          d.loopRegion ? tr(", loop region") : "").c_str());
            ui::hint(tr("This event is a timeline: edit its sounds in the Audio Designer."));
        }
        for (const AudioParameterDesc& p : d.parameters) ImGui::BulletText("%s  (%g .. %g)", p.name.c_str(), p.min, p.max);

        changed |= audioui::eventMacros(*context_, d);

        ui::hint(tr("Game code: Audio.PlayOneShot(event, position), Audio.Start(event, entity), or the AudioEmitter component."));
        if (changed) {
            std::string error;
            if (!writeAudioEvent(path_, d, &error)) logError("{}", error);
            AudioEngine::instance().reloadProject();
        }
        return true;
    }

    void reloadBuses() {
        buses_.clear();
        mixer_ = MixerDesc::defaults();
        nlohmann::json j;
        if (readJsonFile(context_->project().audioDir() / "Mixer.json", j)) mixer_ = MixerDesc::fromJson(j);
        for (const BusDesc& b : mixer_.buses) buses_.push_back(b.name);
    }

    // ---- Audio Mixer window: the buses of Mixer.json and the engine's state
    void drawMixer() {
        if (!mixerLoaded_) {
            reloadBuses();
            mixerLoaded_ = true;
            mixerUndo_.reset();  // the history starts with the file as loaded
        }
        AudioEngine& engine = AudioEngine::instance();
        const AudioStats st = engine.stats();
        if (st.running)
            ImGui::TextDisabled("%s", trf("{} Hz, blocks of {} - {} - {} sounds playing ({} in 3D)", st.sampleRate, st.frameSize, st.spatializer,
                                          st.instances, st.voices3d).c_str());
        else ImGui::TextDisabled("%s", tr("Audio is off: it starts with the first sound."));
        if (st.running && !st.device.empty() && st.device != "-") ImGui::TextDisabled("%s", trf("Device: {}", st.device).c_str());
        if (st.running && !st.acoustics.empty()) ImGui::TextDisabled("%s", trf("Acoustics: {}", st.acoustics).c_str());
        ImGui::SeparatorText(tr("Buses (Audio/Mixer.json)"));
        bool changed = ui::sliderFloat("Master (dB)", &mixer_.masterVolumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
        int remove = -1;
        for (size_t i = 0; i < mixer_.buses.size(); ++i) {
            BusDesc& b = mixer_.buses[i];
            ImGui::PushID(static_cast<int>(i));
            changed |= ui::sliderFloat((b.name + " (dB)").c_str(), &b.volumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
            ImGui::SameLine();
            if (ui::iconButton("remove", ui::Icon::Close, tr("Remove the bus (its events play on Master)"))) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) {
            mixer_.buses.erase(mixer_.buses.begin() + remove);
            changed = true;
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        {
            ::me::editor::UndoService::Ignore notData;  // the name of a bus to add
            inputText("##newbus", newBus_);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(newBus_.empty() || newBus_ == "Master" ||
                             std::any_of(mixer_.buses.begin(), mixer_.buses.end(), [&](const BusDesc& b) { return b.name == newBus_; }));
        if (ImGui::Button(tr("Add bus"))) {
            mixer_.buses.push_back({newBus_, 0.0f});
            newBus_.clear();
            changed = true;
        }
        ImGui::EndDisabled();
        ui::hint(tr("Events choose their bus; game code changes bus volumes with Audio.SetBusVolume(\"Music\", 0.5f) (e.g. options menus)."));
        changed |= drawSnapshots();
        if (changed) {
            std::string error;
            if (!writeJsonFile(context_->project().audioDir() / "Mixer.json", mixer_.toJson(), &error)) logError("{}", error);
            buses_.clear();
            for (const BusDesc& b : mixer_.buses) buses_.push_back(b.name);
            engine.reloadProject();
        }
    }

    // Snapshots: mixer states that blend in on top (underwater, pause menu). Game code:
    // Audio.StartSnapshot("Underwater") / Audio.StopSnapshot("Underwater").
    bool drawSnapshots() {
        AudioEngine& engine = AudioEngine::instance();
        ImGui::SeparatorText(tr("Snapshots"));
        bool changed = false;
        int remove = -1;
        std::vector<std::string> targets{"Master"};
        for (const BusDesc& b : mixer_.buses) targets.push_back(b.name);
        for (size_t i = 0; i < mixer_.snapshots.size(); ++i) {
            SnapshotDesc& s = mixer_.snapshots[i];
            ImGui::PushID(static_cast<int>(i));
            const float intensity = engine.snapshotIntensity(s.name);
            const bool on = intensity > 0.0f;
            if (ui::iconButton("preview", on ? ui::Icon::Stop : ui::Icon::Play, on ? tr("Stop the snapshot") : tr("Start the snapshot (hear it with a preview)"), on)) {
                if (on) engine.stopSnapshot(s.name);
                else engine.startSnapshot(s.name);
            }
            ImGui::SameLine();
            const bool open = ImGui::TreeNodeEx("snapshot", ImGuiTreeNodeFlags_SpanAvailWidth, "%s%s", s.name.c_str(),
                                                on ? trf("  ({:.0f}%)", intensity * 100).c_str() : "");
            if (open) {
                std::string name = s.name;
                if (inputText(tr("Name"), name) && !name.empty() && !mixer_.findSnapshot(name)) {
                    engine.stopSnapshot(s.name);
                    s.name = name, changed = true;
                }
                changed |= ui::sliderFloat(tr("Fade in (s)"), &s.fadeIn, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
                changed |= ui::sliderFloat(tr("Fade out (s)"), &s.fadeOut, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
                int removeBus = -1;
                for (size_t b = 0; b < s.buses.size(); ++b) {
                    SnapshotBus& sb = s.buses[b];
                    ImGui::PushID(static_cast<int>(b));
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
                    if (ImGui::BeginCombo("##bus", sb.bus.empty() ? "Master" : sb.bus.c_str())) {
                        for (const std::string& t : targets)
                            if (ImGui::Selectable(t.c_str(), t == sb.bus)) sb.bus = t, changed = true;
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
                    changed |= ImGui::SliderFloat("##db", &sb.volumeDb, -40.0f, 12.0f, tr("%.1f dB"));
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
                    changed |= ImGui::SliderFloat("##lp", &sb.lowpassHz, 0.0f, 20000.0f, sb.lowpassHz > 0.0f ? tr("lowpass %.0f Hz") : tr("no lowpass"),
                                                  ImGuiSliderFlags_Logarithmic);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Muffles the bus down to this frequency (underwater, behind a door). 0 = off."));
                    ImGui::SameLine();
                    if (ui::iconButton("remove", ui::Icon::Close, tr("Remove"))) removeBus = static_cast<int>(b);
                    ImGui::PopID();
                }
                if (removeBus >= 0) s.buses.erase(s.buses.begin() + removeBus), changed = true;
                if (ui::button(tr("+ Bus"))) {
                    s.buses.push_back({"Master", -6.0f, 0.0f});
                    changed = true;
                }
                ImGui::SameLine();
                if (ui::button(tr("Delete snapshot"), ui::Icon::Close)) remove = static_cast<int>(i);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (remove >= 0) {
            engine.stopSnapshot(mixer_.snapshots[static_cast<size_t>(remove)].name);
            mixer_.snapshots.erase(mixer_.snapshots.begin() + remove);
            changed = true;
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        inputText("##newsnapshot", newSnapshot_);
        ImGui::SameLine();
        ImGui::BeginDisabled(newSnapshot_.empty() || mixer_.findSnapshot(newSnapshot_));
        if (ui::button(tr("Add snapshot"))) {
            SnapshotDesc s;
            s.name = newSnapshot_;
            s.buses.push_back({"Master", -6.0f, 0.0f});
            mixer_.snapshots.push_back(s);
            newSnapshot_.clear();
            changed = true;
        }
        ImGui::EndDisabled();
        ui::hint(tr("A snapshot blends a mixer state in on top: e.g. Underwater (quieter, muffled), Pause (only music and UI). Game code: Audio.StartSnapshot(\"Underwater\")."));
        return changed;
    }

    // ---- tools
    fs::path resolvePath(const std::string& p) const {
        fs::path path = pathFromUtf8(p);
        if (path.is_relative()) path = context_->project().root / path;
        return path.lexically_normal();
    }

    ToolResult runEventTool(const ToolArgs& args) {
        AssetDatabase& assets = context_->assets();
        const fs::path path = resolvePath(args.string("path"));
        if (path.extension() != ".audioevent") throw ToolError("The path must end with .audioevent.");
        if (!isUnder(path, context_->project().audioDir()))
            throw ToolError("Audio events live under Audio/ (e.g. Audio/Events/" + pathToUtf8(path.filename()) + ").");
        std::error_code ec;
        nlohmann::json j = AudioEventDesc{}.toJson();
        if (fs::exists(path, ec)) {
            AudioEventDesc existing;
            std::string error;
            if (!readAudioEvent(path, existing, &error)) throw ToolError(error);
            j = existing.toJson();
        }
        // a sound given as a path or an id -> the id
        auto soundId = [&](const nlohmann::json& sj) {
            const std::string ref = sj.is_string() ? sj.get<std::string>() : std::string();
            AssetId id = AssetDatabase::idFromString(ref);
            const AssetInfo* info = id ? assets.find(id) : assets.findByPath(resolvePath(ref));
            if (!info || info->type != AssetType::Audio)
                throw ToolError("'" + ref + "' is not a sound file under Audio/ (wav, ogg, flac, mp3; Audio/Sources).");
            return AssetDatabase::idToString(info->id);
        };
        nlohmann::json instrumentKeys = nlohmann::json::object();  // playlist / loop of a simple event
        if (args.has("settings")) {
            const nlohmann::json s = args.get("settings");
            if (!s.is_object()) throw ToolError("settings must be an object.");
            for (auto it = s.begin(); it != s.end(); ++it) {
                if (it.key() == "sounds") continue;
                if (it.key() == "playlist" || it.key() == "loop") instrumentKeys[it.key()] = it.value();
                else if (it.key() == "loopRegion" && it.value().is_null()) j.erase("loopRegion");
                else j[it.key()] = it.value();
            }
            // sounds of instruments may be paths
            if (auto tracks = j.find("tracks"); tracks != j.end() && tracks->is_array())
                for (nlohmann::json& t : *tracks)
                    if (auto ins = t.find("instruments"); ins != t.end() && ins->is_array())
                        for (nlohmann::json& in : *ins)
                            if (auto snd = in.find("sounds"); snd != in.end() && snd->is_array())
                                for (nlohmann::json& sj : *snd) {
                                    if (sj.is_string()) sj = {{"source", sj}};
                                    if (sj.is_object() && sj.contains("source")) sj["source"] = soundId(sj["source"]);
                                }
        }
        AudioEventDesc d = AudioEventDesc::fromJson(j);
        if (args.has("sounds") || !instrumentKeys.empty()) {
            if (!d.isSimple())
                throw ToolError("This event is a timeline (several instruments, a loop region, automation or conditions): change its "
                                "instruments with settings.tracks.");
            AudioInstrument& in = d.simpleInstrument();
            if (args.has("sounds")) {
                in.sounds.clear();
                for (const nlohmann::json& sj : args.get("sounds")) in.sounds.push_back({AssetDatabase::idFromString(soundId(sj)), 1.0f});
            }
            if (instrumentKeys.contains("loop")) in.loop = instrumentKeys["loop"].get<bool>();
            if (instrumentKeys.contains("playlist")) {
                const std::string p = instrumentKeys["playlist"].get<std::string>();
                in.playlist = p == "shuffle" ? Playlist::Shuffle : p == "sequential" ? Playlist::Sequential : Playlist::Random;
            }
        }
        std::string error;
        if (!writeAudioEvent(path, d, &error)) throw ToolError(error);
        context_->refreshAssets();
        AudioEngine::instance().reloadProject();
        const AssetInfo* info = assets.findByPath(path);
        nlohmann::json out = d.toJson();
        if (info) out["assetId"] = AssetDatabase::idToString(info->id);
        if (info && args.boolean("preview", false)) playPreview(*info);
        if (std::find(buses_.begin(), buses_.end(), d.bus) == buses_.end() && !d.bus.empty()) {
            reloadBuses();
            if (std::find(buses_.begin(), buses_.end(), d.bus) == buses_.end())
                out["warning"] = "bus '" + d.bus + "' is not in Audio/Mixer.json: the event plays on Master";
        }
        if (path == path_) path_.clear();  // the inspector reloads it
        designer_.reloadIfChanged(*context_, path);
        return ToolResult::json(out);
    }

    ToolResult runStatusTool() {
        const AudioStats st = AudioEngine::instance().stats();
        reloadBuses();
        nlohmann::json snapshots = nlohmann::json::array();
        for (const SnapshotDesc& s : mixer_.snapshots) snapshots.push_back(s.name);
        nlohmann::json globals = nlohmann::json::array();
        for (const AudioParameterDesc& g : audioui::parametersOf(*context_, AudioEventDesc{})) globals.push_back(g.name);
        nlohmann::json events = nlohmann::json::array();
        AssetDatabase& assets = context_->assets();
        for (const AssetInfo* info : assets.all()) {
            if (info->type != AssetType::AudioEvent) continue;
            AudioEventDesc d;
            if (!readAudioEvent(info->path, d)) continue;
            nlohmann::json sounds = nlohmann::json::array();
            for (AssetId s : d.allSounds()) sounds.push_back(assets.find(s) ? assets.find(s)->relative : "(missing)");
            nlohmann::json params = nlohmann::json::array();
            for (const AudioParameterDesc& p : d.parameters) params.push_back(p.name);
            events.push_back({{"path", info->relative},
                              {"assetId", AssetDatabase::idToString(info->id)},
                              {"sounds", sounds},
                              {"loops", d.loops()},
                              {"timeline", !d.isSimple()},
                              {"tracks", d.tracks.size()},
                              {"parameters", params},
                              {"spatial", d.spatial},
                              {"bus", d.bus}});
        }
        return ToolResult::json({{"running", st.running},
                                 {"device", st.device},
                                 {"sampleRate", st.sampleRate},
                                 {"frameSize", st.frameSize},
                                 {"spatializer", st.spatializer},
                                 {"acoustics", st.acoustics},
                                 {"playing", st.instances},
                                 {"buses", buses_},
                                 {"snapshots", snapshots},
                                 {"globalParameters", globals},
                                 {"events", events}});
    }

    // the event in the inspector
    fs::path path_;
    AssetId eventAsset_ = 0;
    AudioEventDesc event_;
    bool loaded_ = false;
    std::string error_;
    // previews
    InstanceId preview_ = 0;
    bool previewIn3d_ = false;
    float previewAngle_ = 60.0f;
    float previewDistance_ = 3.0f;
    // mixer
    MixerDesc mixer_;
    // Mixer.json as it was: undo writes it back and the engine reloads it
    ::me::editor::SnapshotUndo mixerUndo_{tr("Audio Mixer"), [this] { return mixer_.toJson(); }, [this](const nlohmann::json& j) {
        mixer_ = MixerDesc::fromJson(j);
        std::string error;
        if (!writeJsonFile(context_->project().audioDir() / "Mixer.json", mixer_.toJson(), &error)) logError("{}", error);
        buses_.clear();
        for (const BusDesc& b : mixer_.buses) buses_.push_back(b.name);
        AudioEngine::instance().reloadProject();
    }};
    std::vector<std::string> buses_;
    bool mixerLoaded_ = false;
    std::string newBus_;
    std::string newSnapshot_;
    // the Audio Designer window
    AudioDesigner designer_;
    bool focusDesigner_ = false;
    // settings
    std::string newGlobal_;
    AudioProjectSettings settings_;
    bool settingsLoaded_ = false;
};

}  // namespace

std::unique_ptr<EditorPackage> createAudioEditor() { return std::make_unique<AudioEditor>(); }

}  // namespace me::editor
