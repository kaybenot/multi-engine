// The fixed scenes of render_bench (simple, many, outdoor, vfx, interior, forest, crowd), shared
// with the frame capture tests (every effect of the renderer in one place). Included inside an
// anonymous namespace; the includer defines W and H (the target size, for the camera aspect).

DrawItem box(Vec3 position, Vec3 scale, float r, float g, float b, MeshHandle mesh = 0) {
    DrawItem item;
    item.mesh = mesh;
    SceneInstance& in = item.instance;
    in.position[0] = position.x;
    in.position[1] = position.y;
    in.position[2] = position.z;
    in.scale[0] = scale.x;
    in.scale[1] = scale.y;
    in.scale[2] = scale.z;
    in.color[0] = r;
    in.color[1] = g;
    in.color[2] = b;
    in.color[3] = 1.0f;
    return item;
}

// Deterministic pseudo random numbers (the same scene on every run and machine).
struct Rng {
    uint32_t s = 12345;
    float next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
    }
    float range(float a, float b) { return a + (b - a) * next(); }
};

struct Scene {
    std::string name;
    SceneView view;
    std::vector<DrawItem> items;
    QualityLevel quality;
    ShadowSettings shadows;
    // Moving things (characters): called before every frame with the scene's clock.
    std::function<void(Scene&, float)> animate;
    std::vector<float> palettes;  // bone palettes of the skinned items (animate fills them)
    // > 0: the sun goes once around the sky in this many seconds (azimuth 360 degrees, elevation
    // 15..65 degrees and back): the "moving sun" variant of a scene (<name>_sun).
    float sunCycle = 0.0f;
    // A second, small camera every other frame (a mirror) when it has a target.
    SceneView mirror;
    bool hasMirror = false;
};

void camera(SceneView& v, Vec3 eye, Vec3 target, float farPlane = 2000.0f) {
    v.cameraPosition = eye;
    v.view = lookAt(eye, target, {0, 1, 0});
    v.fovY = 1.0472f;
    v.nearPlane = 0.1f;
    v.farPlane = farPlane;
    v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
    v.drawGrid = false;
}

// What a game's volume usually turns on: automatic exposure, ACES, bloom, physical sky.
void gameLook(EnvironmentSettings& e) {
    e.exposure.mode = static_cast<int32_t>(ExposureMode::Automatic);
    e.tonemapping.mode = static_cast<int32_t>(TonemapMode::ACES);
    e.bloom.intensity = 0.3f;
    e.sky.type = static_cast<int32_t>(SkyType::Physical);
}

Scene simpleScene() {
    Scene s;
    s.name = "simple";
    camera(s.view, {0, 14, 16}, {0, 0, 1});
    gameLook(s.view.environment);
    s.items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f), box({0, 0, 0}, {1, 2, 1}, 0.9f, 0.5f, 0.3f),
               box({3, 0, -3}, {1.5f, 1, 1.5f}, 0.4f, 0.6f, 0.9f), box({-6, 0, 0}, {1, 1.5f, 1}, 0.5f, 0.9f, 0.4f),
               box({6, 0, 4.5f}, {1, 2, 1}, 0.9f, 0.9f, 0.4f)};
    return s;
}

// Many objects of many meshes (draw calls, instancing, culling, shadows) and many lights.
Scene manyScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "many";
    camera(s.view, {0, 25, 70}, {0, 0, 0});
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    std::vector<MeshHandle> meshes;
    for (int i = 0; i < 48; ++i) meshes.push_back(renderer.addMesh(makeSphereMesh(0.5f, 12 + i, 6 + i / 2)));
    meshes.push_back(0);  // the cube
    Rng rng;
    s.items.push_back(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.7f, 0.7f, 0.7f));
    for (int i = 0; i < 6000; ++i) {
        const float x = rng.range(-90, 90), z = rng.range(-90, 90), size = rng.range(0.4f, 2.5f);
        DrawItem it = box({x, 0, z}, {size, size * rng.range(0.5f, 3.0f), size}, rng.next(), rng.next(), rng.next(),
                          meshes[static_cast<size_t>(rng.next() * static_cast<float>(meshes.size() - 1) + 0.5f)]);
        it.entity = static_cast<uint32_t>(i + 1);
        s.items.push_back(it);
    }
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 400; ++i) {
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = i % 4 == 0 ? LightType::Spot : LightType::Point;
        l.position = {rng.range(-90, 90), rng.range(1, 6), rng.range(-90, 90)};
        l.direction = normalize(Vec3{rng.range(-1, 1), -2, rng.range(-1, 1)});
        l.color[0] = rng.range(0.3f, 1);
        l.color[1] = rng.range(0.3f, 1);
        l.color[2] = rng.range(0.3f, 1);
        l.intensity = rng.range(2, 10) * kLumens;
        l.range = rng.range(5, 15);
        l.castShadows = i < 24;
        s.view.lighting.lights.push_back(l);
    }
    s.view.lighting.sunIntensity = 20000.0f;  // late afternoon: the local lights show
    return s;
}

