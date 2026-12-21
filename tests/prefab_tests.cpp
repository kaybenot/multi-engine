// Prefab instances and nested prefabs (me/assets/PrefabInstances.h, docs/design/nested-prefabs.md): links,
// overrides, parts gained and lost, nesting, loops, streaming cells. Run: build/bin/prefab_tests
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/assets/PrefabInstances.h"
#include "me/assets/Scene.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

using namespace me;
using namespace me::scene;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr AssetId kGoblin = 0x1111, kWheel = 0x2222, kCart = 0x3333, kOther = 0x4444;
constexpr const char* kStats = "Game.Stats";

json entity(EntityId id, json components) { return json{{"id", id}, {"components", std::move(components)}}; }

json transform(std::initializer_list<float> position = {0, 0, 0}) {
    return json{{"position", json::array({*position.begin(), *(position.begin() + 1), *(position.begin() + 2)})},
                {"rotation", json::array({0, 0, 0, 1})},
                {"scale", json::array({1, 1, 1})}};
}

json attached(EntityId parent) {
    return json{{"parent", parent}, {"localPosition", json::array({0, 0, -1})}, {"localRotation", json::array({0, 0, 0, 1})}, {"bone", ""}};
}

// Goblin: a root with stats and a sword hanging on it.
json goblinPrefab() {
    return json{{"version", kVersion},
                {"entities", json::array({entity(1, {{kTransformName, transform()}, {kNameName, {{"text", "Goblin"}}}, {kStats, {{"hp", 10}, {"speed", 0.1}}}}),
                                          entity(2, {{kTransformName, transform()}, {kNameName, {{"text", "Sword"}}}, {kAttachmentName, attached(1)}})})}};
}

json emptyScene() { return json{{"version", kVersion}, {"entities", json::array()}}; }

json* find(json& scene, EntityId id) {
    for (json& e : scene["entities"])
        if (e.value("id", 0u) == id) return &e;
    return nullptr;
}

json* findByName(json& scene, const std::string& name) {
    for (json& e : scene["entities"])
        if (e["components"].contains(kNameName) && e["components"][kNameName].value("text", "") == name) return &e;
    return nullptr;
}

size_t countByName(const json& scene, const std::string& name) {
    size_t n = 0;
    for (const json& e : scene["entities"])
        if (e["components"].contains(kNameName) && e["components"][kNameName].value("text", "") == name) ++n;
    return n;
}

bool has(const std::vector<std::string>& list, const std::string& s) { return std::find(list.begin(), list.end(), s) != list.end(); }

// A source over prefabs held in memory (each already resolved).
struct Memory {
    std::unordered_map<AssetId, json> prefabs;
    PrefabSource source() {
        return [this](AssetId id) -> const json* {
            auto it = prefabs.find(id);
            return it == prefabs.end() ? nullptr : &it->second;
        };
    }
};

