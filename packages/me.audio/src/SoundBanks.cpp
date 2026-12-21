#include "me/audio/SoundBanks.h"

#include <algorithm>
#include <set>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"

namespace me::audio {

namespace {

nlohmann::json idsToJson(const std::vector<AssetId>& ids) {
    nlohmann::json out = nlohmann::json::array();
    for (AssetId id : ids) out.push_back(AssetDatabase::idToString(id));
    return out;
}

std::vector<AssetId> idsFromJson(const nlohmann::json& j) {
    std::vector<AssetId> out;
    if (!j.is_array()) return out;
    for (const nlohmann::json& v : j)
        if (v.is_string())
            if (const AssetId id = AssetDatabase::idFromString(v.get<std::string>())) out.push_back(id);
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace

const SoundBank* SoundBanks::find(std::string_view name) const {
    for (const SoundBank& b : banks)
        if (b.name == name) return &b;
    return nullptr;
}

nlohmann::json SoundBanks::toJson() const {
    nlohmann::json j;
    j["version"] = kVersion;
    nlohmann::json list = nlohmann::json::object();
    for (const SoundBank& b : banks) {
        nlohmann::json e;
        e["events"] = idsToJson(b.events);
        e["sounds"] = idsToJson(b.sounds);
        if (!b.files.empty()) e["files"] = idsToJson(b.files);
        if (!b.pack.empty()) e["pack"] = b.pack;
        list[b.name] = std::move(e);
    }
    j["banks"] = std::move(list);
    return j;
}

SoundBanks SoundBanks::fromJson(const nlohmann::json& j) {
    SoundBanks out;
    if (!j.is_object() || !j.contains("banks") || !j["banks"].is_object()) return out;
    for (const auto& [name, e] : j["banks"].items()) {
        if (!e.is_object()) continue;
        SoundBank b;
        b.name = name;
        b.events = idsFromJson(e.value("events", nlohmann::json()));
        b.sounds = idsFromJson(e.value("sounds", nlohmann::json()));
        b.files = idsFromJson(e.value("files", nlohmann::json()));
        b.pack = e.value("pack", std::string());
        out.banks.push_back(std::move(b));
    }
    std::sort(out.banks.begin(), out.banks.end(), [](const SoundBank& a, const SoundBank& b) { return a.name < b.name; });
    return out;
}

std::string soundBankPackName(const std::string& map) {
    std::string name = map;
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) c = '_';
    return "Audio." + name + ".mepak";
}

SoundBanks computeSoundBanks(const std::map<std::string, std::vector<AssetId>>& mapRefs,
                             const std::function<std::shared_ptr<const AudioEventDesc>(AssetId)>& event,
                             std::map<std::string, std::vector<AssetId>>* exclusive) {
    SoundBanks out;
    std::map<AssetId, std::set<std::string>> users;  // a sound or file -> the maps that use it
    for (const auto& [map, refs] : mapRefs) {
        SoundBank b;
        b.name = map;
        std::set<AssetId> events, sounds, files;
        std::vector<AssetId> todo;
        for (AssetId id : refs) {
            if (event(id)) todo.push_back(id);
            else files.insert(id);  // a sound named directly, or another file (sorted out below)
        }
        while (!todo.empty()) {  // the events, and those they nest (once each: cycles end)
            const AssetId id = todo.back();
            todo.pop_back();
            if (!events.insert(id).second) continue;
            const auto desc = event(id);
            if (!desc) continue;
            for (AssetId s : desc->allSounds()) sounds.insert(s);
            for (AssetId n : desc->nestedEvents()) todo.push_back(n);
        }
        b.events.assign(events.begin(), events.end());
        b.sounds.assign(sounds.begin(), sounds.end());
        b.files.assign(files.begin(), files.end());
        for (AssetId s : sounds) users[s].insert(map);
        for (AssetId f : files) users[f].insert(map);
        out.banks.push_back(std::move(b));
    }
    for (SoundBank& b : out.banks) {
        std::vector<AssetId> own;
        for (const std::vector<AssetId>* list : {&b.sounds, &b.files})
            for (AssetId id : *list)
                if (users[id].size() == 1) own.push_back(id);
        std::sort(own.begin(), own.end());
        if (!own.empty()) b.pack = soundBankPackName(b.name);
        if (exclusive) (*exclusive)[b.name] = std::move(own);
    }
    return out;
}

}  // namespace me::audio