// Terrain + ocean + volumetric clouds + volumetric fog + screen-space effects.
Scene outdoorScene() {
    Scene s;
    s.name = "outdoor";
    camera(s.view, {0, 40, 0}, {300, 10, 300}, 5000.0f);
    EnvironmentSettings& e = s.view.environment;
    gameLook(e);
    e.clouds.enabled = 1;
    e.fog.enabled = 1;
    e.fog.volumetric = 1;
    e.fog.meanFreePath = 600.0f;
    e.fog.maxHeight = 80.0f;
    e.ambientOcclusion.intensity = 1.0f;
    e.ssr.enabled = 1;
    s.quality.cloudsQuality = 2;

    auto data = std::make_shared<TerrainData>();
    data->create(1025, 1024.0f, 0.0f);
    std::vector<float>& h = data->finalHeights();
    const uint32_t n = data->resolution();
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(n), fz = static_cast<float>(z) / static_cast<float>(n);
            float v = 0, amp = 30, freq = 3;
            for (int o = 0; o < 5; ++o, amp *= 0.45f, freq *= 2.1f)
                v += amp * std::sin(fx * freq * 6.28318f + static_cast<float>(o)) * std::cos(fz * freq * 5.1f + static_cast<float>(o) * 1.7f);
            h[size_t{z} * n + x] = v + 10.0f;
        }
    data->baseHeights() = h;
    data->finalChangedAll();
    TerrainStore::instance().put(0xBE7C4001, data);
    auto terrains = std::make_shared<std::vector<SceneTerrain>>();
    SceneTerrain t;
    t.terrain.data = 0xBE7C4001;
    t.position = {-200, -15, -200};
    t.entity = 1;
    terrains->push_back(t);
    s.view.lighting.extensions["me.terrain"] = terrains;

    auto waters = std::make_shared<SceneWaters>();
    SceneWater ocean;
    ocean.surface.type = static_cast<uint32_t>(WaterType::Ocean);
    ocean.position = {0, 0, 0};
    ocean.entity = 2;
    waters->waters = {ocean};
    waters->time = 12.5;
    s.view.lighting.extensions["me.water"] = waters;

    Rng rng;
    for (int i = 0; i < 300; ++i) {
        const float x = rng.range(50, 500), z = rng.range(50, 500);
        s.items.push_back(box({x, rng.range(0, 30), z}, {2, rng.range(3, 12), 2}, 0.5f, 0.4f, 0.3f));
    }
    return s;
}

Scene vfxScene(size_t effects) {
    Scene s;
    s.name = "vfx";
    camera(s.view, {0, 6, 22}, {0, 1.5f, 0}, 300.0f);
    gameLook(s.view.environment);
    s.view.lighting.sunIntensity = 2000.0f;  // dusk: emission and particle lights show
    s.view.lighting.ambientIntensity = 1500.0f;
    s.items = {box({0, -0.1f, 0}, {60, 0.1f, 60}, 0.6f, 0.6f, 0.6f)};
    const int perRow = 4;
    for (size_t i = 0; i < effects; ++i) {
        SceneEffect fx;
        fx.id = 1000 + i;
        fx.asset = i + 1;
        fx.seed = 7;
        fx.entity = static_cast<uint32_t>(100 + i);
        fx.position = {(static_cast<float>(i % perRow) - 1.5f) * 6.0f, 0, -static_cast<float>(i / perRow) * 6.0f};
        DrawItem pillar = box(fx.position, {0.5f, 1.0f, 0.5f}, 0.3f, 0.3f, 0.35f);
        pillar.entity = fx.entity;  // Position: Mesh samples this model
        s.items.push_back(pillar);
        s.view.lighting.effects.push_back(fx);
    }
    return s;
}