void testLinksAndOverrides() {
    Memory mem;
    mem.prefabs[kGoblin] = goblinPrefab();
    json scene = emptyScene();
    scene["entities"].push_back(entity(1, {{kNameName, {{"text", "Ground"}}}}));
    const std::vector<EntityId> ids = addPrefabInstance(scene, kGoblin, mem.prefabs[kGoblin]);
    CHECK(ids.size() == 2 && ids[0] == 2 && ids[1] == 3);
    json* root = find(scene, ids[0]);
    json* sword = find(scene, ids[1]);
    CHECK(root && sword);
    if (!root || !sword) return;
    CHECK((*sword)["components"][kAttachmentName]["parent"] == ids[0]);  // hangs on the new root, not on stored id 1
    const auto link = readPrefabLink(*sword);
    CHECK(link && link->asset == kGoblin && link->source == 2 && link->instance == ids[0]);

    // the instance moves (its own), gets more hp (an override) and a float that only differs by float precision
    (*root)["components"][kTransformName]["position"] = json::array({5, 0, 3});
    (*root)["components"][kStats]["hp"] = 20;
    (*root)["components"][kStats]["speed"] = static_cast<double>(0.1f);
    (*sword)["components"][kTransformName]["position"] = json::array({5, 0, 2});  // placed by its Attachment
    updatePrefabOverrides(scene, mem.source());
    auto rootLink = readPrefabLink(*find(scene, ids[0]));
    CHECK(rootLink && rootLink->overrides == std::vector<std::string>{"Game.Stats.hp"});
    CHECK(rootLink && rootLink->removedParts.empty() && rootLink->added.empty());
    CHECK(readPrefabLink(*find(scene, ids[1]))->overrides.empty());  // parent remapped: not an override

    // the prefab changes: name, hp and the sword's offset
    json& prefab = mem.prefabs[kGoblin];
    prefab["entities"][0]["components"][kNameName]["text"] = "Orc";
    prefab["entities"][0]["components"][kStats]["hp"] = 15;
    prefab["entities"][1]["components"][kAttachmentName]["localPosition"] = json::array({0, 1, 0});
    const PrefabSyncResult r = syncPrefabInstances(scene, mem.source());
    CHECK(r.changed && r.instances == 1 && r.updated == 2 && r.created == 0 && r.deleted == 0);
    root = find(scene, ids[0]);
    sword = find(scene, ids[1]);
    CHECK((*root)["components"][kNameName]["text"] == "Orc");
    CHECK((*root)["components"][kStats]["hp"] == 20);  // the override stays
    CHECK((*root)["components"][kTransformName]["position"] == json::array({5, 0, 3}));  // and where it stands
    CHECK((*sword)["components"][kAttachmentName]["localPosition"] == json::array({0, 1, 0}));
    CHECK((*sword)["components"][kAttachmentName]["parent"] == ids[0]);
    CHECK((*sword)["components"][kTransformName]["position"] == json::array({5, 0, 2}));  // still where its parent puts it
    CHECK(!syncPrefabInstances(scene, mem.source()).changed);  // nothing more to do

    // only some prefabs
    prefab["entities"][0]["components"][kNameName]["text"] = "Troll";
    CHECK(!syncPrefabInstances(scene, mem.source(), {}, {kOther}).changed);
    CHECK(syncPrefabInstances(scene, mem.source(), {}, {kGoblin}).changed);

    // revert: back to the prefab, except where it stands
    clearPrefabOverrides(scene, ids[0]);
    syncPrefabInstances(scene, mem.source());
    root = find(scene, ids[0]);
    CHECK((*root)["components"][kStats]["hp"] == 15);
    CHECK((*root)["components"][kTransformName]["position"] == json::array({5, 0, 3}));

    // unpack: plain entities that no longer follow
    unpackPrefabInstance(scene, ids[0]);
    CHECK(!readPrefabLink(*find(scene, ids[0])) && !readPrefabLink(*find(scene, ids[1])));
    prefab["entities"][0]["components"][kStats]["hp"] = 99;
    CHECK(!syncPrefabInstances(scene, mem.source()).changed);
    CHECK(linkedPrefabs(scene).empty());
}

