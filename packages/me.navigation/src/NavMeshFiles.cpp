// Navigation mesh files of a map: navmesh.json and the tile containers (see NavMeshFiles.h).
#include "me/assets/AssetManager.h"
#include "me/navigation/NavMeshFiles.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "NavTileFormat.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/maps/Maps.h"
#include "me/core/VirtualFiles.h"

namespace me::nav {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr uint8_t kTileFileVersion = 2;  // 2: tiles in doubles; 1 (floats) is read too

std::string hex(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return buf;
}
uint64_t fromHex(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 16); }

template <class T>
void put(std::ofstream& out, T v) {
    out.write(reinterpret_cast<const char*>(&v), sizeof(T));
}
template <class T>
bool get(std::istream& in, T& v) {
    in.read(reinterpret_cast<char*>(&v), sizeof(T));
    return static_cast<bool>(in);
}

bool replaceFile(const fs::path& from, const fs::path& to, std::string* error) {
    std::error_code ec;
    fs::rename(from, to, ec);
    if (ec) {  // Windows: the target may be open (a game reading it): try copying over it
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        std::error_code ignored;
        fs::remove(from, ignored);
        if (ec) {
            if (error) *error = "cannot write " + to.string() + ": " + ec.message();
            return false;
        }
    }
    return true;
}

int32_t floorDiv(double v, double size) { return static_cast<int32_t>(std::floor(v / size)); }

}  // namespace

fs::path navMeshFolderOf(const fs::path& file) {
    fs::path p = file;
    return p.replace_extension(kNavMeshFolderExtension);
}

fs::path navMeshFolder(const MapDefinition& map, const AssetDatabase& assets) {
    if (map.id)
        if (const AssetInfo* info = assets.find(map.id)) return navMeshFolderOf(info->path);
    if (!map.scenes.empty()) return navMeshFolderOf(assets.root() / fs::path(reinterpret_cast<const char8_t*>(map.scenes.front().c_str())));
    return {};
}

std::string agentFileName(const std::string& agentName) {
    std::string out;
    for (char c : agentName) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
    return out.empty() ? "Agent" : out;
}

bool writeTileFile(const fs::path& file, const std::vector<const TileData*>& tiles, bool layers, std::string* error) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = fs::path(file).concat(".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + temp.string();
            return false;
        }
        out.write("MENAVT", 6);
        put<uint8_t>(out, kTileFileVersion);
        put<uint32_t>(out, static_cast<uint32_t>(tiles.size()));
        for (const TileData* t : tiles) {
            put<int32_t>(out, t->x);
            put<int32_t>(out, t->z);
            put<uint64_t>(out, t->hash);
            put<uint32_t>(out, t->polygons);
            if (layers) {
                put<uint32_t>(out, static_cast<uint32_t>(t->layers.size()));
                for (const auto& blob : t->layers) {
                    put<uint32_t>(out, static_cast<uint32_t>(blob.size()));
                    out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
                }
            } else {
                put<uint32_t>(out, t->mesh.empty() ? 0u : 1u);
                if (!t->mesh.empty()) {
                    put<uint32_t>(out, static_cast<uint32_t>(t->mesh.size()));
                    out.write(reinterpret_cast<const char*>(t->mesh.data()), static_cast<std::streamsize>(t->mesh.size()));
                }
            }
        }
        if (!out) {
            if (error) *error = "cannot write " + temp.string();
            return false;
        }
    }
    return replaceFile(temp, file, error);
}

