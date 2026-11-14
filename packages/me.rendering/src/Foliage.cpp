#include "me/rendering/Foliage.h"

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"

namespace me {

bool readFoliage(const std::filesystem::path& file, std::vector<FoliageInstance>& out, std::string* error) {
    nlohmann::json j;
    if (!scene::readJson(file, j, error)) return false;
    out.clear();
    auto list = j.find("instances");
    if (list == j.end() || !list->is_array()) return true;
    out.reserve(list->size());
    for (const auto& i : *list) {
        if (!i.is_array() || i.size() < 3) continue;
        FoliageInstance f;
        f.position = {i[0].get<float>(), i[1].get<float>(), i[2].get<float>()};
        if (i.size() > 3 && i[3].is_number()) f.yaw = i[3].get<float>();
        if (i.size() > 4 && i[4].is_number()) f.scale = i[4].get<float>();
        out.push_back(f);
    }
    return true;
}

bool writeFoliage(const std::filesystem::path& file, const std::vector<FoliageInstance>& instances, std::string* error) {
    nlohmann::json list = nlohmann::json::array();
    for (const FoliageInstance& f : instances) list.push_back({f.position.x, f.position.y, f.position.z, f.yaw, f.scale});
    return scene::writeJson(file, {{"version", 1}, {"instances", list}}, error);
}

}  // namespace me