void testComponentsAndParts() {
    Memory mem;
    mem.prefabs[kGoblin] = goblinPrefab();
    json scene = emptyScene();
    const std::vector<EntityId> a = addPrefabInstance(scene, kGoblin, mem.prefabs[kGoblin]);
    const std::vector<EntityId> b = addPrefabInstance(scene, kGoblin, mem.prefabs[kGoblin]);
    CHECK(a.size() == 2 && b.size() == 2 && a[0] != b[0]);
    CHECK(prefabInstanceMembers(scene, b[0]) == b);

    // instance a: adds a component, removes Stats, deletes its sword; a torch of the scene hangs on b's sword
    (*find(scene, a[0]))["components"]["Game.Loot"] = {{"gold", 5}};
    (*find(scene, a[0]))["components"].erase(kStats);
    for (size_t i = 0; i < scene["entities"].size(); ++i)
        if (scene["entities"][i]["id"] == a[1]) scene["entities"].erase(i);
    scene["entities"].push_back(entity(100, {{kNameName, {{"text", "Torch"}}}, {kAttachmentName, attached(b[1])}}));
    updatePrefabOverrides(scene, mem.source());
    const auto la = readPrefabLink(*find(scene, a[0]));
    CHECK(la && la->added == std::vector<std::string>{"Game.Loot"} && la->removed == std::vector<std::string>{kStats});
    CHECK(la && la->removedParts == std::vector<EntityId>{2});

    // the prefab gains a shield, loses the sword, gets a new component on the root
    json& prefab = mem.prefabs[kGoblin];
    prefab["entities"].erase(1);
    prefab["entities"].push_back(entity(3, {{kTransformName, transform()}, {kNameName, {{"text", "Shield"}}}, {kAttachmentName, attached(1)}}));
    prefab["entities"][0]["components"]["Game.Patrol"] = {{"radius", 4}};
    const PrefabSyncResult r = syncPrefabInstances(scene, mem.source());
    CHECK(r.created == 2 && r.deleted == 1);
    CHECK(countByName(scene, "Shield") == 2 && countByName(scene, "Sword") == 0);
    json* torch = find(scene, 100);
    CHECK(torch && (*torch)["components"][kAttachmentName]["parent"] == b[0]);  // its sword is gone: on b's root
    for (json& e : scene["entities"])
        if (e["components"].contains(kNameName) && e["components"][kNameName]["text"] == "Shield") {
            const auto link = readPrefabLink(e);
            CHECK(link && link->source == 3);
            CHECK(link && e["components"][kAttachmentName]["parent"] == link->instance);  // on its own instance's root
        }
    json* ra = find(scene, a[0]);
    CHECK(ra->at("components").contains("Game.Loot") && !ra->at("components").contains(kStats));
    CHECK(ra->at("components").contains("Game.Patrol"));
    CHECK(find(scene, b[0])->at("components").contains(kStats));

    // the prefab removes a component the instance did not add: gone from the instance too
    updatePrefabOverrides(scene, mem.source());  // (as the editor saves: lists against the prefab it synced with)
    prefab["entities"][0]["components"].erase("Game.Patrol");
    syncPrefabInstances(scene, mem.source());
    CHECK(!find(scene, b[0])->at("components").contains("Game.Patrol"));
}

void testCopiesAndOrphans() {
    Memory mem;
    mem.prefabs[kGoblin] = goblinPrefab();
    json scene = emptyScene();
    const std::vector<EntityId> ids = addPrefabInstance(scene, kGoblin, mem.prefabs[kGoblin]);
    // a copy of the sword with the same link (duplicated in the editor), and a sword whose root is gone
    json copy = *find(scene, ids[1]);
    copy["id"] = 50;
    scene["entities"].push_back(copy);
    json orphan = *find(scene, ids[1]);
    orphan["id"] = 60;
    auto link = *readPrefabLink(orphan);
    link.instance = 999;
    writePrefabLink(orphan, link);
    scene["entities"].push_back(orphan);
    json partialScene = scene;

    updatePrefabOverrides(scene, mem.source());
    CHECK(readPrefabLink(*find(scene, ids[1])) && !readPrefabLink(*find(scene, 50)) && !readPrefabLink(*find(scene, 60)));
    // partial (cells): the root may be in a cell that is not loaded
    updatePrefabOverrides(partialScene, mem.source(), {.partial = true});
    CHECK(readPrefabLink(*find(partialScene, 60)).has_value());
}

