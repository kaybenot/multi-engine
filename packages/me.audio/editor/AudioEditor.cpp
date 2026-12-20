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

#include "AudioBake.h"
#include "me/audio/Bake.h"
#include "me/audio/Loudness.h"
#include "me/audio/OfflineRender.h"
#include "me/audio/Plugin.h"
#include "AudioDesigner.h"
#include "AudioMixerWindow.h"
#include "AudioProfilerWindow.h"
#include "AudioUi.h"
#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/AudioSystem.h"
#include "me/audio/SoundFile.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/editor/Colors.h"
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
void setAudioEditorContext(EditorContext* context);  // AudioEditorApi.cpp: the C# editor API's tools
using namespace me::audio;

namespace {

using audioui::inputText;
using audioui::isUnder;
using audioui::uniqueFile;

class AudioEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        setAudioEditorContext(&context);
        // events and sounds edited outside (or by the editor's own windows) are heard at the next play
        AudioEngine::instance().setHotReload(true);
        // The sound project of the game: Audio/ next to Assets/.
        if (ensureAudioProject(context.project().audioDir())) {
            logInfo("{}", tr("Created the project's Audio/ folder: sounds go into Audio/Sources, audio events into Audio/Events."));
            context.refreshAssets();
        }
    }

    void detach() override {
        setAudioEditorContext(nullptr);
        AudioEngine::instance().stopOwner(previewOwner(), true);
        designer_.stopPreview();
        mixerWindow_.close();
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
        if (!engine.frameDriven()) engine.update();  // (the editor's frame does it once: the package's FrameHooks)
    }

    // A game build: the client's Audio/ folder. Sounds are written as ADPCM at the project's sample rate unless
    // their events stream them or keep them lossless (me/audio/SoundFile.h); the server plays nothing and gets
    // nothing.
    bool buildContent(BuildContent& build, std::string* error) override {
        if (!build.client) return true;
        AudioBuildReport report;
        AudioProjectSettings settings;
        nlohmann::json j;
        if (readJsonFile(build.projectRoot / "Audio" / "audio.project.json", j) && j.is_object()) settings = AudioProjectSettings::fromJson(j);
        if (!buildAudioFolder(build.projectRoot / "Audio", build.content / "Audio", settings.compressInBuilds, report, error)) return false;
        build.files += report.files;
        if (report.compressed > 0 && build.log)
            build.log("build:   audio: " + std::to_string(report.compressed) + " sounds compressed, " + std::to_string(report.bytesBefore / 1024) + " kB -> " +
                      std::to_string(report.bytesAfter / 1024) + " kB");
        // events whose tracks sound the same every time: rendered into one sound each (me/audio/Bake.h)
        if (settings.bakeInBuilds) {
            BakeOptions bo;
            bo.projectAudio = build.projectRoot / "Audio";
            bo.buildAudio = build.content / "Audio";
            bo.quality = settings.bakeQuality;
            BakeReport baked;
            if (!bakeAudioEvents(bo, baked, error)) return false;
            build.files += static_cast<int>(baked.events.size()) * 2;
            if (build.log)
                for (const std::string& line : bakeReportLines(baked)) build.log("build:   audio: " + line);
        }
        return true;
    }

    void onEvent(EditorEvent event) override {
        if (event != EditorEvent::FilesChanged) return;
        AudioEngine::instance().reloadProject();
        designer_.reloadIfChanged(*context_, designer_.file());
        designer_.filesChanged();
        mixerWindow_.filesChanged(*context_);
        settingsLoaded_ = false;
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
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Choose an audio event (Audio/Events)."));
        }
        return changed;
    }

    void windows(std::vector<WindowEntry>& out) const override {
        out.push_back({"AudioDesigner", tr("Audio"), tr("Audio Designer")});
        out.push_back({"AudioMixer", tr("Audio"), tr("Audio Mixer")});
        out.push_back({"AudioProfiler", tr("Audio"), tr("Audio Profiler")});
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
        if (bool& open = context_->windowOpen("AudioMixer"); open) mixerWindow_.drawWindow(*context_, open);
        if (bool& open = context_->windowOpen("AudioProfiler"); open) profiler_.drawWindow(*context_, open);
    }

    // Min / max distance of the selected emitter's event: circles on the ground plane.
    void drawSceneOverlay(const SceneOverlay& view) override {
        // the Audio Profiler's overlay: every playing 3D sound of the world in the view
        if (view.world && view.playing && profiler_.overlay() && context_->windowOpen("AudioProfiler"))
            profiler_.drawOverlay(*context_, view, static_cast<Owner>(view.world));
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
        circle(desc->minDistance, ui::color(ui::Role::Loop, 0.9f));
        circle(desc->maxDistance, ui::color(ui::Role::Loop, 0.55f));
        if (desc->effectiveCullDistance() > desc->maxDistance) circle(desc->effectiveCullDistance(), ui::color(ui::Role::TextDim, 0.5f));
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
        const ImU32 color = ui::color(ui::Role::Accent, 0.85f);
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
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Sounds mixed at once. When more want to play, the least audible ones become virtual: their time goes on, nothing is mixed, and they come back when there is room."));
        changed |= ui::sliderInt(tr("Max 3D voices through the spatializer"), &settings_.maxSpatialVoices, 0, 128, "%d", 0, 1024);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many 3D events get HRTF and occlusion (Steam Audio); the others are panned."));
        changed |= ui::sliderFloat(tr("Virtual below (dB)"), &settings_.virtualBelowDb, -90.0f, -30.0f, "%.0f", -120.0f, -20.0f);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A sound heard quieter than this is not mixed."));
        changed |= ui::sliderInt(tr("Decoded sounds (MB)"), &settings_.cacheMb, 32, 1024, "%d", 8, 65536);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Memory for decoded sounds; beyond it the ones played longest ago are dropped."));
        if (ImGui::BeginCombo(tr("Output device"), settings_.device.empty() ? tr("Default device") : settings_.device.c_str())) {
            if (ImGui::Selectable(tr("Default device"), settings_.device.empty())) settings_.device.clear(), changed = true;
            for (const std::string& name : AudioEngine::instance().devices())
                if (ImGui::Selectable(name.c_str(), name == settings_.device)) settings_.device = name, changed = true;
            ImGui::EndCombo();
        }
        changed |= ImGui::Checkbox(tr("Compress sounds in game builds"), &settings_.compressInBuilds);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Builds write .wav and .flac sounds as ADPCM at the project's sample rate (about a quarter of the size). Streamed, looping and lossless events keep their files."));
        changed |= ImGui::Checkbox(tr("Bake events in game builds"), &settings_.bakeInBuilds);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Tracks that sound the same every time (no parameters, nothing random) are rendered into one Ogg Vorbis sound per event, so the game plays a stream instead of computing instruments and effects. Each event chooses: Auto, Always or Never (its Bake in builds)."));
        if (settings_.bakeInBuilds) {
            changed |= ui::dragFloat(tr("Baked sound quality"), &settings_.bakeQuality, 0.01f, -0.1f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Ogg Vorbis quality: 0.3 is about 110 kbit/s, 0.5 about 160, 0.8 about 250 (stereo, 48 kHz)."));
        }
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
                "AudioEmitter component (Audio.Play(entity) on the server). Give only what changes: top-level keys of settings replace "
                "the event's. A simple event (one clip): sounds (paths of wav/ogg/flac/mp3 under Audio/, or asset ids; replaces the "
                "list), playlist (random | shuffle | sequential), loop. Settings: volumeDb, volumeRandomDb, pitchSemitones, "
                "pitchRandomSemitones, stream (music / long ambiences), bus (a bus of Audio/Mixer.json; empty = Master), spatial (false = "
                "2D: UI, music), spatialBlend, minDistance / maxDistance (m), rolloff (inverse | linear | none), hrtf, airAbsorption, "
                "occlusion, reverb, maxInstances, stealing (oldest | none), cooldown, fadeIn / fadeOut (s), bake (auto | always | never: "
                "what a game build renders into one sound). Timeline: parameters [{name, min, max, default, seekSpeed, kind: "
                "continuous | discrete | labeled, labels}]; tracks [{id ('t1'), name, volumeDb, mute, clips: [{id, name, start, length "
                "(0 = the sound's), offset (s into the sound), reverse, sounds: [{source: path or id, weight}], playlist, loop, volumeDb, "
                "volumeRandomDb, pitchSemitones, pitchRandomSemitones, fadeIn, fadeOut, fadeInCurve / fadeOutCurve (linear | equalPower | "
                "exponential | sCurve), probability, stretch, sourceTempo, pattern (a note clip), condition: {parameter, min, max}}], "
                "chain: [{id, plugin (see audio_plugins), params: {id: value}, bypass, sidechain}], instrument: {id 'inst', plugin "
                "'me.synth' | 'me.sampler' | ..., params, state} (an instrument track), sends: [{bus, levelDb}], layer: {parameter, min, max "
                "| label, fade}, automation: [{target: volume | pitch, parameter, points: [[x, y], ...]}]}]; chain (the event's effects); "
                "modulations [{target ('t1.volume', 't1.eq.frequency', 'comp.threshold', 'event.pitch'), source: parameter | time | lfo | "
                "envelope | random | follower, parameter, points, shape, depth, rate, sync, ...}]; tempo, meterBeats, meterNote, markers "
                "[{name, time, tempo, meterBeats}], sections [{name, start, end, loop}], transitions [{from, to, quantize: now | beat | "
                "bar | sectionEnd | marker, kind: cut | crossfade | ring, fade, parameter, min, max, label}], patterns [{id, name, "
                "length (beats), notes: [[key, start, length, velocity], ...]}]; loopRegion {start, end} (null = none). Game code: "
                "AudioInstance.SetParameter, TransitionTo, Audio.PlayStinger. Returns the event with its asset id and which tracks a "
                "build bakes (and why the others stay live). Listen to the result with audio_render.",
            .input = ToolSchema()
                         .string("path", "The .audioevent, e.g. 'Audio/Events/Footsteps.audioevent' (created if missing)", true)
                         .stringArray("sounds", "Sound files, e.g. ['Audio/Sources/step1.wav', 'Audio/Sources/step2.wav']")
                         .object("settings", "Any other keys of the event (see the description), e.g. {\"volumeDb\": -6, \"pitchRandomSemitones\": 1}")
                         .boolean("preview", "Play it once in the editor"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runEventTool(args); },
        });
        tools.add({
            .name = "audio_plugins",
            .title = "Audio effects and instruments",
            .description = "The effects, instruments and modulators registered now (built-in ones, me.audio.music's synthesizer and sampler, "
                           "and those of project packages): id (what an event's chain or instrument names), name, kind, category, "
                           "description, flags (tail, latency, sidechain, spatial), presets and parameter ids. Give id for one plugin's "
                           "parameters with their units, ranges, defaults and choices.",
            .input = ToolSchema()
                         .choice("kind", "Only effects, instruments or modulators", {"all", "effect", "instrument", "modulator"})
                         .string("id", "One plugin, e.g. 'me.compressor', with its parameters"),
            .readOnly = true,
            .handler = [this](const ToolArgs& args, ToolCall&) { return runPluginsTool(args); },
        });
        tools.add({
            .name = "audio_render",
            .title = "Listen to an audio event",
            .description = "Renders an .audioevent offline (2D, faster than real time, the same every time) and tells what it sounds like "
                           "in numbers: length, peak and true peak (dBFS / dBTP), loudness (integrated LUFS, loudest 3 s, range), the level "
                           "in octave bands from 31.5 Hz to 16 kHz, the level every quarter second, where sound starts and ends. "
                           "Parameters set the event's parameters ({\"Intensity\": 1}); from / to render a range of the timeline (a "
                           "looping event plays its loop once, then the rest); tracks renders some tracks only (names or ids). file "
                           "(.wav or .ogg, inside the project, e.g. 'Exports/Battle.wav') also writes it.",
            .input = ToolSchema()
                         .string("path", "The .audioevent, e.g. 'Audio/Events/Battle.audioevent'", true)
                         .object("parameters", "Values of its parameters, e.g. {\"Intensity\": 0.8}")
                         .number("from", "Seconds of the timeline to start at (default 0)")
                         .number("to", "Seconds of the timeline to stop at (clips still ring out for tail)")
                         .number("seconds", "Seconds to render at most (default 30, or to - from + tail)")
                         .number("tail", "Seconds after the end (default 1)")
                         .stringArray("tracks", "Only these tracks (names or ids)")
                         .string("file", "Also write it: a .wav (24-bit) or .ogg inside the project"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runRenderTool(args); },
        });
        tools.add({
            .name = "audio_mixer",
            .title = "Audio mixer",
            .description = "Reads or changes Audio/Mixer.json: masterVolumeDb, masterChain (effects on Master: [{id, plugin, params, bypass}]), "
                           "limiter, limiterCeilingDb, buses [{name, parent, volumeDb, mute, chain, sends: [{bus, levelDb}], sidechain}], "
                           "snapshots [{name, fadeIn, fadeOut, priority, buses: [{bus, volumeDb, lowpassHz}], effects: [{bus, element, param, "
                           "value}]}]. Top-level keys of mixer replace the file's; routing is made valid (parents form a tree, no loops). "
                           "Also returns every bus's level now. Effects: see audio_plugins.",
            .input = ToolSchema().object("mixer", "Keys to replace, e.g. {\"buses\": [...]}; omitted: only read"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runMixerTool(args); },
        });
        tools.add({
            .name = "audio_status",
            .title = "Audio state",
            .description = "The audio engine: device, sample rate, spatializer (Steam Audio or the built-in panner), sounds playing, the audio "
                           "thread's time per block and its late blocks, what each playing event costs (ms per block, by track and effect), "
                           "buses of Audio/Mixer.json and its snapshots, global parameters, and every audio event of the project with its "
                           "sounds, parameters, tempo and sections, whether it is a timeline and what a build bakes of it.",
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
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s",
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
        AudioClip& in = d.simpleInstrument();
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
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Sounds belong in Audio/Sources: move it there (Tools > Check Project Layout)."));
        drawTransport(info);
        // its shape
        if (const Waveform* wave = designer_.waveforms().get(*context_, info.id)) {
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 size(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 5.0f);
            ImGui::Dummy(size);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), ImGui::GetColorU32(ImGuiCol_FrameBg), ui::rounding(ui::Shape::Frame));
            WaveformCache::draw(dl, *wave, p0, ImVec2(p0.x + size.x, p0.y + size.y), 0.0f, wave->seconds, ui::color(ui::Role::Waveform));
            ImGui::TextDisabled("%s", trf("{:.2f} s, {} Hz, {}", wave->seconds, wave->sampleRate, wave->channels == 1 ? tr("mono") : tr("stereo")).c_str());
        }
        if (ui::button(tr("Create Audio Event"))) createEvent(context_->project().audioDir() / "Events", {info.id});
        ui::hint(tr("Game code plays audio events, not sound files: an event names the sounds and how they play."));
        return true;
    }

    void drawTransport(const AssetInfo& info) {
        AudioEngine& engine = AudioEngine::instance();
        const bool playing = preview_ && engine.playing(preview_);
        if (ui::button(playing ? tr("Stop") : tr("Play"), playing ? ui::Icon::Stop : ui::Icon::Play)) {
            if (playing) engine.stop(preview_);
            else playPreview(info);
        }
    }

    // An audio event in the Inspector: the Audio Designer's document (one place an event is written from).
    bool drawEventInspector(const AssetInfo& info) {
        const fs::path file = info.path;
        return designer_.drawInspector(*context_, info, [this, file] { openDesigner(file); });
    }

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
            // sounds of clips may be paths
            if (auto tracks = j.find("tracks"); tracks != j.end() && tracks->is_array())
                for (nlohmann::json& t : *tracks)
                    for (const char* key : {"clips", "instruments"})
                        if (auto ins = t.find(key); ins != t.end() && ins->is_array())
                            for (nlohmann::json& in : *ins)
                                if (auto snd = in.find("sounds"); snd != in.end() && snd->is_array())
                                    for (nlohmann::json& sj : *snd) {
                                        if (sj.is_string()) sj = {{"source", sj}};
                                        if (sj.is_object() && sj.contains("source")) sj["source"] = soundId(sj["source"]);
                                    }
        }
        AudioEventDesc d = AudioEventDesc::fromJson(j);
        d.assignIds();
        if (args.has("sounds") || !instrumentKeys.empty()) {
            if (!d.isSimple())
                throw ToolError("This event is a timeline (several instruments, a loop region, automation or conditions): change its "
                                "instruments with settings.tracks.");
            AudioClip& in = d.simpleInstrument();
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
        if (!d.bus.empty() && d.bus != "Master") {
            const std::vector<std::string> buses = audioui::busNames(*context_);
            if (std::find(buses.begin(), buses.end(), d.bus) == buses.end())
                out["warning"] = "bus '" + d.bus + "' is not in Audio/Mixer.json: the event plays on Master";
        }
        // what a build does with it, and what is missing
        nlohmann::json bake{{"mode", d.bake == BakeMode::Always ? "always" : d.bake == BakeMode::Never ? "never" : "auto"}};
        const std::vector<int> baked = tracksToBake(d);
        nlohmann::json bakedNames = nlohmann::json::array(), live = nlohmann::json::array();
        for (size_t t = 0; t < d.tracks.size(); ++t) {
            if (std::find(baked.begin(), baked.end(), static_cast<int>(t)) != baked.end()) bakedNames.push_back(d.tracks[t].name);
            else live.push_back({{"track", d.tracks[t].name}, {"why", trackLiveReason(d, t)}});
        }
        bake["baked"] = bakedNames;
        bake["live"] = live;
        out["bake"] = bake;
        nlohmann::json missing = nlohmann::json::array();
        for (const AudioTrack& t : d.tracks) {
            for (const EffectElement& e : t.elements())
                if (!findPlugin(e.plugin)) missing.push_back(t.name + ": " + e.plugin);
        }
        for (const EffectElement& e : d.chain)
            if (!findPlugin(e.plugin)) missing.push_back("event: " + e.plugin);
        if (!missing.empty()) out["missingPlugins"] = missing;
        designer_.reloadIfChanged(*context_, path);
        designer_.filesChanged();
        return ToolResult::json(out);
    }

    // ---- audio_plugins
    ToolResult runPluginsTool(const ToolArgs& args) {
        const std::string kind = args.string("kind", "all"), id = args.string("id", "");
        nlohmann::json list = nlohmann::json::array();
        for (const PluginFactory& f : plugins()) {
            if (!id.empty() && id != f.info->id) continue;
            if (id.empty() && (f.info->flags & kPluginHidden)) continue;
            nlohmann::json j;
            describePlugin(*f.info, j);
            if (kind != "all" && j["kind"] != kind) continue;
            if (id.empty()) j.erase("parameters"), j["parameterIds"] = nlohmann::json::array();
            if (id.empty())
                for (int p = 0; p < f.info->paramCount; ++p) j["parameterIds"].push_back(f.info->params[p].id);
            list.push_back(std::move(j));
        }
        if (!id.empty() && list.empty()) throw ToolError("No plugin '" + id + "' is registered (its package may be off).");
        return ToolResult::json({{"plugins", list}, {"note", id.empty() ? "Give id for one plugin's parameters (ranges, units, choices)." : ""}});
    }

    // ---- audio_render: listen to an event without speakers
    ToolResult runRenderTool(const ToolArgs& args) {
        const fs::path path = resolvePath(args.string("path"));
        AudioEventDesc d;
        std::string error;
        if (!readAudioEvent(path, d, &error)) throw ToolError(error.empty() ? "Cannot read " + pathToUtf8(path) : error);
        d.spatial = false;
        d.cooldown = 0.0f;
        RenderOptions o;
        const float from = static_cast<float>(args.number("from", 0.0));
        const float to = static_cast<float>(args.number("to", -1.0));
        o.startTime = from;
        o.maxSeconds = static_cast<float>(std::clamp(args.number("seconds", to > from ? to - from + args.number("tail", 1.0) : 30.0), 0.1, 600.0));
        o.tailSeconds = static_cast<float>(args.number("tail", 1.0));
        if (const nlohmann::json& p = args.get("parameters"); p.is_object())
            for (auto it = p.begin(); it != p.end(); ++it)
                if (it.value().is_number()) o.parameters.emplace_back(it.key(), it.value().get<float>());
        for (const std::string& name : args.strings("tracks")) {
            int found = -1;
            for (size_t t = 0; t < d.tracks.size(); ++t)
                if (d.tracks[t].name == name || d.tracks[t].id == name) found = static_cast<int>(t);
            if (found < 0) throw ToolError("No track '" + name + "' in the event.");
            o.tracks.push_back(found);
        }
        RenderResult r;
        if (!renderEvent(d, o, r, &error)) throw ToolError(error);
        const double seconds = static_cast<double>(r.frames) / r.sampleRate;
        nlohmann::json out{{"seconds", seconds},
                           {"sampleRate", r.sampleRate},
                           {"peakDb", r.loudness.samplePeakDb},
                           {"truePeakDb", r.loudness.truePeakDb},
                           {"lufs", r.loudness.integrated},
                           {"shortTermMaxLufs", r.loudness.shortTermMax},
                           {"rangeLu", r.loudness.range}};
        const BandLevels bands = measureBands(r.samples.data(), r.frames, 2, r.sampleRate);
        nlohmann::json bandsJson = nlohmann::json::object();
        for (int b = 0; b < BandLevels::kBands; ++b) {
            char name[16];
            std::snprintf(name, sizeof(name), BandLevels::kCenters[b] < 1000 ? "%gHz" : "%gkHz", BandLevels::kCenters[b] < 1000 ? BandLevels::kCenters[b] : BandLevels::kCenters[b] / 1000.0f);
            bandsJson[name] = std::round(bands.db[b] * 10.0f) / 10.0f;
        }
        out["bandsDb"] = bandsJson;
        // the level over time (RMS dBFS of each quarter second) and where sound starts and ends
        nlohmann::json levels = nlohmann::json::array();
        const uint64_t step = r.sampleRate / 4;
        double firstSound = -1.0, lastSound = -1.0;
        for (uint64_t at = 0; at < r.frames; at += step) {
            double e = 0.0;
            const uint64_t n = std::min<uint64_t>(step, r.frames - at);
            for (uint64_t i = 0; i < n * 2; ++i) e += static_cast<double>(r.samples[at * 2 + i]) * r.samples[at * 2 + i];
            const double rms = std::sqrt(e / static_cast<double>(n * 2));
            levels.push_back(rms > 1e-6 ? std::round(200.0 * std::log10(rms)) / 10.0 : -120.0);
        }
        for (uint64_t i = 0; i < r.frames; ++i)
            if (std::fabs(r.samples[i * 2]) > 1e-4f || std::fabs(r.samples[i * 2 + 1]) > 1e-4f) {
                if (firstSound < 0.0) firstSound = static_cast<double>(i) / r.sampleRate;
                lastSound = static_cast<double>(i) / r.sampleRate;
            }
        out["levelsDbPerQuarterSecond"] = levels;
        out["soundFrom"] = firstSound;
        out["soundTo"] = lastSound;
        if (r.loudness.truePeakDb > -1.0f) out["warning"] = "true peak above -1 dBTP: it may clip after lossy encoding";
        if (args.has("file")) {
            const fs::path file = resolvePath(args.string("file"));
            if (!isUnder(file, context_->project().root)) throw ToolError("The file must be inside the project.");
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
            const bool ogg = file.extension() == ".ogg";
            if (!(ogg ? writeOggVorbis(file, r.samples.data(), r.frames, 2, r.sampleRate, 0.6f, &error)
                      : writeWavFile(file, r.samples.data(), r.frames, 2, r.sampleRate, 24, &error)))
                throw ToolError(error);
            out["file"] = pathToUtf8(file);
            context_->refreshAssets();
        }
        return ToolResult::json(out);
    }

    // ---- audio_mixer
    ToolResult runMixerTool(const ToolArgs& args) {
        const fs::path file = context_->project().audioDir() / "Mixer.json";
        nlohmann::json j = mixerWindow_.mixer(*context_).toJson();
        if (args.has("mixer")) {
            const nlohmann::json m = args.get("mixer");
            if (!m.is_object()) throw ToolError("mixer must be an object.");
            for (auto it = m.begin(); it != m.end(); ++it) j[it.key()] = it.value();
            MixerDesc desc = MixerDesc::fromJson(j);  // (sanitized: names, tree, no loops)
            std::string error;
            if (!writeJsonFile(file, desc.toJson(), &error)) throw ToolError(error);
            mixerWindow_.filesChanged(*context_);
            AudioEngine::instance().reloadProject();
            j = desc.toJson();
        }
        nlohmann::json out{{"mixer", j}};
        nlohmann::json live = nlohmann::json::array();
        for (const BusInfo& b : AudioEngine::instance().busInfos())
            live.push_back({{"name", b.name},
                            {"peakDb", std::max(b.peak[0], b.peak[1]) > 1e-6f ? 20.0f * std::log10(std::max(b.peak[0], b.peak[1])) : -120.0f},
                            {"gainReductionDb", b.gainReductionDb},
                            {"audible", b.audible}});
        out["buses"] = live;
        return ToolResult::json(out);
    }

    ToolResult runStatusTool() {
        const AudioStats st = AudioEngine::instance().stats();
        const MixerDesc& mixer = mixerWindow_.mixer(*context_);
        nlohmann::json snapshots = nlohmann::json::array();
        for (const SnapshotDesc& s : mixer.snapshots) snapshots.push_back(s.name);
        nlohmann::json buses = nlohmann::json::array();
        for (const BusDesc& b : mixer.buses) {
            nlohmann::json effects = nlohmann::json::array();
            for (const EffectElement& e : b.chain) effects.push_back(e.plugin);
            buses.push_back({{"name", b.name}, {"parent", b.parent.empty() ? "Master" : b.parent}, {"volumeDb", b.volumeDb}, {"effects", effects}});
        }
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
            nlohmann::json sections = nlohmann::json::array();
            for (const AudioSection& s : d.sections) sections.push_back(s.name);
            events.push_back({{"path", info->relative},
                              {"assetId", AssetDatabase::idToString(info->id)},
                              {"sounds", sounds},
                              {"loops", d.loops()},
                              {"timeline", !d.isSimple()},
                              {"tracks", d.tracks.size()},
                              {"parameters", params},
                              {"tempo", d.tempo},
                              {"sections", sections},
                              {"bakedTracks", tracksToBake(d).size()},
                              {"spatial", d.spatial},
                              {"bus", d.bus}});
        }
        nlohmann::json costs = nlohmann::json::array();
        for (const CostInfo& c : AudioEngine::instance().costs()) {
            nlohmann::json tracks = nlohmann::json::array();
            for (const CostInfo::Track& t : c.tracks) {
                nlohmann::json effects = nlohmann::json::object();
                for (const CostInfo::Element& e : t.elements) effects[e.plugin] = e.ms;
                nlohmann::json tj{{"name", t.name}, {"ms", t.ms}, {"effects", effects}};
                if (t.voices >= 0) tj["voices"] = t.voices;
                tracks.push_back(tj);
            }
            const AssetInfo* ev = assets.find(c.event);
            costs.push_back({{"event", ev ? ev->relative : std::string("(preview)")}, {"ms", c.ms}, {"tracks", tracks}});
        }
        return ToolResult::json({{"running", st.running},
                                 {"device", st.device},
                                 {"sampleRate", st.sampleRate},
                                 {"frameSize", st.frameSize},
                                 {"spatializer", st.spatializer},
                                 {"acoustics", st.acoustics},
                                 {"playing", st.instances},
                                 {"voices", st.voices},
                                 {"maxVoices", st.maxVoices},
                                 {"virtual", st.virtualInstances},
                                 {"mixMs", st.mixMs},
                                 {"mixPeakMs", st.mixPeakMs},
                                 {"blockMs", st.blockMs},
                                 {"lateBlocks", st.lateBlocks},
                                 {"costs", costs},
                                 {"costsNote", "costs are measured from the first call: call again a moment later for numbers"},
                                 {"plugins", plugins().size()},
                                 {"buses", buses},
                                 {"snapshots", snapshots},
                                 {"globalParameters", globals},
                                 {"events", events}});
    }

    // previews of the Inspector (sound files, the Play item of the file menu)
    InstanceId preview_ = 0;
    bool previewIn3d_ = false;
    float previewAngle_ = 60.0f;
    float previewDistance_ = 3.0f;
    AudioMixerWindow mixerWindow_;
    AudioProfilerWindow profiler_;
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
