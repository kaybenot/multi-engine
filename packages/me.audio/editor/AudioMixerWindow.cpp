#include "AudioMixerWindow.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui.h>

#include "AudioUi.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/runtime/Project.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {

const char* effectLabel(EffectType type) {
    switch (type) {
        case EffectType::Lowpass: return TR_NOOP("Low-pass");
        case EffectType::Highpass: return TR_NOOP("High-pass");
        case EffectType::Peak: return TR_NOOP("EQ band");
        case EffectType::LowShelf: return TR_NOOP("Low shelf");
        case EffectType::HighShelf: return TR_NOOP("High shelf");
        case EffectType::Compressor: return TR_NOOP("Compressor");
        case EffectType::Limiter: return TR_NOOP("Limiter");
        case EffectType::Reverb: return TR_NOOP("Reverb");
        case EffectType::Delay: return TR_NOOP("Delay");
    }
    return "";
}

constexpr EffectType kEffectTypes[] = {EffectType::Lowpass, EffectType::Highpass, EffectType::Peak,   EffectType::LowShelf, EffectType::HighShelf,
                                       EffectType::Compressor, EffectType::Limiter, EffectType::Reverb, EffectType::Delay};

// A bus was renamed: everything in the mixer that names it follows.
void renameBus(MixerDesc& m, const std::string& from, const std::string& to) {
    for (BusDesc& b : m.buses) {
        if (b.parent == from) b.parent = to;
        for (SendDesc& s : b.sends)
            if (s.bus == from) s.bus = to;
        for (EffectDesc& e : b.effects)
            if (e.sidechain == from) e.sidechain = to;
    }
    for (SnapshotDesc& s : m.snapshots)
        for (SnapshotBus& sb : s.buses)
            if (sb.bus == from) sb.bus = to;
}

}  // namespace

AudioMixerWindow::AudioMixerWindow() {
    doc_.bind({
        .snapshot = [this] { return mixer_.toJson(); },
        .restore = [this](const nlohmann::json& j) {
            mixer_ = MixerDesc::fromJson(j);
            if (snapshot_ >= static_cast<int>(mixer_.snapshots.size())) snapshot_ = -1;
            AudioEngine::instance().setMixerOverride(&mixer_);
            live_ = true;
        },
        .save = [this](std::string* error) {
            if (!loaded_) return false;
            mixer_.sanitize();
            if (!writeJsonFile(file_, mixer_.toJson(), error)) return false;
            AudioEngine::instance().setMixerOverride(nullptr);  // the file is what plays again
            AudioEngine::instance().reloadProject();
            live_ = false;
            return true;
        },
    });
}

void AudioMixerWindow::load(EditorContext& context) {
    file_ = context.project().audioDir() / "Mixer.json";
    mixer_ = MixerDesc::defaults();
    nlohmann::json j;
    if (readJsonFile(file_, j)) mixer_ = MixerDesc::fromJson(j);
    loaded_ = true;
    if (snapshot_ >= static_cast<int>(mixer_.snapshots.size())) snapshot_ = -1;
    if (live_) AudioEngine::instance().setMixerOverride(nullptr);
    live_ = false;
    doc_.opened();
}

void AudioMixerWindow::filesChanged(EditorContext& context) {
    if (!loaded_ || doc_.dirty()) return;  // unsaved edits win
    nlohmann::json j;
    if (!readJsonFile(context.project().audioDir() / "Mixer.json", j)) return;
    if (MixerDesc::fromJson(j).toJson() == mixer_.toJson()) return;  // our own save
    load(context);
}

const MixerDesc& AudioMixerWindow::mixer(EditorContext& context) {
    if (!loaded_) load(context);
    return mixer_;
}

std::vector<std::string> AudioMixerWindow::busNames(EditorContext& context) {
    std::vector<std::string> out;
    for (const BusDesc& b : mixer(context).buses) out.push_back(b.name);
    return out;
}