void testPartial() {
    Memory mem;
    mem.prefabs[kGoblin] = goblinPrefab();
    json scene = emptyScene();
    const std::vector<EntityId> ids = addPrefabInstance(scene, kGoblin, mem.prefabs[kGoblin]);
    json cell = scene;
    cell["entities"].erase(1);  // the sword lies in another cell
    updatePrefabOverrides(cell, mem.source(), {.partial = true});
    CHECK(readPrefabLink(*find(cell, ids[0]))->removedParts.empty());
    mem.prefabs[kGoblin]["entities"][0]["components"][kStats]["hp"] = 12;
    const PrefabSyncResult r = syncPrefabInstances(cell, mem.source(), {.partial = true});
    CHECK(r.created == 0 && r.updated == 1);
    CHECK(cell["entities"].size() == 1 && (*find(cell, ids[0]))["components"][kStats]["hp"] == 12);
    // the sword's cell alone: updated, still hanging on its root (which is not in this cell)
    json swordCell = scene;
    swordCell["entities"].erase(0);
    mem.prefabs[kGoblin]["entities"][1]["components"][kNameName]["text"] = "Axe";
    syncPrefabInstances(swordCell, mem.source(), {.partial = true});
    CHECK(swordCell["entities"].size() == 1 && (*find(swordCell, ids[1]))["components"][kNameName]["text"] == "Axe");
    CHECK((*find(swordCell, ids[1]))["components"][kAttachmentName]["parent"] == ids[0]);
}

void testApplyAndRoot() {
    // a prefab entity that is itself a nested instance: the applied value becomes its override there
    json cart = json{{"version", kVersion}, {"entities", json::array({entity(7, {{kTransformName, transform()}, {kStats, {{"hp", 1}}}})})}};
    PrefabLink nested;
    nested.asset = kWheel;
    nested.source = 1;
    nested.instance = 7;
    writePrefabLink(cart["entities"][0], nested);
    CHECK(setPrefabFieldValue(cart, 7, kStats, "hp", 30));
    CHECK(cart["entities"][0]["components"][kStats]["hp"] == 30);
    CHECK(has(readPrefabLink(cart["entities"][0])->overrides, "Game.Stats.hp"));
    CHECK(!setPrefabFieldValue(cart, 8, kStats, "hp", 1));
    CHECK(setPrefabComponent(cart, 7, "Game.Loot", {{"gold", 1}}));
    CHECK(has(readPrefabLink(cart["entities"][0])->added, "Game.Loot"));
    CHECK(removePrefabComponent(cart, 7, "Game.Loot") && readPrefabLink(cart["entities"][0])->added.empty());
    CHECK(removePrefabComponent(cart, 7, kStats) && has(readPrefabLink(cart["entities"][0])->removed, kStats));

    // the root goes first
    json prefab = goblinPrefab();
    std::swap(prefab["entities"][0], prefab["entities"][1]);
    putPrefabRootFirst(prefab, 1);
    CHECK(prefab["entities"][0]["id"] == 1);
    std::swap(prefab["entities"][0], prefab["entities"][1]);
    putPrefabRootFirst(prefab, 77);  // gone: the first one not attached
    CHECK(prefab["entities"][0]["id"] == 1);
}