// A room with a window (walls 0.3 m thick, interior x -5..5, z -4..4, y 0..3.5), a red wall (colored
// bounce light), furniture and a shadowed lamp; the sun shines in through the window. The camera is
// inside: what global illumination and light leaking are about.
Scene interiorScene() {
    Scene s;
    s.name = "interior";
    camera(s.view, {-4.4f, 1.6f, -2.6f}, {2.5f, 0.8f, 3.0f}, 500.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, 1.0f});  // from +z: through the window onto the floor
    const float wall[3] = {0.8f, 0.78f, 0.74f};
    auto w = [&](Vec3 p, Vec3 size) { s.items.push_back(box(p, size, wall[0], wall[1], wall[2])); };
    s.items.push_back(box({0, -0.4f, 0}, {200, 0.1f, 200}, 0.45f, 0.5f, 0.35f));  // the ground outside
    w({0, -0.3f, 0}, {10.6f, 0.3f, 8.6f});     // floor
    w({0, 3.5f, 0}, {10.6f, 0.3f, 8.6f});      // ceiling
    w({0, 0, -4.15f}, {10.6f, 3.5f, 0.3f});    // back wall
    w({-5.15f, 0, 0}, {0.3f, 3.5f, 8.6f});     // left wall
    s.items.push_back(box({5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.85f, 0.08f, 0.06f));  // red wall
    w({-3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}); // the window wall: left of the window
    w({3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f});  // right of it
    w({0, 0, 4.15f}, {3.0f, 1.0f, 0.3f});      // below
    w({0, 2.5f, 4.15f}, {3.0f, 1.0f, 0.3f});   // above
    s.items.push_back(box({0.5f, 0.75f, 0.5f}, {2.0f, 0.08f, 1.0f}, 0.55f, 0.35f, 0.2f));  // table top
    for (int i = 0; i < 4; ++i)
        s.items.push_back(box({0.5f + ((i & 1) ? 0.9f : -0.9f), 0, 0.5f + ((i & 2) ? 0.4f : -0.4f)}, {0.08f, 0.75f, 0.08f}, 0.5f, 0.3f, 0.18f));
    s.items.push_back(box({-3.0f, 0, -3.65f}, {1.5f, 2.2f, 0.6f}, 0.3f, 0.45f, 0.7f));  // cupboard against the back wall
    s.items.push_back(box({3.5f, 0, -2.5f}, {1.2f, 0.5f, 2.0f}, 0.75f, 0.7f, 0.6f));    // bed
    s.items.push_back(box({-2.0f, 0, 2.0f}, {0.5f, 3.5f, 0.5f}, 0.7f, 0.7f, 0.7f));     // pillar
    Rng rng;
    for (int i = 0; i < 60; ++i)  // outside: rocks and posts the window looks at
        s.items.push_back(box({rng.range(-30, 30), -0.3f, rng.range(8, 50)}, {rng.range(0.5f, 2), rng.range(0.5f, 4), rng.range(0.5f, 2)}, 0.5f,
                              0.5f, 0.45f));
    SceneLight lamp;
    lamp.id = 1;
    lamp.type = LightType::Point;
    lamp.position = {-3.0f, 2.8f, 1.0f};
    lamp.intensity = 800.0f;  // lumens: a 60 W bulb
    lamp.range = 9.0f;
    lamp.color[1] = 0.85f;
    lamp.color[2] = 0.65f;
    lamp.castShadows = true;
    s.view.lighting.lights.push_back(lamp);
    return s;
}

