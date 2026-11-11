// Editor part of package me.audio: the project's Audio/ folder (created with the project's first
// open, like an FMOD Studio project), the Audio Event inspector (sounds, playlist, volume and pitch
// with randomization, 3D distance, voice limits) with previews, previews of sound files, the Audio
// Mixer window (buses of Mixer.json, the engine's state), Project Settings > Audio, distance
// circles of the selected emitter in the scene view, and the audio_event / audio_preview tools.
#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/PlaySession.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

bool isUnder(const fs::path& path, const fs::path& folder) {
    const auto rel = path.lexically_normal().lexically_relative(folder.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

bool inputText(const char* label, std::string& value) {
    char buf[128];
    std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    if (!ImGui::InputText(label, buf, sizeof(buf)) && !ImGui::IsItemDeactivatedAfterEdit()) return false;
    if (value == buf) return false;
    value = buf;
    return true;
}

const char* kPlaylists[] = {TR_NOOP("Random"), TR_NOOP("Shuffle"), TR_NOOP("Sequential")};
const char* kRolloffs[] = {TR_NOOP("Inverse (realistic)"), TR_NOOP("Linear (silent at max)"), TR_NOOP("None")};
const char* kStealing[] = {TR_NOOP("Stop the oldest"), TR_NOOP("Do not play")};

class AudioEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        // The sound project of the game: Audio/ next to Assets/ (like an FMOD Studio project).
        if (ensureAudioProject(context.project().audioDir())) {
            logInfo("{}", tr("Created the project's Audio/ folder: sounds go into Audio/Sources, audio events into Audio/Events."));
            context.refreshAssets();
        }
    }

    void detach() override {
        AudioEngine::instance().stopOwner(previewOwner(), true);
        AudioEngine::instance().setFocus(nullptr);
    }

    void update(float /*dt*/) override {
        AudioEngine& engine = AudioEngine::instance();
        // In play mode only the client in the Game view is heard; previews always are.
        ClientHost* client = context_->playSession() ? context_->viewedClient() : nullptr;
        engine.setFocus(client ? static_cast<Owner>(&client->world()) : nullptr);
        engine.setListener(previewOwner(), Listener{});
        if (preview_ && engine.playing(preview_) && previewIn3d_) engine.setPosition(preview_, previewPosition(), {0, 0, -1});
        engine.update();
    }

    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::FilesChanged) AudioEngine::instance().reloadProject();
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
        if (asset.type != AssetType::Audio && asset.type != AssetType::AudioEvent) return false;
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
            if (ui::button(tr("Edit event"))) context_->selectFile(info->path);
        } else {
            ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Choose an audio event (Audio/Events)."));
        }
        return changed;
    }

    void drawMenu(Menu menu) override {
        if (menu == Menu::Window) ImGui::MenuItem(tr("Audio Mixer"), nullptr, &context_->windowOpen("AudioMixer"));
        if (menu == Menu::Entity && ImGui::BeginMenu(tr("Audio"))) {
            if (ImGui::MenuItem(tr("Audio Emitter"))) createEntityWith(TR_NOOP("Audio Emitter"), kAudioEmitterName);
            if (ImGui::MenuItem(tr("Audio Listener"))) createEntityWith(TR_NOOP("Audio Listener"), kAudioListenerName);
            ImGui::EndMenu();
        }
    }

    void drawWindows() override {
        bool& open = context_->windowOpen("AudioMixer");
        if (!open) return;
        ImGui::SetNextWindowSize(ImVec2(420, 380), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(windowTitle("Audio Mixer", "AudioMixer").c_str(), &open)) drawMixer();
        ImGui::End();
    }

    // Min / max distance of the selected emitter's event: circles on the ground plane.
    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world || view.selected == kInvalidEntity) return;
        const ComponentRegistry& reg = view.world->registry();
        const ComponentId emitterId = reg.idOf(kAudioEmitterName), transformId = reg.idOf(kTransformName);
        if (emitterId == kInvalidComponent || transformId == kInvalidComponent) return;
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
                "AudioEmitter component (Audio.Play(entity) on the server). Give only what changes: sounds (paths of wav/ogg/flac/mp3 "
                "under Audio/, or asset ids; replaces the list), playlist (random | shuffle | sequential), volumeDb, volumeRandomDb, "
                "pitchSemitones, pitchRandomSemitones, loop, stream (music / long ambiences), bus (a bus of Audio/Mixer.json: Music, SFX, "
                "Ambience, UI, ...; empty = Master), spatial (false = 2D: UI, music), spatialBlend 0..1, minDistance / maxDistance (m), "
                "rolloff (inverse | linear | none), hrtf, airAbsorption, maxInstances (0 = unlimited), stealing (oldest | none), cooldown "
                "(s), fadeIn / fadeOut (s). Returns the event with its asset id.",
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
                           "Audio/Mixer.json, and every audio event of the project with its sounds.",
            .input = ToolSchema(),
            .readOnly = true,
            .handler = [this](const ToolArgs&, ToolCall&) { return runStatusTool(); },
        });
    }