void AudioMixerWindow::close() {
    AudioEngine& engine = AudioEngine::instance();
    if (!auditioned_.empty()) engine.stopSnapshot(auditioned_);
    auditioned_.clear();
    if (live_) engine.setMixerOverride(nullptr);
    live_ = false;
}

void AudioMixerWindow::edited(const char* step) {
    AudioEngine::instance().setMixerOverride(&mixer_);
    live_ = true;
    doc_.changed(step ? step : "");
}

SnapshotBus* AudioMixerWindow::snapshotBus(const std::string& bus, bool create) {
    if (snapshot_ < 0 || snapshot_ >= static_cast<int>(mixer_.snapshots.size())) return nullptr;
    SnapshotDesc& s = mixer_.snapshots[static_cast<size_t>(snapshot_)];
    for (SnapshotBus& sb : s.buses)
        if (sb.bus == bus) return &sb;
    if (!create) return nullptr;
    s.buses.push_back({bus, 0.0f, 0.0f});
    return &s.buses.back();
}

void AudioMixerWindow::drawWindow(EditorContext& context, bool& open) {
    if (!loaded_) load(context);
    ImGui::SetNextWindowSize(ImVec2(900, 560), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(doc_.title(tr("Audio Mixer"), "AudioMixer").c_str(), &open)) {
        doc_.handleShortcuts();
        drawToolbar(context);
        AudioEngine& engine = AudioEngine::instance();
        const std::vector<BusInfo> live = engine.busInfos();
        auto liveOf = [&](const std::string& name) -> const BusInfo* {
            for (const BusInfo& b : live)
                if (b.name == name) return &b;
            return nullptr;
        };
        // the strips: buses left to right, Master at the end
        const float height = std::max(ImGui::GetFontSize() * 18.0f, ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize);
        if (ImGui::BeginChild("strips", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
            removeBus_ = -1;
            for (int i = 0; i < static_cast<int>(mixer_.buses.size()); ++i) {
                drawStrip(context, i, liveOf(mixer_.buses[static_cast<size_t>(i)].name), height);
                ImGui::SameLine();
            }
            drawStrip(context, -1, liveOf("Master"), height);
            if (removeBus_ >= 0 && removeBus_ < static_cast<int>(mixer_.buses.size())) {
                const std::string name = mixer_.buses[static_cast<size_t>(removeBus_)].name;
                mixer_.buses.erase(mixer_.buses.begin() + removeBus_);
                for (SnapshotDesc& s : mixer_.snapshots) std::erase_if(s.buses, [&](const SnapshotBus& sb) { return sb.bus == name; });
                mixer_.sanitize();
                edited("Delete bus");
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (!open && doc_.dirty()) {  // closing with unsaved changes: ask first
        open = true;
        doc_.guard([&open] { open = false; });
    }
    if (!open) close();
    doc_.endFrame();
    doc_.drawGuard();
}

void AudioMixerWindow::drawToolbar(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    ::me::editor::UndoService::Ignore view;  // the toolbar picks what is shown and heard; what it changes in the mixer is marked by edited()
    // what the strips edit: the mix, or a snapshot
    const std::string current = snapshot_ < 0 ? std::string(tr("Mix")) : mixer_.snapshots[static_cast<size_t>(snapshot_)].name;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
    if (ImGui::BeginCombo("##editing", (std::string(snapshot_ < 0 ? "" : tr("Snapshot: ")) + current).c_str())) {
        if (ImGui::Selectable(tr("Mix"), snapshot_ < 0)) snapshot_ = -1;
        if (!mixer_.snapshots.empty()) ImGui::SeparatorText(tr("Snapshots"));
        for (int i = 0; i < static_cast<int>(mixer_.snapshots.size()); ++i)
            if (ImGui::Selectable(mixer_.snapshots[static_cast<size_t>(i)].name.c_str(), snapshot_ == i)) snapshot_ = i;
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("What the strips edit: the mix itself, or a snapshot (what it adds to each bus while it is on: \"Underwater\", \"Pause\")."));
    ImGui::SameLine();
    if (ui::button(tr("Snapshot"), ui::Icon::Plus, tr("A new snapshot of the mixer"))) ImGui::OpenPopup("newSnapshot");
    if (ImGui::BeginPopup("newSnapshot")) {
        audioui::inputText(tr("Name"), newName_);
        const bool taken = newName_.empty() || mixer_.findSnapshot(newName_);
        ImGui::BeginDisabled(taken);
        if (ui::button(tr("Create"))) {
            SnapshotDesc s;
            s.name = newName_;
            mixer_.snapshots.push_back(s);
            snapshot_ = static_cast<int>(mixer_.snapshots.size()) - 1;
            newName_.clear();
            edited("New snapshot");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    if (snapshot_ >= 0) {
        SnapshotDesc& s = mixer_.snapshots[static_cast<size_t>(snapshot_)];
        ImGui::SameLine();
        ImGui::Checkbox(tr("Audition"), &audition_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Blends the snapshot in so you hear what you edit (game code: Audio.StartSnapshot)."));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        ImGui::BeginDisabled(!audition_);
        ImGui::SliderFloat("##intensity", &auditionIntensity_, 0.0f, 1.0f, tr("%.2f x"));
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        float fades[2] = {s.fadeIn, s.fadeOut};
        if (ImGui::DragFloat2(tr("Fade in / out (s)"), fades, 0.01f, 0.0f, 30.0f, "%.2f")) {
            s.fadeIn = std::max(0.0f, fades[0]);
            s.fadeOut = std::max(0.0f, fades[1]);
            edited("Snapshot fades");
        }
        ImGui::SameLine();
        if (ui::iconButton("deleteSnapshot", ui::Icon::Close, tr("Delete this snapshot"))) {
            if (!auditioned_.empty()) engine.stopSnapshot(auditioned_);
            auditioned_.clear();
            mixer_.snapshots.erase(mixer_.snapshots.begin() + snapshot_);
            snapshot_ = -1;
            edited("Delete snapshot");
        }
    }
    // the snapshot that is auditioned follows the selection
    const std::string want = snapshot_ >= 0 && audition_ ? mixer_.snapshots[static_cast<size_t>(snapshot_)].name : std::string();
    if (want != auditioned_) {
        if (!auditioned_.empty()) engine.stopSnapshot(auditioned_);
        auditioned_ = want;
    }
    if (!auditioned_.empty()) engine.startSnapshot(auditioned_, auditionIntensity_);

    ImGui::SameLine(0, ImGui::GetFontSize());
    if (ui::button(tr("Bus"), ui::Icon::Plus, tr("A new bus"))) ImGui::OpenPopup("newBus");
    if (ImGui::BeginPopup("newBus")) {
        audioui::inputText(tr("Name"), newName_);
        const bool taken = newName_.empty() || newName_ == "Master" || mixer_.findBus(newName_);
        ImGui::BeginDisabled(taken);
        if (ui::button(tr("Create"))) {
            BusDesc b;
            b.name = newName_;
            mixer_.buses.push_back(std::move(b));
            newName_.clear();
            edited("New bus");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!doc_.dirty());
    if (ui::button(tr("Save"), ui::Icon::Check, tr("Writes Audio/Mixer.json (Ctrl+S)"))) doc_.save();
    ImGui::EndDisabled();

    // the engine, at the right
    const AudioStats st = engine.stats();
    ImGui::SameLine(0, ImGui::GetFontSize());
    if (!st.running) {
        ImGui::TextDisabled("%s", tr("Audio is off: it starts with the first sound."));
    } else {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        const std::string device = st.silent ? std::string(tr("(no device)")) : st.device;
        if (ImGui::BeginCombo("##device", device.c_str())) {
            if (ImGui::Selectable(tr("Default device"))) engine.setDevice("");
            for (const std::string& name : engine.devices())
                if (ImGui::Selectable(name.c_str(), name == st.device)) engine.setDevice(name);
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The device the editor plays on now. A project's device: Project Settings > Audio."));
        ImGui::SameLine();
        ImGui::TextDisabled("%s", trf("{} Hz - {} - {} / {} voices, {} virtual - mix {:.2f} ms", st.sampleRate, st.spatializer, st.voices, st.maxVoices,
                                      st.virtualInstances, st.mixMs).c_str());
        if (ImGui::IsItemHovered() && !st.acoustics.empty()) ImGui::SetTooltip("%s", trf("Acoustics: {}", st.acoustics).c_str());
    }
    ImGui::Separator();
    (void)context;
}

bool AudioMixerWindow::drawEffectPopup(EffectDesc& e, const std::string& busName, bool allowSidechain) {
    bool changed = false;
    ImGui::TextUnformatted(tr(effectLabel(e.type)));
    ImGui::SameLine();
    changed |= ImGui::Checkbox(tr("Bypass"), &e.bypass);
    ImGui::PushItemWidth(ImGui::GetFontSize() * 14);
    switch (e.type) {
        case EffectType::Lowpass:
        case EffectType::Highpass:
            changed |= ImGui::SliderFloat(tr("Frequency (Hz)"), &e.frequency, 20.0f, 20000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Resonance (Q)"), &e.q, 0.3f, 8.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            break;
        case EffectType::Peak:
        case EffectType::LowShelf:
        case EffectType::HighShelf:
            changed |= ImGui::SliderFloat(tr("Frequency (Hz)"), &e.frequency, 20.0f, 20000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Gain (dB)"), &e.gainDb, -24.0f, 24.0f, "%.1f");
            changed |= ImGui::SliderFloat(tr("Width (Q)"), &e.q, 0.3f, 8.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            break;
        case EffectType::Compressor: {
            changed |= ImGui::SliderFloat(tr("Threshold (dB)"), &e.thresholdDb, -60.0f, 0.0f, "%.1f");
            changed |= ImGui::SliderFloat(tr("Ratio"), &e.ratio, 1.0f, 20.0f, "%.1f : 1", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Attack (s)"), &e.attack, 0.0f, 0.5f, "%.3f", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Release (s)"), &e.release, 0.01f, 2.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Make-up (dB)"), &e.makeupDb, -12.0f, 24.0f, "%.1f");
            if (allowSidechain) {
                if (ImGui::BeginCombo(tr("Driven by"), e.sidechain.empty() ? tr("its own level") : e.sidechain.c_str())) {
                    if (ImGui::Selectable(tr("its own level"), e.sidechain.empty())) e.sidechain.clear(), changed = true;
                    for (const BusDesc& b : mixer_.buses)
                        if (b.name != busName && ImGui::Selectable(b.name.c_str(), b.name == e.sidechain)) e.sidechain = b.name, changed = true;
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", tr("Ducking: the bus gets quieter while another bus is loud (music under dialogue: put this on Music, driven by Dialogue)."));
            }
            break;
        }
        case EffectType::Limiter:
            changed |= ImGui::SliderFloat(tr("Ceiling (dB)"), &e.thresholdDb, -24.0f, 0.0f, "%.1f");
            changed |= ImGui::SliderFloat(tr("Release (s)"), &e.release, 0.01f, 1.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            break;
        case EffectType::Reverb:
            changed |= ImGui::SliderFloat(tr("Decay (s)"), &e.decay, 0.1f, 10.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Damping"), &e.damping, 0.0f, 1.0f, "%.2f");
            changed |= ImGui::SliderFloat(tr("Mix"), &e.mix, 0.0f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("0 = the sound only .. 1 = the effect only (use 1 on a bus other buses send to)."));
            break;
        case EffectType::Delay:
            changed |= ImGui::SliderFloat(tr("Time (s)"), &e.time, 0.01f, 2.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
            changed |= ImGui::SliderFloat(tr("Feedback"), &e.feedback, 0.0f, 0.95f, "%.2f");
            changed |= ImGui::SliderFloat(tr("Mix"), &e.mix, 0.0f, 1.0f, "%.2f");
            break;
    }
    ImGui::PopItemWidth();
    return changed;
}

bool AudioMixerWindow::drawEffects(std::vector<EffectDesc>& effects, const std::string& busName, bool allowSidechain) {
    bool changed = false;
    int remove = -1, moveUp = -1;
    const float width = ImGui::GetContentRegionAvail().x;
    for (int i = 0; i < static_cast<int>(effects.size()); ++i) {
        EffectDesc& e = effects[static_cast<size_t>(i)];
        ImGui::PushID(i);
        if (e.bypass) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
        const bool clicked = ui::button(tr(effectLabel(e.type)), ui::Icon::None, nullptr, false, width);
        if (e.bypass) ImGui::PopStyleVar();
        if (clicked) ImGui::OpenPopup("effect");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Click: its settings. Right-click: move, bypass, remove."));
        if (ImGui::BeginPopupContextItem("effectMenu")) {
            if (ImGui::MenuItem(tr("Bypass"), nullptr, e.bypass)) e.bypass = !e.bypass, changed = true;
            if (ImGui::MenuItem(tr("Move up"), nullptr, false, i > 0)) moveUp = i;
            if (ImGui::MenuItem(tr("Move down"), nullptr, false, i + 1 < static_cast<int>(effects.size()))) moveUp = i + 1;
            if (ImGui::MenuItem(tr("Remove"))) remove = i;
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("effect")) {
            changed |= drawEffectPopup(e, busName, allowSidechain);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (moveUp > 0) {
        std::swap(effects[static_cast<size_t>(moveUp)], effects[static_cast<size_t>(moveUp - 1)]);
        changed = true;
    }
    if (remove >= 0) {
        effects.erase(effects.begin() + remove);
        changed = true;
    }
    if (static_cast<int>(effects.size()) < 16) {
        if (ui::button(tr("+ Effect"), ui::Icon::None, nullptr, false, width)) ImGui::OpenPopup("addEffect");
        if (ImGui::BeginPopup("addEffect")) {
            for (EffectType type : kEffectTypes)
                if (ImGui::MenuItem(tr(effectLabel(type)))) {
                    effects.push_back(EffectDesc::make(type));
                    changed = true;
                }
            ImGui::EndPopup();
        }
    }
    return changed;
}

bool AudioMixerWindow::drawSends(BusDesc& bus) {
    bool changed = false;
    int remove = -1;
    const float width = ImGui::GetContentRegionAvail().x;
    for (int i = 0; i < static_cast<int>(bus.sends.size()); ++i) {
        SendDesc& s = bus.sends[static_cast<size_t>(i)];
        ImGui::PushID(i);
        char label[96];
        std::snprintf(label, sizeof(label), "> %s  %+.0f", s.bus.c_str(), s.levelDb);
        if (ui::button(label, ui::Icon::None, nullptr, false, width)) ImGui::OpenPopup("send");
        if (ImGui::BeginPopup("send")) {
            ImGui::TextUnformatted(trf("Send to {}", s.bus).c_str());
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            changed |= ImGui::SliderFloat(tr("Level (dB)"), &s.levelDb, -60.0f, 12.0f, "%.1f");
            if (ui::button(tr("Remove"), ui::Icon::Close)) {
                remove = i;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (remove >= 0) {
        bus.sends.erase(bus.sends.begin() + remove);
        changed = true;
    }
    if (ui::button(tr("+ Send"), ui::Icon::None, nullptr, false, width)) ImGui::OpenPopup("addSend");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A copy of this bus mixed into another one: a shared reverb or delay."));
    if (ImGui::BeginPopup("addSend")) {
        bool any = false;
        for (const BusDesc& target : mixer_.buses) {
            if (target.name == bus.name || mixer_.isUnder(bus.name, target.name) || mixer_.isUnder(target.name, bus.name)) continue;
            if (std::any_of(bus.sends.begin(), bus.sends.end(), [&](const SendDesc& s) { return s.bus == target.name; })) continue;
            any = true;
            if (ImGui::MenuItem(target.name.c_str())) {
                bus.sends.push_back({target.name, -6.0f});
                changed = true;
            }
        }
        if (!any) ImGui::TextDisabled("%s", tr("No bus to send to (make one, e.g. \"Reverb\")."));
        ImGui::EndPopup();
    }
    return changed;
}

void AudioMixerWindow::drawStrip(EditorContext& context, int index, const BusInfo* live, float height) {
    AudioEngine& engine = AudioEngine::instance();
    const bool master = index < 0;
    const std::string name = master ? std::string("Master") : mixer_.buses[static_cast<size_t>(index)].name;
    const float fs = ImGui::GetFontSize();
    const float width = fs * 7.5f;
    const bool snapshotMode = snapshot_ >= 0;
    ImGui::PushID(master ? "Master" : name.c_str());
    ImGui::BeginChild("strip", ImVec2(width, height), ImGuiChildFlags_Borders);
    const float inner = ImGui::GetContentRegionAvail().x;
    bool changed = false;
    const char* step = nullptr;

    // ---- name
    if (master) {
        ImGui::TextUnformatted("Master");
    } else {
        BusDesc& bus = mixer_.buses[static_cast<size_t>(index)];
        std::string edit = bus.name;
        ImGui::SetNextItemWidth(inner);
        ImGui::BeginDisabled(snapshotMode);
        if (audioui::inputText("##name", edit) && !edit.empty() && edit != "Master" && !mixer_.findBus(edit)) {
            renameBus(mixer_, bus.name, edit);
            bus.name = edit;
            changed = true;
            step = "Rename bus";
        }
        ImGui::EndDisabled();
        if (ImGui::BeginPopupContextItem("busMenu")) {
            if (ImGui::MenuItem(tr("Delete bus"))) removeBus_ = index;
            ImGui::EndPopup();
        }
    }

    // ---- the upper part: routing, effects and sends (or what the snapshot does). The same height on every strip,
    // so the faders line up; it scrolls when a bus has many effects.
    ImGui::BeginChild("inserts", ImVec2(inner, fs * 9.0f), ImGuiChildFlags_None);
    if (snapshotMode) {
        // ---- what the snapshot does to this bus
        SnapshotBus* sb = snapshotBus(name, false);
        float lowpass = sb ? sb->lowpassHz : 0.0f;
        ImGui::SetNextItemWidth(inner);
        if (ImGui::DragFloat("##lowpass", &lowpass, 20.0f, 0.0f, 20000.0f, lowpass > 0.0f ? tr("LP %.0f Hz") : tr("no low-pass"))) {
            sb = snapshotBus(name, true);
            sb->lowpassHz = lowpass < 20.0f ? 0.0f : lowpass;
            changed = true;
            step = "Snapshot low-pass";
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Muffles the bus down to this frequency while the snapshot is on (drag; 0 = off)."));
        if (sb && ui::button(tr("Clear"), ui::Icon::Close, tr("The snapshot leaves this bus alone"), false, inner)) {
            SnapshotDesc& s = mixer_.snapshots[static_cast<size_t>(snapshot_)];
            std::erase_if(s.buses, [&](const SnapshotBus& b) { return b.bus == name; });
            changed = true;
            step = "Snapshot bus";
        }
    } else if (master) {
        changed |= drawEffects(mixer_.masterEffects, name, false);
        if (ImGui::Checkbox(tr("Limiter"), &mixer_.limiter)) changed = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("At the very end of Master: many loud sounds at once do not clip."));
        if (mixer_.limiter) {
            ImGui::SetNextItemWidth(inner);
            changed |= ImGui::SliderFloat("##ceiling", &mixer_.limiterCeilingDb, -12.0f, 0.0f, tr("%.1f dB"));
        }
    } else {
        BusDesc& bus = mixer_.buses[static_cast<size_t>(index)];
        // ---- where it plays into
        ImGui::SetNextItemWidth(inner);
        if (ImGui::BeginCombo("##parent", (std::string("> ") + (bus.parent.empty() ? "Master" : bus.parent)).c_str())) {
            if (ImGui::Selectable("Master", bus.parent.empty())) bus.parent.clear(), changed = true;
            for (const BusDesc& other : mixer_.buses) {
                if (other.name == bus.name || mixer_.isUnder(other.name, bus.name)) continue;  // not into what plays into it
                if (ImGui::Selectable(other.name.c_str(), other.name == bus.parent)) bus.parent = other.name, changed = true;
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The bus this one plays into."));
        changed |= drawEffects(bus.effects, bus.name, true);
        changed |= drawSends(bus);
    }
    ImGui::EndChild();

    // ---- mute / solo
    if (!master) {
        BusDesc& bus = mixer_.buses[static_cast<size_t>(index)];
        const float half = (inner - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        const bool muted = bus.mute;
        if (muted) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Bad, 0.75f));
        if (ui::button("M", ui::Icon::None, nullptr, false, half) && !snapshotMode) {
            bus.mute = !bus.mute;
            changed = true;
            step = "Mute";
        }
        if (muted) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Mute (saved with the mixer)."));
        ImGui::SameLine();
        const bool solo = live && live->solo;
        if (solo) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Warn, 0.75f));
        if (ui::button("S", ui::Icon::None, nullptr, false, half)) engine.setBusSolo(name, !solo);
        if (solo) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Solo: only soloed buses are heard. For listening while you mix; not saved."));
    }

    // ---- meter and fader
    const float readout = ImGui::GetTextLineHeightWithSpacing();
    const float remaining = std::max(fs * 6.0f, ImGui::GetContentRegionAvail().y - readout);
    const float meterWidth = fs * 1.6f;
    static const float kSilence[2] = {0.0f, 0.0f};
    ui::levelMeter("meter", live ? live->peak : kSilence, live ? live->rms : kSilence, 2, live && live->clipped, ImVec2(meterWidth, remaining),
                   live ? live->gainReductionDb : 0.0f);
    ImGui::SameLine();
    float db = 0.0f;
    if (snapshotMode) {
        const SnapshotBus* sb = snapshotBus(name, false);
        db = sb ? sb->volumeDb : 0.0f;
    } else {
        db = master ? mixer_.masterVolumeDb : mixer_.buses[static_cast<size_t>(index)].volumeDb;
    }
    if (ui::fader("fader", &db, ImVec2(inner - meterWidth - ImGui::GetStyle().ItemSpacing.x, remaining), -60.0f, 12.0f)) {
        if (snapshotMode) snapshotBus(name, true)->volumeDb = db;
        else if (master) mixer_.masterVolumeDb = db;
        else mixer_.buses[static_cast<size_t>(index)].volumeDb = db;
        changed = true;
        step = "Fader";
    }
    char text[32];
    if (db <= -79.9f) std::snprintf(text, sizeof(text), "-inf");
    else std::snprintf(text, sizeof(text), "%+.1f dB", db);
    const float textWidth = ImGui::CalcTextSize(text).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (inner - textWidth) * 0.5f));
    if (snapshotMode && !snapshotBus(name, false)) ImGui::TextDisabled("%s", text);
    else ImGui::TextUnformatted(text);

    ImGui::EndChild();
    ImGui::PopID();
    if (changed) edited(step);
    (void)context;
}

}  // namespace me::editor
