// Decals placed by code (me/rendering/PlacedDecals.h): lifetimes, fading, the limit, what they are attached to.
#include <cmath>
#include <cstdio>

#include "me/rendering/PlacedDecals.h"
#include "me/rendering/RenderingSettings.h"
#include "me/testing/Check.h"
#include "me/world/World.h"

using namespace me;

namespace {

PlacedDecal decal(float lifetime = 0.0f, float fadeOut = 1.0f) {
    PlacedDecal d;
    d.lifetime = lifetime;
    d.fadeOut = fadeOut;
    return d;
}

void testLifetime(const World& world) {
    std::printf("lifetime and fading\n");
    PlacedDecals decals;
    std::vector<PlacedDecal> shown;
    const uint64_t stays = decals.place(&world, decal(), 100.0);
    decals.place(&world, decal(10.0f, 2.0f), 100.0);
    decals.collect(&world, shown, 105.0);
    CHECK(shown.size() == 2 && shown[0].id == stays && shown[1].decal.opacity == 1.0f);
    decals.collect(&world, shown, 109.0);
    CHECK(shown.size() == 2 && std::abs(shown[1].decal.opacity - 0.5f) < 1e-4f);
    decals.collect(&world, shown, 110.5);
    CHECK(shown.size() == 1 && shown[0].id == stays);
    CHECK(decals.remove(stays) && !decals.remove(stays));
    CHECK(decals.count(&world, 110.5) == 0);
}

void testLimit(const World& world) {
    std::printf("the limit\n");
    PlacedDecals decals;
    decals.setLimit(8);
    std::vector<PlacedDecal> shown;
    uint64_t first = 0;
    for (int i = 0; i < 9; ++i) {
        const uint64_t id = decals.place(&world, decal(), 1.0);
        if (i == 0) first = id;
    }
    decals.collect(&world, shown, 1.5);  // the oldest is fading
    CHECK(shown.size() == 9 && shown[0].id == first && std::abs(shown[0].decal.opacity - 0.5f) < 1e-4f && shown[1].decal.opacity == 1.0f);
    decals.collect(&world, shown, 2.5);
    CHECK(shown.size() == 8 && shown[0].id != first);
    for (int i = 0; i < 1000; ++i) decals.place(&world, decal(), 3.0);
    CHECK(decals.count(&world, 3.0) == 10);  // a quarter more while they fade
    CHECK(decals.count(&world, 5.0) == 8);
    decals.setLimit(0);
    for (int i = 0; i < 1000; ++i) decals.place(&world, decal(), 6.0);
    CHECK(decals.count(&world, 6.0) == 1008);
    decals.clear(&world);
    CHECK(decals.count(&world, 6.0) == 0);
}

void testAttached(World& world) {
    std::printf("attached to an entity\n");
    PlacedDecals decals;
    std::vector<PlacedDecal> shown;
    const EntityId door = world.create();
    PlacedDecal d = decal();
    d.attachedTo = door;
    decals.place(&world, d, 0.0);
    decals.collect(&world, shown, 1.0);
    CHECK(shown.size() == 1);
    world.destroy(door);
    decals.collect(&world, shown, 1.0);
    CHECK(shown.empty());
}

void testSettings() {
    std::printf("settings\n");
    RenderingSettings s;
    s.maxPlacedDecals = 5000;
    s.qualityLevels = RenderingSettings::defaultQualityLevels();
    s.qualityLevels[0].maxDecals = 0;
    s.qualityLevels[1].decalResolution = 700;
    s.textureStreaming = false;
    s.textureUploadMB = 0;
    s.qualityLevels[2].textureMemoryMB = 777;
    RenderingSettings read;
    CHECK(read.textureStreaming && read.textureUploadMB == 8);
    read.read(s.write());
    CHECK(!read.textureStreaming && read.textureUploadMB == 1);  // (nothing would ever get sharp)
    CHECK(read.qualityLevels[2].textureMemoryMB == 777 && read.qualityLevels[0].textureMemoryMB == 512);
    CHECK(read.maxPlacedDecals == 5000);
    CHECK(read.qualityLevels.size() == 4 && read.qualityLevels[0].maxDecals == 0);
    CHECK(read.qualityLevels[1].decalResolution == 512);  // a power of two
}

}  // namespace

int main() {
    ComponentRegistry registry;
    registerRenderComponents(registry);
    World world(registry);
    testLifetime(world);
    testLimit(world);
    testAttached(world);
    testSettings();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