bool readTileFile(const fs::path& file, std::vector<TileData>& tiles, bool layers, std::string* error) {
    vfs::IStream in(file);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    char magic[6] = {};
    uint8_t version = 0;
    uint32_t count = 0;
    in.read(magic, 6);
    if (!in || std::memcmp(magic, "MENAVT", 6) != 0 || !get(in, version) || (version != kTileFileVersion && version != 1) || !get(in, count) || count > (1u << 24)) {
        if (error) *error = file.string() + ": not a navigation tile file";
        return false;
    }
    // .navlayers: blobs go to the tiles already read from .navtiles (same keys)
    std::unordered_map<uint64_t, size_t> byKey;
    if (layers)
        for (size_t i = 0; i < tiles.size(); ++i) byKey[tileKey(tiles[i].x, tiles[i].z)] = i;
    for (uint32_t i = 0; i < count; ++i) {
        TileData t;
        uint32_t blobs = 0;
        if (!get(in, t.x) || !get(in, t.z) || !get(in, t.hash) || !get(in, t.polygons) || !get(in, blobs) || blobs > 4096) {
            if (error) *error = file.string() + ": truncated";
            return false;
        }
        std::vector<std::vector<uint8_t>> data(blobs);
        for (auto& blob : data) {
            uint32_t size = 0;
            if (!get(in, size) || size > (64u << 20)) {
                if (error) *error = file.string() + ": truncated";
                return false;
            }
            blob.resize(size);
            in.read(reinterpret_cast<char*>(blob.data()), size);
            if (!in) {
                if (error) *error = file.string() + ": truncated";
                return false;
            }
            if (version == 1 && !(layers ? layerFromFloats(blob) : tileFromFloats(blob))) {
                if (error) *error = file.string() + ": damaged (bake it again)";
                return false;
            }
        }
        if (layers) {
            auto it = byKey.find(tileKey(t.x, t.z));
            if (it != byKey.end() && tiles[it->second].hash == t.hash) tiles[it->second].layers = std::move(data);
            continue;
        }
        if (!data.empty()) t.mesh = std::move(data.front());
        tiles.push_back(std::move(t));
    }
    return true;
}

int64_t navMeshStamp(const fs::path& folder) {
    return AssetManager::instance().fileStamp(folder / kNavMeshIndexFile);  // 0: no such file
}

bool writeNavMeshFolder(const fs::path& folder, const NavMeshBake& bake, std::string* error) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
        if (error) *error = "cannot create " + folder.string() + ": " + ec.message();
        return false;
    }
    std::set<fs::path> written;
    json agents = json::array();
    for (const AgentMesh& a : bake.agents) {
        const std::string name = agentFileName(a.type.name);
        uint64_t polygons = 0, bytes = 0, tiles = 0;
        for (const TileData& t : a.tiles) {
            polygons += t.polygons;
            bytes += t.mesh.size();
            tiles += t.mesh.empty() ? 0 : 1;
        }
        // groups of tiles: one file, or one per map cell
        std::map<std::pair<int32_t, int32_t>, std::vector<const TileData*>> groups;
        for (const TileData& t : a.tiles) {
            std::pair<int32_t, int32_t> cell{0, 0};
            if (bake.mapCellSize > 0.0f) {
                const double cx = (static_cast<double>(t.x) + 0.5) * bake.tileSize, cz = (static_cast<double>(t.z) + 0.5) * bake.tileSize;
                cell = {floorDiv(cx, bake.mapCellSize), floorDiv(cz, bake.mapCellSize)};
            }
            groups[cell].push_back(&t);
        }
        for (const auto& [cell, list] : groups) {
            const fs::path base = bake.mapCellSize > 0.0f ? folder / name / (std::to_string(cell.first) + "_" + std::to_string(cell.second)) : folder / name;
            const fs::path tilesFile = fs::path(base).concat(".navtiles"), layersFile = fs::path(base).concat(".navlayers");
            if (!writeTileFile(tilesFile, list, false, error) || !writeTileFile(layersFile, list, true, error)) return false;
            written.insert(tilesFile);
            written.insert(layersFile);
        }
        if (a.graph) {
            const fs::path graphFile = folder / (name + ".navgraph");
            if (!a.graph->write(graphFile, error)) return false;
            written.insert(graphFile);
        }
        agents.push_back({{"name", a.type.name},
                          {"file", name},
                          {"radius", a.type.radius},
                          {"height", a.type.height},
                          {"maxClimb", a.type.maxClimb},
                          {"maxSlope", a.type.maxSlope},
                          {"swim", a.type.swim},
                          {"settingsHash", hex(a.settingsHash)},
                          {"tiles", tiles},
                          {"polygons", polygons},
                          {"bytes", bytes}});
    }
    // what an earlier bake wrote and this one did not (removed agent types, cells without tiles)
    for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const fs::path ext = it->path().extension();
        if ((ext == ".navtiles" || ext == ".navlayers" || ext == ".navgraph") && !written.count(it->path())) fs::remove(it->path(), ec);
    }
    const json index{{"version", NavMeshBake::kVersion},
                     {"tileSize", bake.tileSize},
                     {"cellSize", bake.cellSize},
                     {"cellHeight", bake.cellHeight},
                     {"mapCellSize", bake.mapCellSize},
                     {"agents", agents}};
    const fs::path temp = folder / "navmesh.json.tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!(out << index.dump(2) << "\n")) {
            if (error) *error = "cannot write " + temp.string();
            return false;
        }
    }
    return replaceFile(temp, folder / kNavMeshIndexFile, error);
}