private:
    Owner previewOwner() const { return this; }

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
        for (AssetId id : sounds) d.sounds.push_back({id, 1.0f});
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

        // ---- sounds
        ImGui::SeparatorText(tr("Sounds"));
        changed |= drawSounds();
        int playlist = static_cast<int>(d.playlist);
        if (d.sounds.size() > 1 && combo(tr("Playlist"), playlist, kPlaylists, 3)) d.playlist = static_cast<Playlist>(playlist), changed = true;

        // ---- volume and pitch
        ImGui::SeparatorText(tr("Volume and pitch"));
        changed |= ui::sliderFloat(tr("Volume (dB)"), &d.volumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
        changed |= ui::sliderFloat(tr("Random volume (dB)"), &d.volumeRandomDb, 0.0f, 12.0f, "%.1f", 0.0f, 48.0f);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Each play is up to this much quieter: repeated sounds stop sounding mechanical."));
        changed |= ui::sliderFloat(tr("Pitch (semitones)"), &d.pitchSemitones, -24.0f, 24.0f, "%.1f", -48.0f, 48.0f);
        changed |= ui::sliderFloat(tr("Random pitch (semitones)"), &d.pitchRandomSemitones, 0.0f, 6.0f, "%.2f", 0.0f, 24.0f);
        changed |= ImGui::Checkbox(tr("Loop"), &d.loop);
        ImGui::SameLine();
        changed |= ImGui::Checkbox(tr("Stream"), &d.stream);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Read the file while it plays (music, long ambiences) instead of decoding it all first."));
        if (ImGui::BeginCombo(tr("Bus"), d.bus.empty() ? "Master" : d.bus.c_str())) {
            if (ImGui::Selectable("Master", d.bus.empty())) d.bus.clear(), changed = true;
            for (const std::string& b : buses_)
                if (ImGui::Selectable(b.c_str(), b == d.bus)) d.bus = b, changed = true;
            ImGui::EndCombo();
        }

        // ---- 3D
        ImGui::SeparatorText(tr("3D"));
        changed |= ImGui::Checkbox(tr("3D sound"), &d.spatial);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Off: 2D (UI, music): the same everywhere, wherever it is played."));
        if (d.spatial) {
            changed |= ui::sliderFloat(tr("Spatial blend"), &d.spatialBlend, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
            changed |= ui::sliderFloat(tr("Min distance (m)"), &d.minDistance, 0.1f, 20.0f, "%.1f", 0.01f, 10000.0f);
            changed |= ui::sliderFloat(tr("Max distance (m)"), &d.maxDistance, 1.0f, 200.0f, "%.1f", d.minDistance, 100000.0f);
            int rolloff = static_cast<int>(d.rolloff);
            if (combo(tr("Rolloff"), rolloff, kRolloffs, 3)) d.rolloff = static_cast<Rolloff>(rolloff), changed = true;
            drawRolloffCurve(d);
            changed |= ImGui::Checkbox(tr("HRTF (headphones)"), &d.hrtf);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Binaural 3D sound with Steam Audio (above, below, behind). Off: plain left/right panning for speakers."));
            ImGui::SameLine();
            changed |= ImGui::Checkbox(tr("Air absorption"), &d.airAbsorption);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Far sounds lose their high frequencies (Steam Audio)."));
        }

        // ---- voices
        ImGui::SeparatorText(tr("Voices"));
        changed |= ui::sliderInt(tr("Max instances"), &d.maxInstances, 0, 32, "%d", 0, 1024);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many times this event may play at once (per client). 0 = unlimited."));
        if (d.maxInstances > 0) {
            int stealing = static_cast<int>(d.stealing);
            if (combo(tr("When full"), stealing, kStealing, 2)) d.stealing = static_cast<Stealing>(stealing), changed = true;
        }
        changed |= ui::sliderFloat(tr("Cooldown (s)"), &d.cooldown, 0.0f, 2.0f, "%.2f", 0.0f, 600.0f);
        changed |= ui::sliderFloat(tr("Fade in (s)"), &d.fadeIn, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
        changed |= ui::sliderFloat(tr("Fade out (s)"), &d.fadeOut, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);

        ui::hint(tr("Game code: Audio.PlayOneShot(event, position), Audio.Start(event, entity), or the AudioEmitter component."));
        if (changed) {
            std::string error;
            if (!writeAudioEvent(path_, d, &error)) logError("{}", error);
            AudioEngine::instance().reloadProject();
        }
        return true;
    }

    bool drawSounds() {
        AudioEventDesc& d = event_;
        AssetDatabase& assets = context_->assets();
        bool changed = false;
        int remove = -1;
        for (size_t i = 0; i < d.sounds.size(); ++i) {
            AudioEventSound& s = d.sounds[i];
            ImGui::PushID(static_cast<int>(i));
            const AssetInfo* info = assets.find(s.source);
            const std::string name = info ? pathToUtf8(info->path.filename()) : s.source ? tr("(sound file missing)") : "-";
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * (d.sounds.size() > 1 ? 0.55f : 0.8f));
            if (ImGui::BeginCombo("##sound", name.c_str())) {
                for (const AssetInfo* a : assets.all())
                    if (a->type == AssetType::Audio && ImGui::Selectable(a->relative.c_str(), a->id == s.source)) s.source = a->id, changed = true;
                ImGui::EndCombo();
            }
            changed |= acceptSoundDrop(&s);
            if (d.sounds.size() > 1 && d.playlist == Playlist::Random) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
                if (ImGui::DragFloat("##weight", &s.weight, 0.05f, 0.0f, 100.0f, "%.2f")) s.weight = std::max(0.0f, s.weight), changed = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Weight: how often this sound is picked compared to the others."));
            }
            ImGui::SameLine();
            if (info && ui::iconButton("play", ui::Icon::Play, tr("Play this sound"))) playPreview(*info);
            ImGui::SameLine();
            if (ui::iconButton("remove", ui::Icon::Close, tr("Remove"))) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) {
            d.sounds.erase(d.sounds.begin() + remove);
            changed = true;
        }
        if (d.sounds.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("No sounds yet: add some, or drag sound files here."));
        if (ImGui::Button(tr("Add sound"))) {
            d.sounds.push_back({});
            changed = true;
        }
        changed |= acceptSoundDrop(nullptr);
        return changed;
    }

    // A sound file dropped from the content browser: onto a row (replaces it) or the button (adds it).
    bool acceptSoundDrop(AudioEventSound* into) {
        if (!ImGui::BeginDragDropTarget()) return false;
        bool changed = false;
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            const AssetInfo* info = context_->assets().find(id);
            if (info && info->type == AssetType::Audio) {
                if (into) into->source = id;
                else event_.sounds.push_back({id, 1.0f});
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
        return changed;
    }

    void drawRolloffCurve(const AudioEventDesc& d) {
        float values[64];
        const float range = d.maxDistance * 1.25f;
        for (int i = 0; i < 64; ++i) values[i] = distanceGain(d.rolloff, range * static_cast<float>(i) / 63.0f, d.minDistance, d.maxDistance);
        ImGui::PlotLines("##rolloff", values, 64, 0, trf("0 .. {:.0f} m", range).c_str(), 0.0f, 1.05f,
                         ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 4));
    }

    static bool combo(const char* label, int& value, const char* const* names, int count) {
        bool changed = false;
        if (ImGui::BeginCombo(label, tr(names[std::clamp(value, 0, count - 1)]))) {
            for (int i = 0; i < count; ++i)
                if (ImGui::Selectable(tr(names[i]), i == value)) value = i, changed = true;
            ImGui::EndCombo();
        }
        return changed;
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
        }
        AudioEngine& engine = AudioEngine::instance();
        const AudioStats st = engine.stats();
        if (st.running)
            ImGui::TextDisabled("%s", trf("{} Hz, blocks of {} - {} - {} sounds playing ({} in 3D)", st.sampleRate, st.frameSize, st.spatializer,
                                          st.instances, st.voices3d).c_str());
        else ImGui::TextDisabled("%s", tr("Audio is off: it starts with the first sound."));
        if (st.running && !st.device.empty() && st.device != "-") ImGui::TextDisabled("%s", trf("Device: {}", st.device).c_str());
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
        inputText("##newbus", newBus_);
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
        if (changed) {
            std::string error;
            if (!writeJsonFile(context_->project().audioDir() / "Mixer.json", mixer_.toJson(), &error)) logError("{}", error);
            buses_.clear();
            for (const BusDesc& b : mixer_.buses) buses_.push_back(b.name);
            engine.reloadProject();
        }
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
        if (args.has("settings")) {
            const nlohmann::json s = args.get("settings");
            if (!s.is_object()) throw ToolError("settings must be an object.");
            for (auto it = s.begin(); it != s.end(); ++it)
                if (it.key() != "sounds") j[it.key()] = it.value();
        }
        if (args.has("sounds")) {
            nlohmann::json sounds = nlohmann::json::array();
            for (const nlohmann::json& sj : args.get("sounds")) {
                const std::string ref = sj.is_string() ? sj.get<std::string>() : std::string();
                AssetId id = AssetDatabase::idFromString(ref);
                const AssetInfo* info = id ? assets.find(id) : assets.findByPath(resolvePath(ref));
                if (!info || info->type != AssetType::Audio)
                    throw ToolError("'" + ref + "' is not a sound file under Audio/ (wav, ogg, flac, mp3; Audio/Sources).");
                sounds.push_back({{"source", AssetDatabase::idToString(info->id)}});
            }
            j["sounds"] = sounds;
        }
        const AudioEventDesc d = AudioEventDesc::fromJson(j);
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
        return ToolResult::json(out);
    }

    ToolResult runStatusTool() {
        const AudioStats st = AudioEngine::instance().stats();
        reloadBuses();
        nlohmann::json events = nlohmann::json::array();
        AssetDatabase& assets = context_->assets();
        for (const AssetInfo* info : assets.all()) {
            if (info->type != AssetType::AudioEvent) continue;
            AudioEventDesc d;
            if (!readAudioEvent(info->path, d)) continue;
            nlohmann::json sounds = nlohmann::json::array();
            for (const AudioEventSound& s : d.sounds) sounds.push_back(assets.find(s.source) ? assets.find(s.source)->relative : "(missing)");
            events.push_back({{"path", info->relative}, {"assetId", AssetDatabase::idToString(info->id)}, {"sounds", sounds}, {"loop", d.loop},
                              {"spatial", d.spatial}, {"bus", d.bus}});
        }
        return ToolResult::json({{"running", st.running},
                                 {"device", st.device},
                                 {"sampleRate", st.sampleRate},
                                 {"frameSize", st.frameSize},
                                 {"spatializer", st.spatializer},
                                 {"playing", st.instances},
                                 {"buses", buses_},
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
    std::vector<std::string> buses_;
    bool mixerLoaded_ = false;
    std::string newBus_;
    // settings
    AudioProjectSettings settings_;
    bool settingsLoaded_ = false;
};

}  // namespace

std::unique_ptr<EditorPackage> createAudioEditor() { return std::make_unique<AudioEditor>(); }

}  // namespace me::editor