// Files on disk: a wheel prefab, a cart prefab with two wheels (nested, one overridden), a scene with a cart.
void testNestedFiles() {
    const fs::path dir = fs::temp_directory_path() / "me_prefab_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    std::unordered_map<AssetId, fs::path> files{{kWheel, dir / "Wheel.prefab"}, {kCart, dir / "Cart.prefab"}, {kGoblin, dir / "Goblin.prefab"}};
    PrefabLibrary library([&](AssetId id) {
        auto it = files.find(id);
        return it == files.end() ? fs::path() : it->second;
    });

    // the wheel: written by hand, without stored ids (an old one-entity prefab)
    json wheel = json{{"version", kVersion},
                      {"entities", json::array({json{{"components", {{kTransformName, transform()}, {kNameName, {{"text", "Wheel"}}}, {kStats, {{"hp", 5}}}}}}})}};
    CHECK(writeJson(files[kWheel], wheel));
    const json* resolvedWheel = library.get(kWheel);
    CHECK(resolvedWheel && (*resolvedWheel)["entities"][0]["id"] == 1);  // a stable id given

    json cart = json{{"version", kVersion}, {"entities", json::array({entity(1, {{kTransformName, transform()}, {kNameName, {{"text", "Cart"}}}})})}};
    const auto w1 = addPrefabInstance(cart, kWheel, *resolvedWheel);
    const auto w2 = addPrefabInstance(cart, kWheel, *resolvedWheel);
    for (EntityId w : {w1[0], w2[0]}) (*find(cart, w))["components"][kAttachmentName] = attached(1);
    (*find(cart, w2[0]))["components"][kStats]["hp"] = 9;  // the second wheel is tougher
    updatePrefabOverrides(cart, library.source());
    CHECK(has(readPrefabLink(*find(cart, w2[0]))->overrides, "Game.Stats.hp"));
    CHECK(has(readPrefabLink(*find(cart, w1[0]))->added, kAttachmentName));
    CHECK(writeJson(files[kCart], cart));

    json scene = emptyScene();
    const json* resolvedCart = library.get(kCart);
    CHECK(resolvedCart && (*resolvedCart)["entities"].size() == 3);
    const auto c = addPrefabInstance(scene, kCart, *resolvedCart);
    CHECK(c.size() == 3);
    // in the scene the wheels are parts of the cart instance (their wheel link belongs to the cart file)
    for (EntityId id : c) CHECK(readPrefabLink(*find(scene, id))->asset == kCart);
    (*find(scene, c[0]))["components"][kTransformName]["position"] = json::array({10, 0, 0});
    updatePrefabOverrides(scene, library.source());
    const fs::path sceneFile = dir / "Level.scene";
    CHECK(writeJson(sceneFile, scene));

    // the wheel prefab changes: the cart file, then the scene follow (the editor's order)
    wheel["entities"][0]["components"][kStats]["hp"] = 6;
    wheel["entities"][0]["components"][kNameName]["text"] = "Big wheel";
    CHECK(writeJson(files[kWheel], wheel));
    CHECK(library.changedOnDisk() == std::vector<AssetId>{kWheel});
    library.forget(kWheel);  // the cart nests it: forgotten too
    resolvedCart = library.get(kCart);
    CHECK(resolvedCart && countByName(*resolvedCart, "Big wheel") == 2);  // resolved through the stale cart file
    PrefabSyncResult r = syncPrefabInstancesInFile(files[kCart], library);
    CHECK(r.changed && r.updated == 2);
    library.forget(kCart);
    r = syncPrefabInstancesInFile(sceneFile, library);
    CHECK(r.changed);
    json level;
    CHECK(readJson(sceneFile, level));
    CHECK(countByName(level, "Big wheel") == 2);
    int hp6 = 0, hp9 = 0;
    for (const json& e : level["entities"]) {
        if (!e["components"].contains(kStats)) continue;
        hp6 += e["components"][kStats]["hp"] == 6;
        hp9 += e["components"][kStats]["hp"] == 9;  // the cart's override of its second wheel
    }
    CHECK(hp6 == 1 && hp9 == 1);
    CHECK((*findByName(level, "Cart"))["components"][kTransformName]["position"] == json::array({10, 0, 0}));
    CHECK(!syncPrefabInstancesInFile(sceneFile, library).changed);

    // nesting and loops
    CHECK(library.nests(kCart, kWheel) && !library.nests(kWheel, kCart) && library.nests(kWheel, kWheel));
    json loop = json{{"version", kVersion}, {"entities", json::array()}};
    addPrefabInstance(loop, kCart, *library.get(kCart));
    CHECK(writeJson(files[kWheel], loop));  // the wheel now holds a cart, which holds wheels
    library.forgetAll();
    const json* again = library.get(kCart);  // resolves (one level stays as it was), does not hang
    CHECK(again != nullptr);
    CHECK(library.nests(kWheel, kCart) && library.nests(kCart, kWheel));
    CHECK(library.get(kOther) == nullptr && !library.lastError().empty());
    fs::remove_all(dir, ec);
}

}  // namespace

int main() {
    std::printf("prefab links and overrides\n");
    testLinksAndOverrides();
    std::printf("components and parts gained / lost\n");
    testComponentsAndParts();
    std::printf("copies and orphans\n");
    testCopiesAndOrphans();
    std::printf("streaming cells (partial scenes)\n");
    testPartial();
    std::printf("apply to prefab, root first\n");
    testApplyAndRoot();
    std::printf("nested prefabs on disk\n");
    testNestedFiles();
    return me::testing::report("prefab_tests");
}