namespace {

bool readIndex(const fs::path& folder, json& index, NavMeshBake& out, std::string* error) {
    vfs::IStream in(folder / kNavMeshIndexFile);
    if (!in) {
        if (error) *error = "no navigation mesh in " + folder.string() + " (bake it: Window > Navigation)";
        return false;
    }
    index = json::parse(in, nullptr, false);
    if (!index.is_object() || index.value("version", 0u) != NavMeshBake::kVersion) {
        if (error) *error = (folder / kNavMeshIndexFile).string() + ": not a navigation mesh of this engine version (bake it again)";
        return false;
    }
    out = NavMeshBake{};
    out.tileSize = index.value("tileSize", 32.0f);
    out.cellSize = index.value("cellSize", 0.25f);
    out.cellHeight = index.value("cellHeight", 0.1f);
    out.mapCellSize = index.value("mapCellSize", 0.0f);
    return true;
}

AgentMesh agentFromJson(const json& a) {
    AgentMesh mesh;
    mesh.type.name = a.value("name", std::string("Humanoid"));
    mesh.type.radius = a.value("radius", 0.4f);
    mesh.type.height = a.value("height", 1.8f);
    mesh.type.maxClimb = a.value("maxClimb", 0.35f);
    mesh.type.maxSlope = a.value("maxSlope", 0.87f);
    mesh.type.swim = a.value("swim", false);
    mesh.settingsHash = fromHex(a.value("settingsHash", std::string("0")));
    return mesh;
}

}  // namespace

bool readNavMeshFolder(const fs::path& folder, NavMeshBake& out, bool layers, std::string* error) {
    json index;
    if (!readIndex(folder, index, out, error)) return false;
    for (const json& a : index.value("agents", json::array())) {
        AgentMesh mesh = agentFromJson(a);
        const std::string name = a.value("file", agentFileName(mesh.type.name));
        std::vector<fs::path> files;
        if (out.mapCellSize > 0.0f) {
            for (const vfs::Entry& e : vfs::list(folder / name))  // loose, or in a game build's content package
                if (!e.directory && fs::path(e.name).extension() == ".navtiles") files.push_back(folder / name / fs::path(e.name));
            std::sort(files.begin(), files.end());
        } else {
            files.push_back(folder / (name + ".navtiles"));
        }
        for (const fs::path& f : files) {
            std::vector<TileData> tiles;
            if (!readTileFile(f, tiles, false, error)) return false;
            if (layers) {
                std::string layerError;
                const fs::path lf = fs::path(f).replace_extension(".navlayers");
                if (vfs::isFile(lf) && !readTileFile(lf, tiles, true, &layerError)) logWarn("navigation: {}", layerError);
            }
            for (TileData& t : tiles) mesh.tiles.push_back(std::move(t));
        }
        std::sort(mesh.tiles.begin(), mesh.tiles.end(), [](const TileData& a, const TileData& b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
        out.agents.push_back(std::move(mesh));
    }
    return true;
}

bool readNavMeshIndex(const fs::path& folder, NavMeshBake& out, std::vector<uint32_t>* tileCounts, std::string* error) {
    json index;
    if (!readIndex(folder, index, out, error)) return false;
    if (tileCounts) tileCounts->clear();
    for (const json& a : index.value("agents", json::array())) {
        out.agents.push_back(agentFromJson(a));
        if (tileCounts) tileCounts->push_back(a.value("tiles", 0u));
    }
    return true;
}

bool readNavMeshCell(const fs::path& folder, const std::string& agentName, int32_t cellX, int32_t cellZ, std::vector<TileData>& out, std::string* error) {
    const fs::path file = folder / agentFileName(agentName) / (std::to_string(cellX) + "_" + std::to_string(cellZ) + ".navtiles");
    if (!vfs::isFile(file)) return true;
    return readTileFile(file, out, false, error);
}

}  // namespace me::nav