// A dense forest: trunks, canopies of spheres, thin leaf cards (thin objects for contact shadows)
// and undergrowth; the camera at eye height inside it.
// clipLeaves: a material with alpha clip (shaders/defaultclip.slang): the leaf cards become bigger and
// alpha-clipped (foliage as games draw it), 10 per tree; 0: 2 cm thin boxes of the default material.
Scene forestScene(SceneRenderer& renderer, MaterialHandle clipLeaves = 0) {
    Scene s;
    s.name = "forest";
    camera(s.view, {0, 1.7f, 0}, {40, 4, 60}, 1500.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunDirection = normalize(Vec3{-0.5f, 0.75f, 0.4f});
    const MeshHandle sphere = renderer.addMesh(makeSphereMesh(0.5f, 16, 8));
    s.items.push_back(box({0, -0.1f, 0}, {400, 0.1f, 400}, 0.3f, 0.4f, 0.2f));
    Rng rng;
    for (int i = 0; i < 2500; ++i) {
        const float x = rng.range(-120, 120), z = rng.range(-120, 120);
        if (x * x + z * z < 4.0f) continue;  // not in the camera
        const float height = rng.range(4, 9), crown = rng.range(1.8f, 3.2f);
        s.items.push_back(box({x, 0, z}, {0.35f, height, 0.35f}, 0.35f, 0.25f, 0.15f));
        for (int c = 0; c < 3; ++c) {
            const Vec3 p{x + rng.range(-0.8f, 0.8f), height - 0.3f + rng.range(-0.6f, 0.8f), z + rng.range(-0.8f, 0.8f)};
            s.items.push_back(box(p, {crown, crown * 0.8f, crown}, 0.2f, rng.range(0.4f, 0.55f), 0.15f, sphere));
        }
        for (int c = 0; c < (clipLeaves ? 10 : 6); ++c) {  // leaf cards: 2 cm thin
            const Vec3 size = clipLeaves ? Vec3{1.4f, 0.02f, 1.0f} : Vec3{0.7f, 0.02f, 0.5f};
            DrawItem card = box({x + rng.range(-1.6f, 1.6f), height + rng.range(-1.5f, 0.5f), z + rng.range(-1.6f, 1.6f)}, size, 0.25f, 0.5f, 0.12f);
            card.instance.yaw = rng.range(0, 6.28f);
            card.instance.pitch = rng.range(-0.6f, 0.6f);
            card.material = clipLeaves;
            s.items.push_back(card);
        }
    }
    for (int i = 0; i < 4000; ++i) {  // undergrowth
        const float size = rng.range(0.3f, 1.0f);
        s.items.push_back(box({rng.range(-120, 120), -0.2f, rng.range(-120, 120)}, {size, size * 0.7f, size}, 0.25f, 0.45f, 0.15f, sphere));
    }
    return s;
}

// About 200 animated characters (GPU-skinned capsules with three bones, walking in circles) on a
// square between buildings lit by shadowed street lamps: what moving casters do to the cached
// local light shadows, and the cost of skinning.
Scene crowdScene(SceneRenderer& renderer, int kCharacters = 200) {  // (more characters: the Frame Debugger window's cost test)
    Scene s;
    s.name = "crowd";
    camera(s.view, {0, 16, 22}, {0, 0, -3}, 1000.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunIntensity = 30000.0f;
    MeshData body;
    builtinMesh(static_cast<uint64_t>(BuiltinMesh::Capsule), body);
    body.boneCount = 3;  // legs, body, head: weights by height (the capsule stands 0..2 m)
    body.skin.clear();
    for (const MeshVertex& v : body.vertices) {
        const float y = v.position[1];
        SkinVertex sv{};
        if (y < 0.8f) {
            sv.joints[0] = 0;
            sv.weights[0] = 65535;
        } else if (y < 1.5f) {
            const float t = std::clamp((y - 0.8f) / 0.7f, 0.0f, 1.0f);
            sv.joints[0] = 0;
            sv.joints[1] = 1;
            sv.weights[1] = static_cast<uint16_t>(t * 65535.0f);
            sv.weights[0] = static_cast<uint16_t>(65535 - sv.weights[1]);
        } else {
            sv.joints[0] = 2;
            sv.weights[0] = 65535;
        }
        body.skin.push_back(sv);
    }
    const MeshHandle character = renderer.addMesh(body);
    s.items.push_back(box({0, -0.1f, 0}, {160, 0.1f, 160}, 0.55f, 0.55f, 0.55f));
    Rng rng;
    for (int i = 0; i < 40; ++i) {  // buildings around the square
        const float a = static_cast<float>(i) / 40.0f * 6.28318f, r = rng.range(26, 40);
        s.items.push_back(box({std::cos(a) * r, 0, std::sin(a) * r}, {rng.range(4, 8), rng.range(5, 14), rng.range(4, 8)}, rng.range(0.5f, 0.8f), 0.6f,
                              rng.range(0.5f, 0.7f)));
    }
    const size_t first = s.items.size();
    for (int i = 0; i < kCharacters; ++i) {
        DrawItem it = box({0, 0, 0}, {0.45f, 0.9f, 0.45f}, rng.next(), rng.next(), rng.next(), character);
        it.entity = static_cast<uint32_t>(1000 + i);
        it.boneCount = 3;
        it.boundsMin = {-0.6f, 0, -0.6f};
        it.boundsMax = {0.6f, 2.0f, 0.6f};
        s.items.push_back(it);
    }
    s.palettes.assign(static_cast<size_t>(kCharacters) * 3 * 12, 0.0f);
    std::vector<float> radius(kCharacters), phase(kCharacters), speed(kCharacters);
    for (int i = 0; i < kCharacters; ++i) {
        radius[i] = rng.range(2, 22);
        phase[i] = rng.range(0, 6.28f);
        speed[i] = rng.range(0.6f, 1.6f) / radius[i] * (i % 2 ? 1.0f : -1.0f);
    }
    s.animate = [first, radius, phase, speed, kCharacters](Scene& sc, float t) {
        for (int i = 0; i < kCharacters; ++i) {
            DrawItem& it = sc.items[first + static_cast<size_t>(i)];
            const float a = phase[i] + speed[i] * t;
            it.instance.position[0] = std::cos(a) * radius[i];
            it.instance.position[2] = std::sin(a) * radius[i];
            it.instance.yaw = -a;
            // rows of 3x4 matrices: legs still, body and head sway (a walk's rocking)
            float* p = &sc.palettes[static_cast<size_t>(i) * 36];
            const float sway = 0.12f * std::sin(t * 7.0f + phase[i]);
            for (int b = 0; b < 3; ++b) {
                float* m = p + b * 12;
                std::fill(m, m + 12, 0.0f);
                m[0] = m[5] = m[10] = 1.0f;
                m[3] = sway * static_cast<float>(b);  // x offset grows towards the head
            }
            it.bones = p;
        }
    };
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 12; ++i) {  // street lamps around the square, all shadowed
        const float a = static_cast<float>(i) / 12.0f * 6.28318f;
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = i % 3 == 0 ? LightType::Spot : LightType::Point;
        l.position = {std::cos(a) * 16.0f, 4.5f, std::sin(a) * 16.0f};
        l.direction = {0, -1, 0};
        l.outerAngle = 0.9f;
        l.intensity = 3.0f * kLumens;
        l.range = 12.0f;
        l.castShadows = true;
        s.view.lighting.lights.push_back(l);
    }
    return s;
}

// Overdraw under many lights, the case deferred lighting is for: 24 walls that fill the picture, drawn back to
// front (every one of them is visible when it is drawn), 256 point lights among them, no depth prepass.
Scene layersScene() {
    Scene s;
    s.name = "layers";
    camera(s.view, {0, 6, 30}, {0, 6, 0}, 500.0f);
    gameLook(s.view.environment);
    s.view.lighting.sunIntensity = 20000.0f;
    s.items.push_back(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.6f, 0.6f, 0.6f));
    Rng rng;
    for (int i = 0; i < 24; ++i)
        s.items.push_back(box({0, -10, -28.0f + 2.0f * static_cast<float>(i)}, {120, 60, 0.2f}, rng.range(0.3f, 0.9f), rng.range(0.3f, 0.9f), rng.range(0.3f, 0.9f)));
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 256; ++i) {
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = LightType::Point;
        l.position = {rng.range(-25, 25), rng.range(0, 16), rng.range(-28, 20)};
        l.color[0] = rng.range(0.3f, 1);
        l.color[1] = rng.range(0.3f, 1);
        l.color[2] = rng.range(0.3f, 1);
        l.intensity = 0.5f * kLumens;
        l.range = rng.range(4, 8);
        s.view.lighting.lights.push_back(l);
    }
    return s;
}

// The sun of a "moving sun" scene at time t: once around the sky per cycle.
Vec3 movingSun(float t, float cycle) {
    const float a = 6.28318f * t / cycle;
    const float elevation = (15.0f + 25.0f * (1.0f - std::cos(2.0f * a))) * 3.14159265f / 180.0f;  // 15..65 degrees, twice per cycle
    return normalize(Vec3{std::cos(a) * std::cos(elevation), std::sin(elevation), std::sin(a) * std::cos(elevation)});
}
