// Editor part of package me.audio: the project's Audio/ folder (created with the project's first
// open), the Audio Designer window (events as timelines: tracks,
// instruments, parameters, automation, loop region - see AudioDesigner.h), the Audio Event inspector
// (a simple event's sounds and the macros: volume and pitch with randomization, bus, 3D, voices)
// with previews, previews of sound files, the Audio Mixer window (buses and snapshots of Mixer.json,
// the engine's state), Project Settings > Audio (output, global parameters, Steam Audio), distance
// circles of the selected emitter in the scene view, the Sound Graph window (sounds made from nodes), and the tools for AI
// assistants (audio_event, audio_sound_graph, audio_render, ...).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <thread>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "AudioBake.h"
#include "me/audio/Bake.h"
#include "me/audio/Loudness.h"
#include "me/audio/OfflineRender.h"
#include "me/audio/Plugin.h"
#include "AudioDesigner.h"
#include "AudioMixerWindow.h"
#include "AudioProfilerWindow.h"
#include "SoundGraphEditor.h"
#include "AudioUi.h"
#include "me/assets/Scene.h"
#include "me/audio/AcousticGround.h"
#include "me/audio/AcousticTiles.h"
#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/AudioSystem.h"
#include "me/audio/SoundBanks.h"
#include "me/audio/SoundFile.h"
#include "me/audio/SoundGraph.h"
#include "me/maps/MapCells.h"
#include "me/maps/Maps.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/core/VirtualFiles.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/LongWork.h"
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
        mixerWindow_.onRecover = [this] { context_->windowOpen("AudioMixer") = true; };
        designer_.openSoundGraph = [this](const fs::path& file) { openSoundGraph(file); };
        // events and sounds edited outside (or by the editor's own windows) are heard at the next play
        AudioEngine::instance().setHotReload(true);
        // The sound project of the game: Audio/ next to Assets/.
        if (ensureAudioProject(context.project().audioDir())) {
            logInfo("{}", tr("Created the project's Audio/ folder: sounds go into Audio/Sources, audio events into Audio/Events."));
            context.refreshAssets();
        }
    }

    void detach() override {
        if (bake_) {
            bake_->cancel = true;
            bake_->thread.join();
            bake_.reset();
        }
        setAudioEditorContext(nullptr);
        AudioEngine::instance().stopOwner(previewOwner(), true);
        designer_.silence();
        soundGraph_.stopPreview();
        mixerWindow_.close();
        AudioEngine::instance().setFocus(nullptr);
    }

    void update(float /*dt*/) override {
        AudioEngine& engine = AudioEngine::instance();
        // the editor in the background (an AI assistant working while the user does something else) is silent
        engine.setMuted(context_->audioMuted());
        // In play mode only the client in the Game view is heard, with the other people on its screen (C#: LocalPlayers);
        // previews always are.
        std::vector<Owner> heard;
        if (PlaySession* session = context_->playSession())
            if (ClientHost* client = context_->viewedClient())
                for (int i = 0; i < session->clientCount(); ++i)
                    if (&session->client(i) == client)
                        for (int k : session->screenClients(i)) heard.push_back(&session->client(k).world());
        engine.setFocus(std::move(heard));
        engine.setListener(previewOwner(), Listener{});
        if (preview_ && engine.playing(preview_) && previewIn3d_) engine.setPosition(preview_, previewPosition(), {0, 0, -1});
        if (!context_->windowOpen("AudioDesigner")) designer_.silence();
        if (!context_->windowOpen("SoundGraph")) soundGraph_.stopPreview();
        finishProbeBake();
        work_.running(bake_ != nullptr);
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
        return buildSoundBanks(build, error);
    }

    // The sound banks of the maps (me/audio/SoundBanks.h): Audio/Banks.json, and with more than one map, the sounds
    // only one map plays split off into its package (Content/Packs.json, read when the content is packed).
    bool buildSoundBanks(BuildContent& build, std::string* error) {
        if (!context_) return true;
        const fs::path audioOut = build.content / "Audio";
        std::error_code ec;
        if (!fs::is_directory(audioOut, ec)) return true;
        MapRegistry maps;
        maps.load(context_->project().settings, context_->assets(), context_->project().startupScene);
        if (maps.empty()) return true;
        // the built Audio/ folder by asset id: events as they were built (baked events play other sounds), files as
        // they were written (compressed sounds keep their id under a new name)
        std::unordered_map<AssetId, fs::path> built;
        for (auto it = fs::recursive_directory_iterator(audioOut, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file() || it->path().extension() != ".meta") continue;
            nlohmann::json j;
            if (!readJsonFile(it->path(), j) || !j.is_object()) continue;
            if (const AssetId id = AssetDatabase::idFromString(j.value("guid", std::string()))) built[id] = fs::path(it->path()).replace_extension();
        }
        std::unordered_map<AssetId, std::shared_ptr<const AudioEventDesc>> events;
        auto readEvent = [&](AssetId id) -> std::shared_ptr<const AudioEventDesc> {
            if (auto found = events.find(id); found != events.end()) return found->second;
            std::shared_ptr<AudioEventDesc> desc;
            if (auto file = built.find(id); file != built.end() && file->second.extension() == ".audioevent") {
                desc = std::make_shared<AudioEventDesc>();
                if (!readAudioEvent(file->second, *desc)) desc.reset();
            }
            events[id] = desc;
            return desc;
        };
        std::map<std::string, std::vector<AssetId>> refs;
        for (const MapDefinition& map : maps.maps()) {
            std::vector<AssetId>& ids = refs[map.name];
            for (AssetId id : mapAssetReferences(map, build.projectRoot, context_->assets(), {AssetType::AudioEvent, AssetType::Audio, AssetType::Unknown})) {
                const AssetInfo* info = context_->assets().find(id);
                // an event, a sound, or baked acoustics (AcousticProbes): what is in the built Audio/ folder
                if (!info || !built.count(id) || (info->type == AssetType::Unknown && info->path.extension() != ".acoustics")) continue;
                ids.push_back(id);
            }
        }
        std::map<std::string, std::vector<AssetId>> exclusive;
        const SoundBanks banks = computeSoundBanks(refs, readEvent, &exclusive);
        nlohmann::json packs = nlohmann::json::array();
        SoundBanks written = banks;
        for (SoundBank& bank : written.banks) {
            if (maps.maps().size() < 2) bank.pack.clear();  // one map: Audio.mepak is its package
            if (bank.pack.empty()) continue;
            nlohmann::json files = nlohmann::json::array();
            for (AssetId id : exclusive[bank.name]) {
                const fs::path file = built[id];
                std::string relative = pathToUtf8(file.lexically_relative(audioOut));  // UTF-8, '/' separators
                std::replace(relative.begin(), relative.end(), '\\', '/');
                files.push_back(relative);
                files.push_back(relative + ".meta");
            }
            packs.push_back({{"file", bank.pack}, {"mount", "Content/Audio"}, {"files", std::move(files)}, {"map", bank.name}});
        }
        if (!writeJsonFile(audioOut / kSoundBanksFile, written.toJson(), error)) return false;
        ++build.files;
        if (!packs.empty()) {  // (other packages may have asked for packages too)
            const fs::path packsFile = build.content / "Packs.json";
            nlohmann::json j;
            if (!readJsonFile(packsFile, j) || !j.is_object()) j = nlohmann::json::object();
            if (!j.contains("packs") || !j["packs"].is_array()) j["packs"] = nlohmann::json::array();
            for (auto& p : packs) j["packs"].push_back(std::move(p));
            if (!writeJsonFile(packsFile, j, error)) return false;
        }
        if (build.log)
            for (const SoundBank& bank : written.banks)
                build.log(std::format("build:   audio: bank {}: {} events, {} sounds{}", bank.name, bank.events.size(), bank.sounds.size(),
                                      bank.pack.empty() ? std::string() : std::format(" ({} files only it plays -> {})", exclusive[bank.name].size(), bank.pack)));
        return true;
    }

    void onEvent(EditorEvent event) override {
        if (event != EditorEvent::FilesChanged) return;
        AudioEngine::instance().reloadProject();
        shareSoundPaths(context_->assets());  // what sample nodes of sound graphs and the sampler read, off the main thread
        soundGraph_.filesChanged();
        designer_.reloadIfChanged(*context_, designer_.file());
        designer_.filesChanged();
        mixerWindow_.filesChanged(*context_);
        settingsLoaded_ = false;
    }

    // ---- files
    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Audio Event"))) createEvent(folder, {});
        if (ImGui::MenuItem(tr("Sound Graph"))) createSoundGraph(folder);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A sound made from nodes: oscillators, noise, envelopes, filters. It is used like any sound file."));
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
        if (asset.path.extension() == ".soundgraph") {  // a generated sound: the graph that makes it
            openSoundGraph(asset.path);
            return true;
        }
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
        if (c.name == kAcousticProbesName) {
            if (f.name == "flags") {
                out.kind = FieldWidget::Kind::Hidden;  // drawComponentExtras: checkboxes
            } else if (f.name == "size") {
                out.tooltip = TR_NOOP("The volume in meters (times the Transform's scale): the rooms and corridors where the listener can be.");
            } else if (f.name == "spacing") {
                out.tooltip = TR_NOOP("Meters between probes: smaller is finer, takes longer to bake and makes a larger file.");
            } else if (f.name == "height") {
                out.tooltip = TR_NOOP("How far above the floor the probes are: where the listener's ears are.");
            } else if (f.name == "pathRange") {
                out.tooltip = TR_NOOP("Pathing: the longest path between two probes that is baked (meters).");
            } else if (f.name == "data") {
                out.tooltip = TR_NOOP("The baked file (Audio/Acoustics). Bake writes it.");
            } else if (f.name == "tileSize") {
                out.tooltip = TR_NOOP("A larger volume is baked in tiles of at most this many meters, which load around the listener: faster to bake, less memory. 0 = in one piece.");
            } else if (f.name == "tileOverlap") {
                out.tooltip = TR_NOOP("How far a tile reaches into its neighbours (meters): sounds that far beyond its border are still heard around corners.");
            } else if (f.name == "loadDistance") {
                out.tooltip = TR_NOOP("Tiles nearer to the listener than this are in memory (meters): farther for fast vehicles. 0 = always all of them.");
            }
            return true;
        }
        if (c.name == kAcousticProbeName) {
            if (f.name == "radius")
                out.tooltip = TR_NOOP("The probe is used where the listener (for paths also the sound) is nearer than this (meters). For paths put one in every room and one in every door.");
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
        if (c.name == kAcousticProbesName) return drawProbesComponent(world, e);
        if (c.name == kAcousticProbeName) return drawProbeByHand(world, e);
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
        flag(TR_NOOP("Bake reflections"), kAudioEmitterBakeReflections,
             TR_NOOP("The entity never moves: Acoustic Probes around it are baked with the echoes of its sounds, so none are traced while the game runs. For events with Own reflections; bake the probes again after moving it."));
        if ((em->flags & kAudioEmitterBakeReflections) && em->event)
            if (const auto desc = AudioEngine::instance().event(em->event); desc && !(desc->reflections > 0.0f)) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The event has no Own reflections (its 3D settings): nothing would be heard of the bake."));
                ImGui::PopTextWrapPos();
            }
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
        out.push_back({"SoundGraph", tr("Audio"), tr("Sound Graph")});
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
            if (ImGui::MenuItem(tr("Acoustic Geometry from Models"))) acousticGeometryFromModels();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Gives the selected models (none selected: every model of the scene) an Acoustic Geometry of their mesh, "
                                           "with a material guessed from their names. Models that have one keep it."));
            if (ImGui::MenuItem(tr("Acoustic Probes"))) createEntityWith(TR_NOOP("Acoustic Probes"), kAcousticProbesName);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("A volume of baked reverb and pathing: place it over the level, then Bake in the inspector."));
            if (ImGui::MenuItem(tr("Acoustic Probe"))) createEntityWith(TR_NOOP("Acoustic Probe"), kAcousticProbeName);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("A probe placed by hand, baked with the Acoustic Probes volume it is inside of: in a window, on a balcony, one for a small room."));
            ImGui::EndMenu();
        }
    }

    void drawWindows() override {
        if (bool& open = context_->windowOpen("AudioDesigner"); open) {
            designer_.drawWindow(*context_, open, focusDesigner_);
            focusDesigner_ = false;
        }
        if (bool& open = context_->windowOpen("SoundGraph"); open) {
            soundGraph_.drawWindow(*context_, open, focusSoundGraph_);
            focusSoundGraph_ = false;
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
        drawProbeVolume(view, reg.idOf(kAcousticProbesName), transformId);
        drawProbeSphere(view, reg.idOf(kAcousticProbeName), transformId);
        if (emitterId == kInvalidComponent) return;
        const auto* em = static_cast<const AudioEmitter*>(view.world->get(emitterId, view.selected));
        const auto* t = static_cast<const Transform*>(view.world->get(transformId, view.selected));
        if (!em || !t || !em->event) return;
        const auto desc = AudioEngine::instance().event(em->event);
        if (!desc || !desc->spatial) return;
        auto circle = [&](float radius, ImU32 color) { drawCircle(view, t->position, {1, 0, 0}, {0, 0, 1}, radius, color); };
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
        drawBox(view, acousticBoxOf(*g, *t), ui::color(ui::Role::Accent, 0.85f));
    }

    static void drawCircle(const SceneOverlay& view, Vec3 center, Vec3 x, Vec3 y, float radius, ImU32 color) {
        constexpr int kSegments = 48;
        const auto at = [&](int i) {
            const float a = 6.2831853f * static_cast<float>(i) / kSegments;
            return center + x * (std::cos(a) * radius) + y * (std::sin(a) * radius);
        };
        for (int i = 0; i < kSegments; ++i) view.line(at(i), at(i + 1), color, 1.5f);
    }
    static void drawDot(const SceneOverlay& view, Vec3 at, float size, ImU32 color) {
        if (ImVec2 p; view.project(at, p)) view.draw->AddCircleFilled(p, size * ImGui::GetFontSize() / 16.0f, color, 12);
    }

    // The selected probe placed by hand: the sphere it is used in.
    void drawProbeSphere(const SceneOverlay& view, ComponentId probeId, ComponentId transformId) {
        if (probeId == kInvalidComponent) return;
        const auto* p = static_cast<const AcousticProbe*>(view.world->get(probeId, view.selected));
        const auto* t = static_cast<const Transform*>(view.world->get(transformId, view.selected));
        if (!p || !t) return;
        const ImU32 color = ui::color(ui::Role::Loop, 0.85f);
        drawDot(view, t->position, 5.0f, color);
        drawCircle(view, t->position, {1, 0, 0}, {0, 0, 1}, p->radius, color);
        drawCircle(view, t->position, {1, 0, 0}, {0, 1, 0}, p->radius, ui::color(ui::Role::Loop, 0.4f));
        drawCircle(view, t->position, {0, 1, 0}, {0, 0, 1}, p->radius, ui::color(ui::Role::Loop, 0.4f));
    }

    // What a baked file has in it (read once; a bake forgets it).
    const AcousticProbeDetails& bakedDetails(AssetId data) {
        const auto [it, fresh] = bakedDetails_.try_emplace(data);
        const AssetInfo* info = fresh ? context_->assets().find(data) : nullptr;
        const std::unique_ptr<vfs::File> file = info ? vfs::open(info->path) : nullptr;
        AcousticProbeFile table;
        if (file && readAcousticProbeFile(*file, table))
            for (const AcousticTile& tile : table.tiles) {
                AcousticProbeDetails d;
                if (!readAcousticProbeDetails(*file, tile.offset, tile.size, d)) continue;
                it->second.probes.insert(it->second.probes.end(), d.probes.begin(), d.probes.end());
                it->second.sounds.insert(it->second.sounds.end(), d.sounds.begin(), d.sounds.end());
            }
        return it->second;
    }

    // The selected AcousticProbes volume, its probes and the sounds with reflections in them once baked, and the probes
    // placed by hand that its next bake takes.
    void drawProbeVolume(const SceneOverlay& view, ComponentId probesId, ComponentId transformId) {
        if (probesId == kInvalidComponent) return;
        const auto* p = static_cast<const AcousticProbes*>(view.world->get(probesId, view.selected));
        const auto* t = static_cast<const Transform*>(view.world->get(transformId, view.selected));
        if (!p || !t) return;
        const AcousticProbeVolume v = acousticProbeVolumeOf(*p, *t);
        AcousticBox box;
        box.center = v.center;
        for (int i = 0; i < 3; ++i) box.axes[i] = v.axes[i];
        const std::vector<AcousticProbeVolume> tiles = splitAcousticVolume(v, p->tileSize, 0.0f);
        if (tiles.size() > 1 && tiles.size() <= 4096)  // (more would only be a solid color)
            for (const AcousticProbeVolume& tile : tiles) {
                AcousticBox part;
                part.center = tile.center;
                for (int i = 0; i < 3; ++i) part.axes[i] = tile.axes[i];
                drawBox(view, part, ui::color(ui::Role::Loop, 0.25f));
            }
        drawBox(view, box, ui::color(ui::Role::Loop, 0.85f));
        if (p->data) {
            const AcousticProbeDetails& baked = bakedDetails(p->data);
            if (baked.probes.size() <= 20000)  // (more would only be a solid color)
                for (const AcousticProbePoint& probe : baked.probes) drawDot(view, probe.position, 2.5f, ui::color(ui::Role::Loop, 0.7f));
            for (const AcousticProbeDetails::Sound& s : baked.sounds) drawDot(view, s.position, 5.0f, ui::color(ui::Role::Accent, 0.9f));
        }
        std::vector<AcousticProbePoint> byHand;
        collectAcousticProbePoints(*view.world, transformsOf(*view.world), byHand);
        for (const AcousticProbePoint& probe : byHand)
            if (insideVolume(v, probe.position)) drawCircle(view, probe.position, {1, 0, 0}, {0, 0, 1}, probe.radius, ui::color(ui::Role::Loop, 0.5f));
    }

    void drawBox(const SceneOverlay& view, const AcousticBox& box, ImU32 color) {
        Vec3 corner[8];
        for (int c = 0; c < 8; ++c) {
            Vec3 p = box.center;
            for (int a = 0; a < 3; ++a) p = p + box.axes[a] * (((c >> a) & 1) ? 1.0f : -1.0f);
            corner[c] = p;
        }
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
        changed |= ui::sliderInt(tr("Max voices"), &settings_.maxVoices, 16, 512, "%d", 1);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Sounds mixed at once. When more want to play, the least audible ones become virtual: their time goes on, nothing is mixed, and they come back when there is room."));
        changed |= ui::sliderInt(tr("Max 3D voices through the spatializer"), &settings_.maxSpatialVoices, 0, 128, "%d", 0);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many 3D events get HRTF and occlusion (Steam Audio); the others are panned."));
        changed |= ui::sliderFloat(tr("Virtual below (dB)"), &settings_.virtualBelowDb, -90.0f, -30.0f, "%.0f", -120.0f, -20.0f);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A sound heard quieter than this is not mixed."));
        changed |= ui::sliderInt(tr("Decoded sounds (MB)"), &settings_.cacheMb, 32, 1024, "%d", 8);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Memory for decoded sounds; beyond it the ones played longest ago are dropped."));
        if (ImGui::BeginCombo(tr("Output device"), settings_.device.empty() ? tr("Default device") : settings_.device.c_str())) {
            if (ImGui::Selectable(tr("Default device"), settings_.device.empty())) settings_.device.clear(), changed = true;
            for (const std::string& name : AudioEngine::instance().devices())
                if (ImGui::Selectable(name.c_str(), name == settings_.device)) settings_.device = name, changed = true;
            ImGui::EndCombo();
        }
        changed |= ui::sliderInt(tr("Web builds: sound mixed ahead (ms, at most)"), &settings_.webMaxAheadMs, 50, 1000, "%d", 0);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("A browser plays what the game mixed ahead: a little more than one frame. A frame longer than this breaks the sound off; more also delays the sounds of a game that slow."));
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
                "occlusion, reverb, reflections (level of the sound's own echoes, 0 = off), maxInstances, stealing (oldest | none), cooldown, fadeIn / fadeOut (s), bake (auto | always | never: "
                "what a game build renders into one sound). Timeline: parameters [{name, min, max, default, seekSpeed, kind: "
                "continuous | discrete | labeled, labels}]; tracks [{id ('t1'), name, volumeDb, mute, clips: [{id, name, start, length "
                "(0 = the sound's), offset (s into the sound), reverse, sounds: [{source: path or id, weight}], playlist, loop, volumeDb, "
                "volumeRandomDb, pitchSemitones, pitchRandomSemitones, fadeIn, fadeOut, fadeInCurve / fadeOutCurve (linear | equalPower | "
                "exponential | sCurve), probability, stretch, sourceTempo, pattern (a note clip, played by the track's instrument; clips of "
                "notes and of sounds may share a track), chain (effects of this clip alone), condition: {parameter, min, max}}], "
                "chain: [{id, plugin (see audio_plugins), params: {id: value}, bypass, sidechain}], instrument: {id 'inst', plugin "
                "'me.synth' | 'me.sampler' | ..., params, state} (an instrument track), sends: [{bus, levelDb}], layer: {parameter, min, max "
                "| label, fade}, automation: [{target: volume | pitch, parameter, points: [[x, y], ...] (straight lines; "
                "a key may be {t, v, interp: constant | linear | cubic, tangent, in, out} instead)}]}]; chain (the event's effects); "
                "a chain runs its elements one after another; as a graph every element has in: ['in' | element id | {from, gainDb}, ...] and "
                "an element {id: 'out', plugin: 'me.out', in: [...]} is what comes out (parallel paths, a wet/dry mix); "
                "modulations [{target ('t1.volume', 't1.eq.frequency', 'c1.filter.cutoff', 'comp.threshold', 'event.pitch'), source: parameter | time | lfo | "
                "envelope | random | follower, parameter, points, shape (linear | smooth | step, for plain points), depth, rate, sync, ...}]; tempo, meterBeats, meterNote, markers "
                "[{name, time, tempo, meterBeats}], sections [{name, start, end, loop}], transitions [{from, to, quantize: now | beat | "
                "bar | sectionEnd | marker, kind: cut | crossfade | ring, fade, parameter, min, max, label}], patterns [{id, name, "
                "length (beats), notes: [[key, start, length, velocity], ...]}]; loopRegion {start, end} (null = none). Game code: "
                "AudioInstance.SetParameter, TransitionTo, Audio.PlayStinger. Returns the event with its asset id and which tracks a "
                "build bakes (and why the others stay live). Listen to the result with audio_render. No sound file for it? Make one with "
                "audio_sound_graph.",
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
            .name = "audio_sound_graph",
            .title = "Make a sound",
            .description =
                "Makes a sound without any sound file: a .soundgraph under Audio/Sources, a graph of nodes (oscillators, noise, strings, struck "
                "bodies, envelopes, filters, formulas) that audio events play as they play a .wav, and that instrument tracks play on "
                "keys (plugin 'me.soundgraph', state {graph: '<asset id>'}). Start from a preset near what you want, listen to the "
                "numbers it returns, change nodes, listen again. graph: top-level keys replace the file's: length (s; 0 = until "
                "silent), channels, seed (another = another take), hold (s until envelopes release), loop + loopFade (seamless), "
                "normalize, peakDb, rootKey, macros [{name, min, max, value}], nodes [{id, type, params: {id: value}, in: {input or "
                "param id: node id | [{from, gain}]}, formula, effect, macro, sound (asset id or path), points: [[s, value]] (or keys as in audio_event)}]; the "
                "node of type 'output' is what is heard. set changes single values: {'osc1.freq': 220, 'length': 0.4}. Without "
                "graph, set and preset it only reads. Returns the graph, its problems by node, and the measured sound (see "
                "audio_analyze). Node types and presets: audio_sound_nodes.",
            .input = ToolSchema()
                         .string("path", "The .soundgraph, e.g. 'Audio/Sources/Laser.soundgraph' (created if missing)", true)
                         .string("preset", "Start from this ready-made graph (its name in audio_sound_nodes); replaces the file's")
                         .object("graph", "Keys of the graph to replace (see the description)")
                         .object("set", "Single values: '<node id>.<param>', or a key of the graph")
                         .string("file", "Also write the sound: a .wav inside the project, e.g. 'Exports/laser.wav'")
                         .boolean("preview", "Play it once in the editor"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runSoundGraphTool(args); },
        });
        tools.add({
            .name = "audio_sound_nodes",
            .title = "Nodes of sound graphs",
            .description = "What a .soundgraph can be made of: the node types with their inputs, parameters (ranges, units, choices) and what "
                           "they do, what formulas know, and the ready-made graphs by category. type: only that node; preset: that "
                           "ready-made graph as JSON (a good way to see how a sound is built).",
            .input = ToolSchema().string("type", "One node type, e.g. 'osc'").string("preset", "One ready-made graph, e.g. 'Laser'"),
            .readOnly = true,
            .handler = [](const ToolArgs& args, ToolCall&) { return runSoundNodesTool(args); },
        });
        tools.add({
            .name = "audio_analyze",
            .title = "Measure a sound",
            .description = "What a sound file or a .soundgraph sounds like in numbers: seconds, peakDb, rmsDb, loudnessLufs, attackSeconds (to its "
                           "loudest moment), decay20dBSeconds (until 20 dB quieter), brightnessHz (the middle of its spectrum), pitchHz (0 = "
                           "noise), noisiness (0 a tone .. 1 noise), stereoWidth, loopSeam (the step where a loop comes round), level and "
                           "brightness over time (16 equal parts), the levels of the octaves. "
                           "Measure a sound you like and one you make, and bring the numbers together.",
            .input = ToolSchema().string("path", "A sound of the project (wav, ogg, flac, mp3, soundgraph)", true),
            .readOnly = true,
            .handler = [this](const ToolArgs& args, ToolCall&) { return runAnalyzeTool(args); },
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

    void openSoundGraph(const fs::path& file) {
        context_->windowOpen("SoundGraph") = true;
        focusSoundGraph_ = true;
        soundGraph_.open(*context_, file);
    }

    void createSoundGraph(const fs::path& folder) {
        const fs::path file = uniqueFile(isUnder(folder, context_->project().audioDir()) ? folder : context_->project().audioDir() / "Sources", "New Sound", ".soundgraph");
        std::string error;
        if (!writeSoundGraph(file, SoundGraphDesc::starter(), &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        openSoundGraph(file);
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
            int type = s.value("reverbType", std::string("parametric")) == "convolution" ? 1 : 0;
            const char* types[] = {TR_NOOP("Parametric (a decay per band)"), TR_NOOP("Convolution (ambisonic)")};
            if (audioui::combo(tr("Reverb type"), type, types, 2)) s["reverbType"] = type ? "convolution" : "parametric", changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Parametric: cheap, the room's character. Convolution: the simulated response itself, with its echoes "
                                           "and the directions they come from, decoded for where the listener looks (more CPU and memory)."));
            if (type == 1) {
                int order = s.value("ambisonicOrder", 1);
                if (ui::sliderInt(tr("Ambisonic order"), &order, 1, 3, "%d", 1, 3)) s["ambisonicOrder"] = order, changed = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How sharp the directions of the reverb are: 1 is enough for most rooms, 3 costs 4 times as much."));
            }
        }
        bool own = s.value("reflections", true);
        if (ImGui::Checkbox(tr("Reflections per sound"), &own)) s["reflections"] = own, changed = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Events with Own reflections (their 3D settings) get the echoes of the place they are in, instead of the reverb of the listener's room."));
        if (own) {
            ImGui::PushID("reflections");
            ImGui::Indent();
            int sounds = s.value("reflectionsMaxSounds", 8);
            if (ui::sliderInt(tr("Sounds at once"), &sounds, 1, 32, "%d", 0, 100000)) s["reflectionsMaxSounds"] = sounds, changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The loudest ones that ask for it; the others play in the room's reverb. Each costs CPU and memory."));
            float level = s.value("reflectionsGain", 1.0f);
            if (ui::sliderFloat(tr("Reflections level"), &level, 0.0f, 2.0f, "%.2f", 0.0f, 1000.0f)) s["reflectionsGain"] = level, changed = true;
            int rays = s.value("reflectionsRays", 2048);
            if (ui::sliderInt(tr("Rays"), &rays, 256, 8192, "%d", 1, 1 << 24)) s["reflectionsRays"] = rays, changed = true;
            int bounces = s.value("reflectionsBounces", 8);
            if (ui::sliderInt(tr("Bounces"), &bounces, 1, 32, "%d", 1, 100000)) s["reflectionsBounces"] = bounces, changed = true;
            float duration = s.value("reflectionsDuration", 1.0f);
            if (ui::sliderFloat(tr("Longest echo (s)"), &duration, 0.2f, 4.0f, "%.1f", 0.05f, 600.0f)) s["reflectionsDuration"] = duration, changed = true;
            int order = s.value("reflectionsOrder", 1);
            if (ui::sliderInt(tr("Ambisonic order"), &order, 1, 3, "%d", 1, 3)) s["reflectionsOrder"] = order, changed = true;
            float interval = s.value("reflectionsInterval", 0.1f);
            if (ui::sliderFloat(tr("Traced again after (s)"), &interval, 0.02f, 0.5f, "%.2f", 0.0f, 600.0f)) s["reflectionsInterval"] = interval, changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How often the echoes follow sounds that move. A sound that starts is traced at once."));
            int threads = s.value("reflectionsThreads", 2);
            if (ui::sliderInt(tr("Threads"), &threads, 1, 16, "%d", 1, 1024)) s["reflectionsThreads"] = threads, changed = true;
            ImGui::Unindent();
            ImGui::PopID();
        }
        bool pathing = s.value("pathing", true);
        if (ImGui::Checkbox(tr("Pathing from baked probes"), &pathing)) s["pathing"] = pathing, changed = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Where Acoustic Probes were baked with pathing, sounds behind walls reach the listener around corners and through doors."));
        if (pathing) {
            float gain = s.value("pathingGain", 1.0f);
            if (ui::sliderFloat(tr("Pathing level"), &gain, 0.0f, 2.0f, "%.2f", 0.0f, 4.0f)) s["pathingGain"] = gain, changed = true;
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

    // ---- baked acoustics (AcousticProbes)
    static std::function<bool(EntityId, Transform&)> transformsOf(const World& world) {
        return [&world, id = world.registry().idOf(kTransformName)](EntityId e, Transform& out) {
            const auto* t = static_cast<const Transform*>(world.get(id, e));
            if (t) out = *t;
            return t != nullptr;
        };
    }

    // A probe placed by hand: whether a volume bakes it.
    bool drawProbeByHand(World& world, EntityId e) {
        const ComponentRegistry& reg = world.registry();
        const ComponentId volumesId = reg.idOf(kAcousticProbesName), transformId = reg.idOf(kTransformName);
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        if (!t) return false;
        int volumes = 0;
        for (EntityId v : world.entitiesWith(volumesId)) {
            const auto* p = static_cast<const AcousticProbes*>(world.get(volumesId, v));
            const auto* vt = static_cast<const Transform*>(world.get(transformId, v));
            if (p && vt && insideVolume(acousticProbeVolumeOf(*p, *vt), t->position)) ++volumes;
        }
        ImGui::PushTextWrapPos(0.0f);
        if (volumes > 0) ImGui::TextDisabled("%s", tr("Baked with the Acoustic Probes volume around it (Bake in the volume's inspector)."));
        else ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Not inside an Acoustic Probes volume: nothing bakes it."));
        ImGui::PopTextWrapPos();
        return false;
    }

    struct ProbeBake {
        EntityId entity = kInvalidEntity;
        fs::path file;
        std::thread thread;
        std::atomic<float> progress{0.0f};
        std::atomic<bool> cancel{false}, done{false};
        bool ok = false;
        std::string error, summary;
    };

    static bool alongNavigation(const AcousticProbes& p) { return (p.flags & (kAcousticProbesNavigation | kAcousticProbesByHand)) == kAcousticProbesNavigation; }

    // Whether there is ground to walk on, for the inspector: asked twice a second, not every frame (it looks at files).
    // (The ground itself is not kept: it belongs to a package that may be switched off.)
    struct GroundState {
        bool known = false, baked = false, outOfDate = false;
    };
    const GroundState& groundState() {
        if (const double now = ImGui::GetTime(); now >= nextGroundCheck_) {
            nextGroundCheck_ = now + 0.5;
            const WalkableGrounds ground = walkableGroundSource() ? walkableGroundSource()() : WalkableGrounds{};
            ground_ = {static_cast<bool>(walkableGroundSource()), !ground.grounds.empty(), ground.outOfDate};
        }
        return ground_;
    }

    bool drawProbesComponent(World& world, EntityId e) {
        auto* p = static_cast<AcousticProbes*>(world.get(world.registry().idOf(kAcousticProbesName), e));
        if (!p) return false;
        bool changed = false;
        auto flag = [&](const char* label, uint32_t bit, const char* tooltip) {
            bool on = (p->flags & bit) != 0;
            if (ImGui::Checkbox(tr(label), &on)) {
                p->flags = on ? p->flags | bit : p->flags & ~bit;
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(tooltip));
        };
        flag(TR_NOOP("Bake reverb"), kAcousticProbesReverb, TR_NOOP("The room's reverb at every probe: no ray tracing while the game runs."));
        flag(TR_NOOP("Bake pathing"), kAcousticProbesPathing, TR_NOOP("Paths between the probes: sounds behind walls are heard around corners and through doors."));
        {
            constexpr uint32_t kWhere = kAcousticProbesByHand | kAcousticProbesNavigation;
            const char* const where[] = {TR_NOOP("On every floor"), TR_NOOP("Along the navigation mesh"), TR_NOOP("Only placed by hand")};
            int chosen = p->flags & kAcousticProbesByHand ? 2 : p->flags & kAcousticProbesNavigation ? 1 : 0;
            if (audioui::combo(tr("Probes"), chosen, where, 3)) {
                p->flags = (p->flags & ~kWhere) | (chosen == 2 ? kAcousticProbesByHand : chosen == 1 ? kAcousticProbesNavigation : 0u);
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Where the bake places probes. Along the navigation mesh: only where characters can walk, and through every door. "
                                           "Acoustic Probe entities inside the volume are baked in any case."));
        }
        // what the next bake takes from the scene
        int sounds = 0;
        if (const auto* t = static_cast<const Transform*>(world.get(world.registry().idOf(kTransformName), e))) {
            AcousticBakeInput input;
            input.volume = acousticProbeVolumeOf(*p, *t);
            input.floorProbes = !(p->flags & kAcousticProbesByHand);
            collectAcousticProbePoints(world, transformsOf(world), input.probes);
            collectBakedSounds(world, transformsOf(world), [](AssetId id) { return AudioEngine::instance().event(id); }, input);
            const auto byHand = std::count_if(input.probes.begin(), input.probes.end(),
                                              [&](const AcousticProbePoint& probe) { return insideVolume(input.volume, probe.position); });
            sounds = static_cast<int>(std::count_if(input.sounds.begin(), input.sounds.end(), [&](const AcousticSoundPoint& s) {
                return distanceToVolume(input.volume, s.position) <= s.radius;
            }));
            ImGui::PushTextWrapPos(0.0f);
            if (byHand > 0) ImGui::TextDisabled("%s", trf("Probes placed by hand in the volume: {}", byHand).c_str());
            else if (!input.floorProbes) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("No probe placed by hand is in the volume (Entity > Audio > Acoustic Probe)."));
            if (alongNavigation(*p)) {
                const GroundState& ground = groundState();
                const char* warning = !ground.known      ? TR_NOOP("The Navigation package is off: there is no navigation mesh.")
                                      : !ground.baked    ? TR_NOOP("The scene has no navigation mesh: bake it first (Window > Tools > Navigation).")
                                      : ground.outOfDate ? TR_NOOP("The navigation mesh is out of date: bake it first (Window > Tools > Navigation).")
                                                         : nullptr;
                if (warning) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr(warning));
            }
            if (sounds > 0) ImGui::TextDisabled("%s", trf("Emitters whose reflections are baked: {}", sounds).c_str());
            ImGui::PopTextWrapPos();
        }
        // what is baked
        if (const AssetInfo* info = p->data ? context_->assets().find(p->data) : nullptr) {
            const std::unique_ptr<vfs::File> file = vfs::open(info->path);
            AcousticProbeFile bakedFile;
            if (file && readAcousticProbeFile(*file, bakedFile)) {
                const AcousticProbeInfo& baked = bakedFile.info;
                if (!baked.reverb && !baked.pathing) ImGui::TextDisabled("%s", trf("Baked: {} probes, {} KB", baked.probes, file->size() / 1024).c_str());
                else ImGui::TextDisabled("%s", trf("Baked: {} probes, {}, {} KB", baked.probes,
                                              baked.reverb && baked.pathing ? tr("reverb + pathing") : baked.reverb ? tr("reverb") : tr("pathing"),
                                              file->size() / 1024).c_str());
                if (baked.sounds > 0) ImGui::TextDisabled("%s", trf("Sounds with baked reflections: {}", baked.sounds).c_str());
                if (bakedFile.tiles.size() > 1) ImGui::TextDisabled("%s", trf("In {} tiles, loaded around the listener", bakedFile.tiles.size()).c_str());
            } else
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The baked file cannot be read: bake again."));
        } else {
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Not baked yet."));
        }
        if (bake_ && bake_->entity == e && !bake_->done) {
            ImGui::ProgressBar(bake_->progress.load(), ImVec2(-1, 0), tr("Baking..."));
            if (ui::button(tr("Cancel"), ui::Icon::Close)) bake_->cancel = true;
        } else {
            ImGui::BeginDisabled(bake_ != nullptr || (!(p->flags & (kAcousticProbesReverb | kAcousticProbesPathing)) && sounds == 0));
            if (ui::button(tr("Bake"))) startProbeBake(world, e, *p);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", tr("Bakes the probes from the Acoustic Geometry of the scene (on a worker thread). Bake again after the level changed."));
        }
        if (!probeBakeMessage_.empty() && probeBakeEntity_ == e) ImGui::TextWrapped("%s", probeBakeMessage_.c_str());
        return changed;
    }

    // A streaming map open in part: what a bake needs of its other cells (geometry, probes placed by hand, emitters), from
    // their files, so that a volume over the whole map is baked with all of it. Null: the whole scene is open.
    std::unique_ptr<World> unloadedCells() {
        const CellRegion* region = context_->sceneRegion();
        const fs::path folder = context_->sceneFile();
        CellIndex index;
        if (!region || !index.read(folder)) return nullptr;
        auto cells = std::make_unique<World>(context_->registry());
        std::vector<std::string> ignored;
        for (const CellIndex::Entry& entry : index.cells) {
            if (region->contains(entry.cell)) continue;
            const nlohmann::json cell = loadCell(folder, entry.cell);
            if (auto it = cell.find("entities"); it != cell.end() && it->is_array())
                for (const nlohmann::json& entity : *it)
                    if (entity.is_object() && entity.contains("components") &&
                        (entity["components"].contains(kAcousticGeometryName) || entity["components"].contains(kAcousticProbeName) ||
                         entity["components"].contains(kAudioEmitterName)))
                        scene::loadEntity(*cells, entity, &ignored, false);
        }
        return cells;
    }

    void startProbeBake(World& world, EntityId e, const AcousticProbes& p) {
        const ComponentId transformId = world.registry().idOf(kTransformName);
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        if (!t) return;
        AcousticBakeInput input;
        input.volume = acousticProbeVolumeOf(p, *t);
        input.floorProbes = !(p.flags & kAcousticProbesByHand);
        int missing = collectAcousticGeometry(world, context_->assets(), transformsOf(world), input.boxes, input.meshes);
        collectAcousticProbePoints(world, transformsOf(world), input.probes);
        const std::unique_ptr<World> cells = unloadedCells();
        if (cells) {
            const size_t before = input.meshes.size();
            missing += collectAcousticGeometry(*cells, context_->assets(), transformsOf(*cells), input.boxes, input.meshes);
            // (their entity ids are of another world: apart from those of the open scene)
            for (size_t i = before; i < input.meshes.size(); ++i) input.meshes[i].id |= uint64_t{1} << 63;
            collectAcousticProbePoints(*cells, transformsOf(*cells), input.probes);
        }
        if (missing > 0) logWarn("{}", trf("Acoustic probes: {} acoustic meshes could not be read (import their models first)", missing));
        // (once every probe is known: how far a sound is baked depends on them)
        const auto eventOf = [](AssetId id) { return AudioEngine::instance().event(id); };
        collectBakedSounds(world, transformsOf(world), eventOf, input);
        if (cells) collectBakedSounds(*cells, transformsOf(*cells), eventOf, input);
        input.settings.reverb = (p.flags & kAcousticProbesReverb) != 0;
        input.settings.pathing = (p.flags & kAcousticProbesPathing) != 0;
        input.settings.pathRange = p.pathRange;
        input.settings.visibilityRange = std::min(p.pathRange, 50.0f);
        {  // the reverb as long and of the order the project's settings ask for
            nlohmann::json j;
            AudioProjectSettings settings;
            if (readJsonFile(context_->project().audioDir() / "audio.project.json", j)) settings = AudioProjectSettings::fromJson(j);
            if (settings.spatializer.is_object()) {
                input.settings.duration = std::clamp(settings.spatializer.value("reverbDuration", 2.0f), 0.1f, 4.0f);
                if (settings.spatializer.value("reverbType", std::string()) == "convolution")
                    input.settings.order = std::clamp(settings.spatializer.value("ambisonicOrder", 1), 1, 3);
                input.settings.soundDuration = std::max(0.05f, settings.spatializer.value("reflectionsDuration", input.settings.soundDuration));
                input.settings.soundOrder = std::clamp(settings.spatializer.value("reflectionsOrder", input.settings.soundOrder), 1, 3);
            }
        }
        std::vector<std::shared_ptr<const WalkableGround>> grounds;
        if (alongNavigation(p)) {
            if (walkableGroundSource()) grounds = walkableGroundSource()().grounds;
            if (grounds.empty()) {
                probeBakeEntity_ = e;
                probeBakeMessage_ = trf("Bake failed: {}", tr("the scene has no navigation mesh"));
                return;
            }
            input.floorProbes = false;  // (the bake adds them to those placed by hand)
        }
        auto bake = std::make_unique<ProbeBake>();
        bake->entity = e;
        // baked again: into the same file (the component keeps its asset); else a new one in Audio/Acoustics
        if (const AssetInfo* info = p.data ? context_->assets().find(p.data) : nullptr) {
            bake->file = info->path;
        } else {
            const fs::path scene = context_->sceneFile();
            bake->file = uniqueFile(context_->project().audioDir() / "Acoustics", scene.empty() ? std::string("Scene") : pathToUtf8(scene.stem()), ".acoustics");
        }
        ProbeBake* b = bake.get();
        b->thread = std::thread([b, input = std::move(input), grounds = std::move(grounds), tileSize = p.tileSize, overlap = p.tileOverlap]() mutable {
            AcousticBakeResult result;
            if (!grounds.empty()) {
                const std::vector<AcousticProbePoint> along = acousticProbesOnGround(grounds, input.volume, [b] { return b->cancel.load(); });
                input.probes.insert(input.probes.end(), along.begin(), along.end());
                if (along.empty() && !b->cancel) {
                    b->error = "there is no navigation mesh inside the volume";
                    b->done = true;
                    return;
                }
            }
            b->ok = bakeAcousticTiles(
                [](const AcousticBakeInput& in, AcousticBakeResult& out, const std::function<bool(float)>& progress, std::string* error) {
                    return AudioEngine::instance().bakeAcoustics(in, out, progress, error);
                },
                input, tileSize, overlap, result,
                [b](float at) {
                    b->progress = at;
                    return !b->cancel.load();
                },
                &b->error);
            if (b->ok) {
                std::error_code ec;
                fs::create_directories(b->file.parent_path(), ec);
                std::ofstream out(b->file, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(result.data.data()), static_cast<std::streamsize>(result.data.size()));
                if (!out) {
                    b->ok = false;
                    b->error = "cannot write " + pathToUtf8(b->file);
                }
                b->summary = result.summary;
            }
            b->done = true;
        });
        probeBakeMessage_.clear();
        bake_ = std::move(bake);
    }

    // Every frame: a finished bake's file goes to the component (one undo step) and to every world that hears it.
    void finishProbeBake() {
        if (!bake_ || !bake_->done) return;
        bake_->thread.join();
        std::unique_ptr<ProbeBake> b = std::move(bake_);
        probeBakeEntity_ = b->entity;
        if (!b->ok) {
            probeBakeMessage_ = trf("Bake failed: {}", b->error);
            logWarn("acoustic probes: {}", probeBakeMessage_);
            return;
        }
        context_->refreshAssets();
        const AssetId id = context_->assets().ensure(b->file);
        World& world = context_->editWorld();
        if (auto* p = static_cast<AcousticProbes*>(world.get(world.registry().idOf(kAcousticProbesName), b->entity)); p && id) {
            p->data = id;
            context_->markSceneChanged();
        }
        acousticProbesChanged();
        bakedDetails_.clear();
        probeBakeMessage_ = trf("Baked: {} ({})", b->summary, pathToUtf8(b->file.filename()));
        logInfo("acoustic probes: {}", probeBakeMessage_);
    }

    // Entity > Audio > Acoustic Geometry from Models: an AcousticGeometry of its mesh on every chosen model, of a
    // material guessed from the names of its model, material and entity.
    void acousticGeometryFromModels() {
        World& world = context_->editWorld();
        const ComponentRegistry& reg = world.registry();
        const ComponentId modelId = reg.idOf("MultiEngine.Model"), geometryId = reg.idOf(kAcousticGeometryName), nameId = reg.idOf(kNameName);
        if (modelId == kInvalidComponent || geometryId == kInvalidComponent) return;
        auto field = [&](const char* name) -> const FieldDesc* {
            for (const FieldDesc& f : reg.get(modelId).fields)
                if (f.name == name && f.size == 8) return &f;
            return nullptr;
        };
        const FieldDesc* meshField = field("mesh");
        const FieldDesc* materialField = field("material");
        std::vector<EntityId> entities = context_->selectedEntities();
        if (entities.empty()) entities = world.entitiesWith(modelId);
        int added = 0, kept = 0;
        for (EntityId e : entities) {
            const auto* model = static_cast<const uint8_t*>(world.get(modelId, e));
            if (!model) continue;
            if (world.get(geometryId, e)) {
                ++kept;
                continue;
            }
            std::string names;
            auto addName = [&](const FieldDesc* f) {
                if (!f) return;
                uint64_t id = 0;
                std::memcpy(&id, model + f->offset, 8);
                if (const AssetInfo* info = id ? context_->assets().find(id) : nullptr) names += " " + pathToUtf8(info->path.stem());
            };
            addName(meshField);
            addName(materialField);
            if (const auto* n = nameId != kInvalidComponent ? static_cast<const Name*>(world.get(nameId, e)) : nullptr)
                names += " " + std::string(n->text, strnlen(n->text, sizeof(n->text)));
            world.add(geometryId, e);
            if (auto* g = static_cast<AcousticGeometry*>(world.get(geometryId, e))) {
                g->shape = static_cast<uint32_t>(AcousticShape::Mesh);
                g->mesh = 0;  // the entity's Model
                g->material = acousticMaterialFromName(names);
            }
            ++added;
        }
        if (added > 0) context_->markSceneChanged();
        logInfo("{}", trf("Acoustic geometry: {} models got one, {} had one already", added, kept));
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

    // ---- audio_sound_graph, audio_sound_nodes, audio_analyze: sounds made from nodes
    ToolResult runSoundGraphTool(const ToolArgs& args) {
        const fs::path path = resolvePath(args.string("path"));
        if (path.extension() != kSoundGraphExtension) throw ToolError("path must end in .soundgraph.");
        if (!isUnder(path, context_->project().audioDir())) throw ToolError("Sound graphs live under Audio/ (Audio/Sources).");
        AssetDatabase& assets = context_->assets();
        SoundGraphDesc graph = SoundGraphDesc::starter();
        std::string error;
        std::error_code ec;
        const bool exists = fs::exists(path, ec);
        if (exists && !readSoundGraph(path, graph, &error)) throw ToolError(error);
        const bool edits = args.has("preset") || args.has("graph") || args.has("set");
        if (!exists && !edits) throw ToolError("There is no " + pathToUtf8(path.filename()) + ": give a preset or a graph to make it.");
        if (args.has("preset")) graph = SoundGraphDesc::fromJson(presetGraph(args.string("preset")));
        if (args.has("graph")) {
            const nlohmann::json changes = args.get("graph");
            if (!changes.is_object()) throw ToolError("graph must be an object.");
            nlohmann::json j = graph.toJson();
            for (auto it = changes.begin(); it != changes.end(); ++it) j[it.key()] = it.value();
            if (auto nodes = j.find("nodes"); nodes != j.end() && nodes->is_array())
                for (nlohmann::json& n : *nodes)  // a sound given as a path
                    if (n.is_object() && n.contains("sound") && n["sound"].is_string()) {
                        const std::string ref = n["sound"].get<std::string>();
                        const AssetId id = AssetDatabase::idFromString(ref);
                        const AssetInfo* info = id ? assets.find(id) : assets.findByPath(resolvePath(ref));
                        if (!info || info->type != AssetType::Audio) throw ToolError("'" + ref + "' is not a sound of the project.");
                        n["sound"] = AssetDatabase::idToString(info->id);
                    }
            graph = SoundGraphDesc::fromJson(j);
        }
        if (args.has("set")) {
            const nlohmann::json values = args.get("set");
            if (!values.is_object()) throw ToolError("set must be an object.");
            nlohmann::json j = graph.toJson();
            for (auto it = values.begin(); it != values.end(); ++it) {
                const size_t dot = it.key().find('.');
                if (dot == std::string::npos) {
                    j[it.key()] = it.value();
                    continue;
                }
                const std::string id = it.key().substr(0, dot), param = it.key().substr(dot + 1);
                const SoundNode* node = graph.find(id);
                if (!node) throw ToolError("No node '" + id + "' in the graph.");
                const std::vector<ParamInfo> params = node->paramInfos();
                if (std::none_of(params.begin(), params.end(), [&](const ParamInfo& p) { return param == p.id; })) throw ToolError("Node '" + id + "' has no parameter '" + param + "'.");
                for (nlohmann::json& n : j["nodes"])
                    if (n["id"] == id) n["params"][param] = it.value();
            }
            graph = SoundGraphDesc::fromJson(j);
        }
        if (edits) {
            graph.layout();
            if (!writeSoundGraph(path, graph, &error)) throw ToolError(error);
            context_->refreshAssets();
            AudioEngine::instance().reloadProject();
            soundGraph_.filesChanged();
            designer_.filesChanged();
        }
        shareSoundPaths(assets);
        std::vector<SoundGraphIssue> issues;
        const auto sound = renderSoundGraph(graph, 48000, sharedSoundLoader(), &issues);
        const AssetInfo* info = assets.findByPath(path);
        nlohmann::json out{{"graph", graph.toJson()}};
        if (info) out["assetId"] = AssetDatabase::idToString(info->id);
        nlohmann::json problems = nlohmann::json::array();
        for (const SoundGraphIssue& i : issues) problems.push_back({{"node", i.node}, {"problem", i.text}});
        if (!problems.empty()) out["problems"] = problems;
        if (sound) out["sounds"] = analyzeSound(*sound).toJson();
        else out["warning"] = "nothing reaches the output: the sound is empty";
        if (sound && args.has("file")) {
            const fs::path file = resolvePath(args.string("file"));
            if (!isUnder(file, context_->project().root) || file.extension() != ".wav") throw ToolError("file must be a .wav inside the project.");
            fs::create_directories(file.parent_path(), ec);
            if (!writeWavFile(file, sound->samples.data(), sound->frames, sound->channels, sound->sampleRate, 24, &error)) throw ToolError(error);
            out["file"] = pathToUtf8(file);
            context_->refreshAssets();
        }
        if (args.boolean("preview", false))
            if (const AssetInfo* made = assets.findByPath(path)) playPreview(*made);
        return ToolResult::json(out);
    }

    static nlohmann::json presetGraph(const std::string& name) {
        for (const SoundGraphPreset& p : soundGraphPresets())
            if (name == p.name) return nlohmann::json::parse(p.json);
        std::string known;
        for (const SoundGraphPreset& p : soundGraphPresets()) known += (known.empty() ? "" : ", ") + std::string(p.name);
        throw ToolError("No preset '" + name + "'. There are: " + known);
    }

    static ToolResult runSoundNodesTool(const ToolArgs& args) {
        if (args.has("preset")) return ToolResult::json({{"preset", args.string("preset")}, {"graph", presetGraph(args.string("preset"))}});
        nlohmann::json nodes;
        describeSoundNodes(nodes);
        if (args.has("type")) {
            const std::string type = args.string("type");
            for (const nlohmann::json& n : nodes)
                if (n["type"] == type) return ToolResult::json({{"nodes", nlohmann::json::array({n})}});
            throw ToolError("No node type '" + type + "'.");
        }
        nlohmann::json formula = nlohmann::json::array(), presets = nlohmann::json::object();
        for (const auto& [name, help] : formulaHelp()) formula.push_back(help.empty() ? name : name + ": " + help);
        for (const SoundGraphPreset& p : soundGraphPresets()) presets[p.category].push_back(p.name);
        return ToolResult::json({{"nodes", nodes}, {"formula", formula}, {"presets", presets}});
    }

    ToolResult runAnalyzeTool(const ToolArgs& args) {
        const fs::path path = resolvePath(args.string("path"));
        shareSoundPaths(context_->assets());
        const auto sound = decodeSoundFile(path, 0);
        if (!sound) throw ToolError("Cannot read " + pathToUtf8(path) + " as a sound.");
        return ToolResult::json(analyzeSound(*sound).toJson());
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
    SoundGraphEditor soundGraph_;
    bool focusSoundGraph_ = false;
    // settings
    std::string newGlobal_;
    AudioProjectSettings settings_;
    bool settingsLoaded_ = false;
    // a bake of AcousticProbes on its worker thread
    std::unique_ptr<ProbeBake> bake_;
    LongWork work_{"Baking acoustic probes"};
    std::string probeBakeMessage_;
    GroundState ground_;
    double nextGroundCheck_ = 0.0;
    EntityId probeBakeEntity_ = kInvalidEntity;
    std::unordered_map<AssetId, AcousticProbeDetails> bakedDetails_;  // for the Scene view
};

}  // namespace

std::unique_ptr<EditorPackage> createAudioEditor() { return std::make_unique<AudioEditor>(); }

}  // namespace me::editor
