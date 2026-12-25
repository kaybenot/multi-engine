// Modeler (package me.modeler): documents, compiling, undo, menus, the inspector, the importer
// of .polymesh files and the operations behind the buttons.
#include <algorithm>
#include <cmath>
#include <fstream>

#include "Modeler.h"
#include "MeshUnwrap.h"
#include "me/assets/MeshLods.h"
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/PhysicsComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

using namespace me::modeler;

namespace {

constexpr uint32_t rgb(uint32_t r, uint32_t g, uint32_t b) { return r | (g << 8) | (b << 16) | 0xFF000000u; }

std::string idHex(uint64_t id) { return AssetDatabase::idToString(id); }

bool isPolyMeshFile(const fs::path& file) {
    std::string ext = pathToUtf8(file.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".polymesh";
}

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& ext) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + ext);
    for (int i = 2; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + ext);
    return p;
}

// File-name-safe version of a name.
std::string safeName(std::string s) {
    for (char& c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s.empty() ? std::string("Mesh") : s;
}

}  // namespace

const std::vector<PaletteColor>& grayboxPalette() {
    static const std::vector<PaletteColor> colors = {
        {TR_NOOP("Floor"), rgb(154, 157, 163)},     {TR_NOOP("Wall"), rgb(194, 188, 185)},    {TR_NOOP("Structure"), rgb(123, 127, 135)},
        {TR_NOOP("Interactive"), rgb(217, 130, 59)}, {TR_NOOP("Path"), rgb(76, 134, 201)},     {TR_NOOP("Hazard"), rgb(201, 178, 59)},
        {TR_NOOP("Nature"), rgb(98, 160, 96)},       {TR_NOOP("Dark"), rgb(72, 75, 82)},       {TR_NOOP("White"), rgb(236, 236, 236)},
        {TR_NOOP("Red"), rgb(196, 72, 64)},
    };
    return colors;
}

Mat4 transformMatrix(const Transform& t) {
    float r[3][3];
    rotationMatrix(t.rotation, r);
    const float s[3] = {t.scale.x, t.scale.y, t.scale.z};
    Mat4 m = Mat4::identity();
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row) m.m[col][row] = r[row][col] * s[col];
    m.m[3][0] = t.position.x;
    m.m[3][1] = t.position.y;
    m.m[3][2] = t.position.z;
    return m;
}

Vec3 transformPoint(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0], m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1],
            m.m[0][2] * p.x + m.m[1][2] * p.y + m.m[2][2] * p.z + m.m[3][2]};
}

Vec3 transformVector(const Mat4& m, Vec3 v) {
    return {m.m[0][0] * v.x + m.m[1][0] * v.y + m.m[2][0] * v.z, m.m[0][1] * v.x + m.m[1][1] * v.y + m.m[2][1] * v.z,
            m.m[0][2] * v.x + m.m[1][2] * v.y + m.m[2][2] * v.z};
}

// ============================================================================ lifecycle

void ModelerEditor::attach(EditorContext& context) {
    EditorPackage::attach(context);
    // sensible sizes for a click without dragging (and the Modeler window's fields)
    for (size_t i = 0; i < static_cast<size_t>(ShapeKind::Count); ++i) {
        ShapeParams& s = defaults_[i];
        s.kind = static_cast<ShapeKind>(i);
        s.color = grayboxPalette()[1].color;
    }
    shapeDefaults(ShapeKind::Box).size = {2, 2, 2};
    shapeDefaults(ShapeKind::Plane).size = {4, 0, 4};
    shapeDefaults(ShapeKind::Plane).color = grayboxPalette()[0].color;
    shapeDefaults(ShapeKind::Cylinder).size = {1, 3, 1};
    shapeDefaults(ShapeKind::Cylinder).sides = 16;
    shapeDefaults(ShapeKind::Cone).size = {2, 2, 2};
    shapeDefaults(ShapeKind::Sphere).size = {2, 2, 2};
    shapeDefaults(ShapeKind::Sphere).sides = 24;
    shapeDefaults(ShapeKind::Sphere).rings = 12;
    shapeDefaults(ShapeKind::Stairs).size = {2, 2, 4};
    shapeDefaults(ShapeKind::Stairs).steps = 8;
    shapeDefaults(ShapeKind::Ramp).size = {2, 1, 4};
    shapeDefaults(ShapeKind::Arch).size = {4, 4, 1};
    shapeDefaults(ShapeKind::Arch).thickness = 0.75f;
    shapeDefaults(ShapeKind::Arch).sides = 12;
    shapeDefaults(ShapeKind::Door).size = {4, 3, 0.25f};
    shapeDefaults(ShapeKind::Door).opening = {1.2f, 2.2f};
    shapeDefaults(ShapeKind::Pipe).size = {2, 3, 2};
    shapeDefaults(ShapeKind::Pipe).thickness = 0.25f;
    shapeDefaults(ShapeKind::Torus).size = {3, 1, 3};
    shapeDefaults(ShapeKind::Torus).thickness = 0.4f;
    shapeDefaults(ShapeKind::Torus).rings = 12;
    shapeDefaults(ShapeKind::Torus).sides = 24;
    shapeDefaults(ShapeKind::Prism).size = {2, 2, 2};

    const nlohmann::json& s = context_->packageSettings(kModelerId);
    if (s.is_object()) {
        settings_.grid = std::clamp(s.value("grid", settings_.grid), 0.01f, 100.0f);
        settings_.height = std::clamp(s.value("height", settings_.height), 0.01f, 100.0f);
        settings_.angle = std::clamp(s.value("angle", settings_.angle), 1.0f, 90.0f);
        settings_.snap = s.value("snap", settings_.snap);
        settings_.snapToPoints = s.value("snapToPoints", settings_.snapToPoints);
        settings_.collider = s.value("collider", settings_.collider);
        settings_.wireframe = s.value("wireframe", settings_.wireframe);
        settings_.xray = s.value("xray", settings_.xray);
        settings_.palette = std::clamp(s.value("palette", settings_.palette), 0, static_cast<int>(grayboxPalette().size()) - 1);
    }
    // meshes being modeled follow undo / redo of the scene
    registerUndo();
}

void ModelerEditor::detach() {
    endEdit();
    context_->removeUndoParticipant(kModelerId);
    docs_.clear();
    touched_.clear();
}

void ModelerEditor::saveSettings() {
    nlohmann::json& s = context_->packageSettings(kModelerId);
    if (!s.is_object()) s = nlohmann::json::object();
    s["grid"] = settings_.grid;
    s["height"] = settings_.height;
    s["angle"] = settings_.angle;
    s["snap"] = settings_.snap;
    s["snapToPoints"] = settings_.snapToPoints;
    s["collider"] = settings_.collider;
    s["wireframe"] = settings_.wireframe;
    s["xray"] = settings_.xray;
    s["palette"] = settings_.palette;
    context_->saveEditorSettings();
}

void ModelerEditor::update(float) {
    // the edited entity went away (deleted, undone, another scene): back to object mode
    if (editEntity_ != kInvalidEntity) {
        World& world = context_->editWorld();
        if (context_->playSession() || !world.alive(editEntity_) || meshOf(editEntity_) != editAsset_) endEdit();
    }
    syncPalette();  // the palette shows the tool the modeler is in (changed by keys, windows, AI tools)
}

void ModelerEditor::onEvent(EditorEvent event) {
    if (event == EditorEvent::SceneOpened) {
        endEdit();
        tool_ = Tool::Select;
        draw_ = {};
    }
    if (event == EditorEvent::FilesChanged) {
        // files changed outside (git): documents reload when used
        for (auto it = docs_.begin(); it != docs_.end();) {
            std::error_code ec;
            const auto stamp = fs::last_write_time(it->second.file, ec);
            if (ec || stamp != it->second.stamp) {
                if (it->first == editAsset_) {
                    ++it;
                    continue;
                }
                touched_.erase(it->first);
                it = docs_.erase(it);
            } else {
                ++it;
            }
        }
    }
}

void ModelerEditor::onPlayStarted() {
    endEdit();
    tool_ = Tool::Select;
    draw_ = {};
}

// ============================================================================ documents

bool ModelerEditor::isPolyMesh(AssetId id) const {
    if (!id) return false;
    const AssetInfo* info = context_->assets().find(id);
    return info && isPolyMeshFile(info->path);
}

ModelerEditor::Doc* ModelerEditor::doc(AssetId id) {
    if (!id) return nullptr;
    auto it = docs_.find(id);
    if (it != docs_.end()) return &it->second;
    const AssetInfo* info = context_->assets().find(id);
    if (!info || !isPolyMeshFile(info->path)) return nullptr;
    Doc d;
    d.id = id;
    d.file = info->path;
    std::string error;
    if (!readPolyMesh(d.file, d.mesh, &error)) {
        logError("modeler: {}", error);
        return nullptr;
    }
    d.json = modeler::toJson(d.mesh).dump();
    std::error_code ec;
    d.stamp = fs::last_write_time(d.file, ec);
    return &docs_.emplace(id, std::move(d)).first->second;
}

AssetId ModelerEditor::modelOf(EntityId e) const {
    World& world = context_->editWorld();
    const ComponentId modelId = world.registry().idOf(kModelName);
    if (modelId == kInvalidComponent || !world.alive(e)) return 0;
    const auto* model = static_cast<const Model*>(world.get(modelId, e));
    return model ? model->mesh : 0;
}

AssetId ModelerEditor::meshOf(EntityId e) const {
    const AssetId id = modelOf(e);
    return isPolyMesh(id) ? id : 0;
}

void ModelerEditor::touch(AssetId id) {
    if (!doc(id) || touched_.count(id)) return;
    touched_.insert(id);
    // the undo step before this change must know the mesh as it is now
    registerUndo();
}

void ModelerEditor::registerUndo() {
    context_->addUndoParticipant(
        kModelerId,
        [this] {
            nlohmann::json all = nlohmann::json::object();
            for (AssetId t : touched_) {
                auto it = docs_.find(t);
                if (it != docs_.end()) all[idHex(t)] = it->second.json;
            }
            return all;
        },
        [this](const nlohmann::json& state) { restoreUndo(state); });
}

void ModelerEditor::restoreUndo(const nlohmann::json& state) {
    if (!state.is_object()) return;
    if (modal_.op != ModalOp::None) {
        modal_ = {};
        context_->holdUndoStep(false);
    }
    restoring_ = true;
    for (auto it = state.begin(); it != state.end(); ++it) {
        const AssetId id = AssetDatabase::idFromString(it.key());
        Doc* d = doc(id);
        if (!d || !it.value().is_string() || d->json == it.value().get<std::string>()) continue;
        PolyMesh m;
        if (!modeler::fromJson(nlohmann::json::parse(it.value().get<std::string>(), nullptr, false), m)) continue;
        d->mesh = std::move(m);
        store(id, true);
    }
    restoring_ = false;
    if (PolyMesh* em = editMesh()) sel_.validate(*em);
    last_ = {};
}

bool ModelerEditor::compileFiles(AssetDatabase& assets, AssetId id, const PolyMesh& mesh, bool collision) {
    std::string error;
    MeshData data = modeler::compile(mesh);
    if (data.indices.empty()) {
        // an empty mesh draws as the placeholder cube: keep one tiny triangle off the file instead
        std::error_code ec;
        fs::remove(assets.importedPath(id, ".mesh"), ec);
        fs::remove(assets.importedPath(id, ".col"), ec);
        return true;
    }
    if (collision) {  // (not while the mesh is being dragged)
        if (const AssetInfo* info = assets.find(id))
            if (!unwrapMesh(data, readUnwrapSettings(info->path), &error)) logWarn("modeler: {}: no places in a lightmap: {}", info->relative, error);
        buildMeshTangents(data);
        buildMeshLods(data);
    }
    if (!writeMesh(assets.importedPath(id, ".mesh"), data, &error)) {
        logError("modeler: {}", error);
        return false;
    }
    if (collision) {
        CollisionMesh col;
        modeler::compileCollision(mesh, col.vertices, col.indices);
        if (!writeCollisionMesh(assets.importedPath(id, ".col"), col, &error)) logError("modeler: {}", error);
    }
    return true;
}

bool ModelerEditor::compile(AssetId id, const PolyMesh& mesh, bool collision) {
    const bool ok = compileFiles(context_->assets(), id, mesh, collision);
    context_->renderer().invalidateMesh(id);
    return ok;
}

void ModelerEditor::store(AssetId id, bool final) {
    Doc* d = doc(id);
    if (!d) return;
    if (!final) {
        const auto now = std::chrono::steady_clock::now();
        if (now - lastLive_ < std::chrono::milliseconds(33)) {
            liveDirty_ = true;
            return;
        }
        lastLive_ = now;
        liveDirty_ = false;
        compile(id, d->mesh, false);
        return;
    }
    liveDirty_ = false;
    touched_.insert(id);
    std::string error;
    if (!writePolyMesh(d->file, d->mesh, &error)) logError("modeler: {}", error);
    std::error_code ec;
    d->stamp = fs::last_write_time(d->file, ec);
    compile(id, d->mesh, true);  // after the source: the importer sees it up to date
    d->json = modeler::toJson(d->mesh).dump();
    if (!restoring_) context_->markSceneChanged();
}

fs::path ModelerEditor::grayboxFolder() const {
    const fs::path scene = context_->sceneFile();
    const std::string stem = scene.empty() ? std::string("Untitled") : pathToUtf8(scene.stem());
    return context_->assets().assetsDir() / "Models" / "Graybox" / pathFromUtf8(stem);
}

AssetId ModelerEditor::createMeshAsset(const PolyMesh& mesh, const std::string& name, const fs::path& folder) {
    const fs::path dir = folder.empty() ? grayboxFolder() : folder;
    const fs::path file = uniqueFile(dir, safeName(name), ".polymesh");
    std::string error;
    if (!writePolyMesh(file, mesh, &error)) {
        logError("modeler: {}", error);
        return 0;
    }
    const AssetId id = context_->assets().ensure(file);
    if (!id) return 0;
    Doc d;
    d.id = id;
    d.file = file;
    d.mesh = mesh;
    d.json = modeler::toJson(mesh).dump();
    std::error_code ec;
    d.stamp = fs::last_write_time(file, ec);
    docs_[id] = std::move(d);
    compile(id, mesh, true);
    return id;
}

std::vector<AssetId> ModelerEditor::importAssets(AssetDatabase& assets, bool force) {
    std::vector<AssetId> changed = importAssetsWork(assets, force);
    assetsImported(changed);
    return changed;
}

void ModelerEditor::assetsImported(const std::vector<AssetId>& changed) {
    for (AssetId id : changed) context_->renderer().invalidateMesh(id);
}

std::vector<AssetId> ModelerEditor::importAssetsWork(AssetDatabase& assets, bool force) {
    std::vector<AssetId> changed;
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::Model || !isPolyMeshFile(info->path)) continue;
        std::error_code ec;
        const fs::path mesh = assets.importedPath(info->id, ".mesh"), col = assets.importedPath(info->id, ".col");
        bool outdated = force || !fs::exists(mesh, ec) || !fs::exists(col, ec) || meshFileVersion(mesh) < kMeshFileVersion;
        if (!outdated) {
            const auto built = fs::last_write_time(mesh, ec);
            outdated = fs::last_write_time(info->path, ec) > built;
        }
        if (!outdated) continue;
        PolyMesh m;
        std::string error;
        if (!readPolyMesh(info->path, m, &error)) {
            logError("import: {}: {}", info->relative, error);
            continue;
        }
        // a changed file (git pull, another editor) replaces what is open
        if (auto it = docs_.find(info->id); it != docs_.end() && info->id != editAsset_) docs_.erase(it);
        if (compileFiles(assets, info->id, m, true)) {
            logInfo("import: {} ({} faces)", info->relative, m.faces.size());
            changed.push_back(info->id);
        }
    }
    return changed;
}

bool ModelerEditor::importsFile(const fs::path& file) const { return isPolyMeshFile(file); }

// ============================================================================ entities

Mat4 ModelerEditor::entityMatrix(EntityId e) const {
    World& world = context_->editWorld();
    const Transform* t = world.alive(e) ? world.get<Transform>(e) : nullptr;
    return t ? transformMatrix(*t) : Mat4::identity();
}

void ModelerEditor::addMeshCollider(EntityId e) {
    World& world = context_->editWorld();
    const ComponentId colliderId = world.registry().idOf(kColliderName);
    if (colliderId == kInvalidComponent) return;  // physics is switched off
    auto* c = static_cast<Collider*>(world.add(colliderId, e));
    if (!c) return;
    *c = Collider{};
    c->shape = static_cast<uint32_t>(ColliderShape::Mesh);
    c->mesh = 0;  // the entity's Model
    c->center = {};
}

EntityId ModelerEditor::createGraybox(const PolyMesh& mesh, const std::string& name, Vec3 position, float yaw) {
    if (context_->playSession()) return kInvalidEntity;
    const AssetId id = createMeshAsset(mesh, name);
    if (!id) return kInvalidEntity;
    touch(id);
    const EntityId e = context_->createEntity(name.c_str());
    if (e == kInvalidEntity) return e;
    World& world = context_->editWorld();
    if (Transform* t = world.get<Transform>(e)) {
        t->position = position;
        t->rotation = quatFromYawPitchRoll(yaw);
    }
    const ComponentId modelId = world.registry().idOf(kModelName);
    if (modelId != kInvalidComponent)
        if (auto* model = static_cast<Model*>(world.add(modelId, e))) {
            *model = Model{};
            model->mesh = id;
        }
    if (settings_.collider) addMeshCollider(e);
    // level geometry: never replicated, every process loads it from the scene (Static); a shape that
    // has to move (a door, a platform) gets it removed in the inspector
    if (const ComponentId staticId = world.registry().idOf("MultiEngine.Static"); staticId != kInvalidComponent) world.add(staticId, e);
    context_->markSceneChanged();
    context_->selectEntity(e);
    return e;
}

std::vector<EntityId> ModelerEditor::grayboxEntities() const {
    std::vector<EntityId> out;
    World& world = context_->editWorld();
    const ComponentId modelId = world.registry().idOf(kModelName);
    if (modelId == kInvalidComponent) return out;
    for (EntityId e : world.entitiesWith(modelId))
        if (meshOf(e)) out.push_back(e);
    return out;
}

PolyMesh* ModelerEditor::editMesh() {
    if (!editAsset_) return nullptr;
    Doc* d = doc(editAsset_);
    return d ? &d->mesh : nullptr;
}

bool ModelerEditor::beginEdit(EntityId e, ElementMode mode) {
    if (context_->playSession() || mode == ElementMode::Object) return false;
    AssetId id = meshOf(e);
    if (!id) return false;
    // shared with other entities: this one gets its own copy (editing it must not change the others)
    World& world = context_->editWorld();
    const ComponentId modelId = world.registry().idOf(kModelName);
    bool shared = false;
    for (EntityId other : world.entitiesWith(modelId))
        if (other != e && modelOf(other) == id) shared = true;
    if (shared) {
        opMakeUnique(e);
        id = meshOf(e);
        if (!id) return false;
    }
    if (editEntity_ != e) {
        sel_.clear();
        last_ = {};
    }
    editEntity_ = e;
    editAsset_ = id;
    mode_ = mode;
    touch(id);
    if (tool_ != Tool::Select && tool_ != Tool::Knife && tool_ != Tool::LoopCut && tool_ != Tool::Paint) tool_ = Tool::Select;
    draw_ = {};
    context_->selectEntity(e);
    return true;
}

void ModelerEditor::endEdit() {
    if (modal_.op != ModalOp::None) {
        if (PolyMesh* m = editMesh()) {
            *m = modal_.before;
            store(editAsset_, true);
        }
        modal_ = {};
    }
    if (liveDirty_ && editAsset_) store(editAsset_, true);
    mode_ = ElementMode::Object;
    editEntity_ = kInvalidEntity;
    editAsset_ = 0;
    sel_.clear();
    hover_ = {};
    knife_ = {};
    marquee_ = false;
    if (tool_ == Tool::Knife || tool_ == Tool::LoopCut) tool_ = Tool::Select;
}

void ModelerEditor::setMode(ElementMode mode) {
    if (mode == ElementMode::Object) {
        endEdit();
        return;
    }
    if (editing()) {
        // keep what is selected, as the new kind of element
        PolyMesh* m = editMesh();
        if (m && mode != mode_) {
            const std::set<uint32_t> pts = sel_.touchedPoints(*m);
            Selection next;
            if (mode == ElementMode::Vertex) next.points = pts;
            else if (mode == ElementMode::Edge) {
                for (EdgeKey e : allEdges(*m))
                    if (pts.count(edgeA(e)) && pts.count(edgeB(e))) next.edges.insert(e);
            } else {
                for (uint32_t f = 0; f < m->faces.size(); ++f) {
                    bool all = true;
                    for (uint32_t p : m->faces[f].v) all &= pts.count(p) != 0;
                    if (all) next.faces.insert(f);
                }
            }
            sel_ = std::move(next);
        }
        mode_ = mode;
        if (tool_ == Tool::LoopCut && mode == ElementMode::Vertex) tool_ = Tool::Select;
        return;
    }
    const EntityId e = context_->selectedEntity();
    if (meshOf(e)) beginEdit(e, mode);
    else if (const AssetId model = modelOf(e); model && context_->assets().find(model)) openConvert(model, e);
}

void ModelerEditor::apply(const char* name, const std::function<Selection(PolyMesh&)>& op) {
    PolyMesh* m = editMesh();
    if (!m) return;
    touch(editAsset_);
    const PolyMesh before = *m;
    Selection next = op(*m);
    if (m->faces.empty() && !before.faces.empty() && std::string(name) != "Delete") {
        *m = before;  // never leave nothing behind by accident
        return;
    }
    m->shape.reset();  // edited by hand: no longer a parametric shape
    sel_ = std::move(next);
    sel_.validate(*m);
    store(editAsset_, true);
    history_.push_back(name);
    if (history_.size() > 40) history_.erase(history_.begin());
}

void ModelerEditor::rerunLastOp() {
    if (last_.kind == LastOp::None || !last_.mesh) return;
    Doc* d = doc(last_.mesh);
    if (!d) return;
    PolyMesh m = last_.before;
    Selection s;
    switch (last_.kind) {
        case LastOp::Extrude: s = extrudeFaces(m, last_.selectionBefore.faces, last_.amount, last_.individual); break;
        case LastOp::ExtrudeEdges: s = extrudeEdges(m, last_.selectionBefore.edges, last_.amount); break;
        case LastOp::Inset: s = insetFaces(m, last_.selectionBefore.faces, last_.amount, last_.individual); break;
        case LastOp::Bevel: s = bevelEdges(m, last_.selectionBefore.edges, last_.amount); break;
        case LastOp::LoopCut: s = loopCut(m, last_.edge, last_.amount, last_.count); break;
        case LastOp::Mirror: mirror(m, last_.axis, 0.0f, true); break;
        default: return;
    }
    d->mesh = std::move(m);
    d->mesh.shape.reset();
    if (last_.mesh == editAsset_) {
        sel_ = std::move(s);
        sel_.validate(d->mesh);
    }
    store(last_.mesh, true);
}

// ============================================================================ operations

void ModelerEditor::startModal(ModalOp op) {
    PolyMesh* m = editMesh();
    if (!m || modal_.op != ModalOp::None) return;
    if ((op == ModalOp::Extrude || op == ModalOp::Inset) && mode_ == ElementMode::Face && sel_.faces.empty()) return;
    if (op == ModalOp::Extrude && mode_ == ElementMode::Edge && sel_.edges.empty()) return;
    if (op == ModalOp::Bevel && sel_.edges.empty()) return;
    touch(editAsset_);
    modal_ = {};
    modal_.op = op;
    modal_.before = *m;
    modal_.selBefore = sel_;
    modal_.start = ImGui::GetMousePos();
    // where the amount is measured: the selection's center, along its normal
    const Mat4 world = entityMatrix(editEntity_);
    const std::set<uint32_t> pts = sel_.touchedPoints(*m);
    Vec3 c{};
    for (uint32_t p : pts) c = c + m->points[p];
    if (!pts.empty()) c = c * (1.0f / static_cast<float>(pts.size()));
    Vec3 n{};
    for (uint32_t f : sel_.faces) n = n + faceNormal(*m, m->faces[f]);
    if (lengthSq(n) < 1e-8f) n = {0, 1, 0};
    modal_.pivot = transformPoint(world, c);
    modal_.axis = normalize(transformVector(world, normalize(n)));
    context_->holdUndoStep(true);
}

void ModelerEditor::opExtrude(float distance) {
    PolyMesh* m = editMesh();
    if (!m) return;
    LastOp op;
    op.mesh = editAsset_;
    op.before = *m;
    op.selectionBefore = sel_;
    op.amount = distance;
    if (mode_ == ElementMode::Edge) {
        op.kind = LastOp::ExtrudeEdges;
        apply("Extrude edges", [&](PolyMesh& mesh) { return extrudeEdges(mesh, op.selectionBefore.edges, distance); });
    } else {
        op.kind = LastOp::Extrude;
        apply("Extrude", [&](PolyMesh& mesh) { return extrudeFaces(mesh, op.selectionBefore.faces, distance, false); });
    }
    last_ = std::move(op);
}

void ModelerEditor::opInset(float amount) {
    PolyMesh* m = editMesh();
    if (!m || sel_.faces.empty()) return;
    LastOp op;
    op.kind = LastOp::Inset;
    op.mesh = editAsset_;
    op.before = *m;
    op.selectionBefore = sel_;
    op.amount = amount;
    apply("Inset", [&](PolyMesh& mesh) { return insetFaces(mesh, op.selectionBefore.faces, amount, false); });
    last_ = std::move(op);
}

void ModelerEditor::opBevel(float width) {
    PolyMesh* m = editMesh();
    if (!m) return;
    std::set<EdgeKey> edges = sel_.edges;
    if (edges.empty() && !sel_.faces.empty())  // faces: their edges
        for (uint32_t f : sel_.faces) {
            const Face& face = m->faces[f];
            for (size_t c = 0; c < face.v.size(); ++c) edges.insert(edgeKey(face.v[c], face.v[(c + 1) % face.v.size()]));
        }
    if (edges.empty()) return;
    LastOp op;
    op.kind = LastOp::Bevel;
    op.mesh = editAsset_;
    op.before = *m;
    op.selectionBefore = sel_;
    op.selectionBefore.edges = edges;
    op.amount = width;
    apply("Bevel", [&](PolyMesh& mesh) { return bevelEdges(mesh, edges, width); });
    last_ = std::move(op);
}

void ModelerEditor::opSubdivide() {
    if (sel_.faces.empty()) return;
    const auto faces = sel_.faces;
    apply("Subdivide", [&](PolyMesh& m) { return subdivideFaces(m, faces); });
}
void ModelerEditor::opTriangulate() {
    if (sel_.faces.empty()) return;
    const auto faces = sel_.faces;
    apply("Triangulate", [&](PolyMesh& m) { return triangulateFaces(m, faces); });
}
void ModelerEditor::opFlip() {
    PolyMesh* m = editMesh();
    if (!m) return;
    std::set<uint32_t> faces = sel_.faces;
    if (faces.empty())
        for (uint32_t i = 0; i < m->faces.size(); ++i) faces.insert(i);
    apply("Flip normals", [&](PolyMesh& mesh) {
        Selection s = flipFaces(mesh, faces);
        if (sel_.faces.empty()) s.clear();
        return s;
    });
}
void ModelerEditor::opMerge() {
    if (sel_.faces.size() < 2) return;
    const auto faces = sel_.faces;
    apply("Merge faces", [&](PolyMesh& m) { return mergeFaces(m, faces); });
}

void ModelerEditor::opDetach(bool toNewObject) {
    PolyMesh* m = editMesh();
    if (!m || sel_.faces.empty()) return;
    if (!toNewObject) {
        const auto faces = sel_.faces;
        apply("Detach", [&](PolyMesh& mesh) { return detachFaces(mesh, faces); });
        return;
    }
    if (sel_.faces.size() >= m->faces.size()) return;
    // the faces become a new object at the same place
    touch(editAsset_);
    const auto faces = sel_.faces;
    PolyMesh part = extractFaces(*m, faces);
    m->shape.reset();
    sel_.clear();
    store(editAsset_, true);
    World& world = context_->editWorld();
    const Transform t = world.get<Transform>(editEntity_) ? *world.get<Transform>(editEntity_) : Transform{};
    const EntityId keep = editEntity_;
    const EntityId e = createGraybox(part, "Detached", t.position, 0.0f);
    if (e != kInvalidEntity)
        if (Transform* nt = world.get<Transform>(e)) *nt = t;
    context_->selectEntity(keep);
    history_.push_back("Detach to object");
}

void ModelerEditor::opDelete() {
    PolyMesh* m = editMesh();
    if (!m) return;
    if (mode_ == ElementMode::Face && !sel_.faces.empty()) {
        const auto faces = sel_.faces;
        apply("Delete", [&](PolyMesh& mesh) { return deleteFaces(mesh, faces); });
    } else if (mode_ == ElementMode::Edge && !sel_.edges.empty()) {
        const auto edges = sel_.edges;
        apply("Delete", [&](PolyMesh& mesh) { return deleteEdges(mesh, edges); });
    } else if (mode_ == ElementMode::Vertex && !sel_.points.empty()) {
        const auto pts = sel_.points;
        apply("Delete", [&](PolyMesh& mesh) { return deletePoints(mesh, pts); });
    }
}

void ModelerEditor::opDissolve() {
    if (sel_.edges.empty()) return;
    const auto edges = sel_.edges;
    apply("Dissolve edges", [&](PolyMesh& m) { return dissolveEdges(m, edges); });
}
void ModelerEditor::opWeld() {
    if (sel_.points.size() < 2) return;
    const auto pts = sel_.points;
    const float d = std::max(settings_.grid * 0.25f, 0.001f);
    apply("Weld", [&](PolyMesh& m) { return weldPoints(m, pts, d); });
}
void ModelerEditor::opCollapse() {
    PolyMesh* m = editMesh();
    if (!m) return;
    const auto pts = sel_.touchedPoints(*m);
    if (pts.size() < 2) return;
    apply("Collapse", [&](PolyMesh& mesh) { return collapsePoints(mesh, pts); });
}
void ModelerEditor::opBridge() {
    if (sel_.edges.size() != 2) return;
    const EdgeKey a = *sel_.edges.begin(), b = *std::next(sel_.edges.begin());
    apply("Bridge", [&](PolyMesh& m) { return bridgeEdges(m, a, b); });
}
void ModelerEditor::opFill() {
    const Selection at = sel_;
    apply("Fill hole", [&](PolyMesh& m) { return fillHoles(m, at); });
}
void ModelerEditor::opConnect() {
    const Selection at = sel_;
    if (at.points.size() < 2 && at.edges.size() < 2) return;
    apply("Connect", [&](PolyMesh& m) {
        Selection s = connect(m, at);
        if (mode_ == ElementMode::Vertex) {
            Selection p;
            for (EdgeKey e : s.edges) p.points.insert(edgeA(e)), p.points.insert(edgeB(e));
            return p;
        }
        return s;
    });
}

void ModelerEditor::opSelectAll() {
    PolyMesh* m = editMesh();
    if (!m) return;
    const bool all = (mode_ == ElementMode::Face && sel_.faces.size() == m->faces.size()) ||
                     (mode_ == ElementMode::Vertex && sel_.points.size() == m->points.size());
    sel_.clear();
    if (all) return;  // a second Ctrl+A clears
    if (mode_ == ElementMode::Face)
        for (uint32_t i = 0; i < m->faces.size(); ++i) sel_.faces.insert(i);
    else if (mode_ == ElementMode::Vertex)
        for (uint32_t i = 0; i < m->points.size(); ++i) sel_.points.insert(i);
    else
        for (EdgeKey e : allEdges(*m)) sel_.edges.insert(e);
}

void ModelerEditor::opSelectLoop(bool ring) {
    PolyMesh* m = editMesh();
    if (!m || sel_.edges.empty()) return;
    std::set<EdgeKey> out;
    for (EdgeKey e : sel_.edges) {
        const auto add = ring ? edgeRing(*m, e) : edgeLoop(*m, e);
        out.insert(add.begin(), add.end());
    }
    sel_.edges = std::move(out);
}

void ModelerEditor::opGrow(bool grow) {
    PolyMesh* m = editMesh();
    if (!m) return;
    sel_ = grow ? growSelection(*m, sel_, mode_) : shrinkSelection(*m, sel_, mode_);
}

void ModelerEditor::opSelectSimilar() {
    PolyMesh* m = editMesh();
    if (!m || sel_.faces.empty()) return;
    sel_.faces = similarFaces(*m, sel_.faces);
}

void ModelerEditor::opPaint(uint32_t color, uint64_t material) {
    PolyMesh* m = editMesh();
    if (m && !sel_.faces.empty()) {
        const auto faces = sel_.faces;
        apply("Paint", [&](PolyMesh& mesh) {
            for (uint32_t f : faces) {
                mesh.faces[f].color = color;
                mesh.faces[f].material = material;
            }
            Selection s;
            s.faces = faces;
            return s;
        });
        return;
    }
    // object mode: every face of the selected graybox objects
    for (EntityId e : context_->selectedEntities()) {
        const AssetId id = meshOf(e);
        Doc* d = doc(id);
        if (!d) continue;
        touch(id);
        for (Face& f : d->mesh.faces) {
            f.color = color;
            f.material = material;
        }
        if (d->mesh.shape) d->mesh.shape->color = color;
        store(id, true);
    }
}

void ModelerEditor::opUv(UvMode uvMode, float scale, float rotation) {
    PolyMesh* m = editMesh();
    if (!m) return;
    std::set<uint32_t> faces = sel_.faces;
    if (faces.empty())
        for (uint32_t i = 0; i < m->faces.size(); ++i) faces.insert(i);
    apply("UV", [&](PolyMesh& mesh) {
        for (uint32_t f : faces) {
            Face& face = mesh.faces[f];
            if (uvMode != UvMode::Manual || face.uv.size() == face.v.size()) face.uvMode = uvMode;
            face.uvScale = std::max(scale, 0.001f);
            face.uvRotation = rotation;
        }
        Selection s = sel_;
        return s;
    });
}

void ModelerEditor::opPivot(int where) {
    PolyMesh* m = editMesh();
    World& world = context_->editWorld();
    const EntityId e = editing() ? editEntity_ : context_->selectedEntity();
    const AssetId id = editing() ? editAsset_ : meshOf(e);
    Doc* d = doc(id);
    Transform* t = world.alive(e) ? world.get<Transform>(e) : nullptr;
    if (!d || !t) return;
    (void)m;
    touch(id);
    // the new pivot in the mesh's space
    Vec3 pivot{};
    Vec3 mn, mx;
    bounds(d->mesh, mn, mx);
    if (where == 0) {
        const std::set<uint32_t> pts = editing() && !sel_.empty() ? sel_.touchedPoints(d->mesh) : std::set<uint32_t>{};
        if (!pts.empty()) {
            for (uint32_t p : pts) pivot = pivot + d->mesh.points[p];
            pivot = pivot * (1.0f / static_cast<float>(pts.size()));
        } else {
            pivot = (mn + mx) * 0.5f;
        }
    } else if (where == 1) {
        pivot = {(mn.x + mx.x) * 0.5f, mn.y, (mn.z + mx.z) * 0.5f};
    } else {
        const Mat4 inv = inverse(transformMatrix(*t));
        pivot = transformPoint(inv, {0, 0, 0});
    }
    const Mat4 world4 = transformMatrix(*t);
    const Vec3 worldPivot = transformPoint(world4, pivot);
    translate(d->mesh, pivot * -1.0f);
    d->mesh.shape.reset();
    t->position = worldPivot;
    store(id, true);
    history_.push_back("Pivot");
}

void ModelerEditor::opMirror(int axis) {
    const EntityId e = editing() ? editEntity_ : context_->selectedEntity();
    const AssetId id = editing() ? editAsset_ : meshOf(e);
    Doc* d = doc(id);
    if (!d) return;
    touch(id);
    LastOp op;
    op.kind = LastOp::Mirror;
    op.mesh = id;
    op.before = d->mesh;
    op.axis = axis;
    mirror(d->mesh, axis, 0.0f, true);
    d->mesh.shape.reset();
    if (id == editAsset_) sel_.clear();
    store(id, true);
    last_ = std::move(op);
    history_.push_back("Mirror");
}

void ModelerEditor::opBoolean(BooleanOp kind) {
    const EntityId target = context_->selectedEntity();
    const AssetId id = meshOf(target);
    Doc* d = doc(id);
    if (!d) return;
    std::vector<EntityId> others;
    for (EntityId e : context_->selectedEntities())
        if (e != target && meshOf(e)) others.push_back(e);
    if (others.empty()) return;
    touch(id);
    const Mat4 toLocal = inverse(entityMatrix(target));
    PolyMesh result = d->mesh;
    for (EntityId o : others) {
        Doc* od = doc(meshOf(o));
        if (!od) continue;
        PolyMesh b = od->mesh;
        const Mat4 m = toLocal * entityMatrix(o);
        for (Vec3& p : b.points) p = transformPoint(m, p);
        // a mirrored transform turns faces inside out
        const float det = m.m[0][0] * (m.m[1][1] * m.m[2][2] - m.m[2][1] * m.m[1][2]) - m.m[1][0] * (m.m[0][1] * m.m[2][2] - m.m[2][1] * m.m[0][2]) +
                          m.m[2][0] * (m.m[0][1] * m.m[1][2] - m.m[1][1] * m.m[0][2]);
        if (det < 0) flipFaces(b, [&] {
            std::set<uint32_t> all;
            for (uint32_t i = 0; i < b.faces.size(); ++i) all.insert(i);
            return all;
        }());
        result = booleanOp(result, b, kind);
    }
    if (result.faces.empty() && kind != BooleanOp::Intersect) {
        logWarn("{}", tr("The boolean operation left nothing: the objects may not be closed meshes."));
        return;
    }
    d->mesh = std::move(result);
    store(id, true);
    for (EntityId o : others) context_->destroyEntity(o);
    context_->selectEntity(target);
    history_.push_back(kind == BooleanOp::Union ? "Union" : kind == BooleanOp::Subtract ? "Subtract" : "Intersect");
}

void ModelerEditor::opCombine() {
    const EntityId target = context_->selectedEntity();
    const AssetId id = meshOf(target);
    Doc* d = doc(id);
    if (!d) return;
    std::vector<EntityId> others;
    for (EntityId e : context_->selectedEntities())
        if (e != target && meshOf(e)) others.push_back(e);
    if (others.empty()) return;
    touch(id);
    const Mat4 toLocal = inverse(entityMatrix(target));
    for (EntityId o : others) {
        Doc* od = doc(meshOf(o));
        if (!od) continue;
        PolyMesh b = od->mesh;
        const Mat4 m = toLocal * entityMatrix(o);
        for (Vec3& p : b.points) p = transformPoint(m, p);
        append(d->mesh, b);
    }
    d->mesh.shape.reset();
    store(id, true);
    for (EntityId o : others) context_->destroyEntity(o);
    context_->selectEntity(target);
    history_.push_back("Combine");
}

void ModelerEditor::opMakeUnique(EntityId e) {
    const AssetId id = meshOf(e);
    Doc* d = doc(id);
    if (!d) return;
    const fs::path folder = d->file.parent_path();
    const std::string stem = pathToUtf8(d->file.stem());
    const PolyMesh copy = d->mesh;
    const AssetId fresh = createMeshAsset(copy, stem, folder);
    if (!fresh) return;
    World& world = context_->editWorld();
    const ComponentId modelId = world.registry().idOf(kModelName);
    if (auto* model = static_cast<Model*>(world.get(modelId, e))) model->mesh = fresh;
    context_->markSceneChanged();
    logInfo("{}", trf("The mesh was shared with other objects: this one now has its own copy ({}).", pathToUtf8(docs_[fresh].file.filename())));
}

void ModelerEditor::opExportObj(AssetId id) {
    Doc* d = doc(id);
    if (!d) return;
    fs::path file = d->file;
    file.replace_extension(".obj");
    // next to the project, not in Assets (it would be imported as a second model)
    const fs::path out = context_->project().root / "Exports" / file.filename();
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    std::string error;
    if (writeObj(out, d->mesh, &error)) logInfo("{}", trf("Exported {}", pathToUtf8(out)));
    else logError("modeler: {}", error);
}

void ModelerEditor::opReset(EntityId e) {
    const AssetId id = meshOf(e);
    Doc* d = doc(id);
    World& world = context_->editWorld();
    Transform* t = world.alive(e) ? world.get<Transform>(e) : nullptr;
    if (!d || !t) return;
    touch(id);
    // rotation and scale go into the points; the position stays
    Transform rs = *t;
    rs.position = {};
    const Mat4 m = transformMatrix(rs);
    for (Vec3& p : d->mesh.points) p = transformPoint(m, p);
    if (t->scale.x * t->scale.y * t->scale.z < 0)
        for (Face& f : d->mesh.faces) {
            std::reverse(f.v.begin(), f.v.end());
            std::reverse(f.uv.begin(), f.uv.end());
        }
    d->mesh.shape.reset();
    t->rotation = Quat{};
    t->scale = {1, 1, 1};
    store(id, true);
    history_.push_back("Freeze transform");
}

// ============================================================================ imported models

void ModelerEditor::openConvert(AssetId model, EntityId entity) {
    convert_ = {};
    convert_.open = true;
    convert_.source = model;
    convert_.entity = entity;
    std::error_code ec;
    convert_.skinned = fs::exists(context_->assets().importedPath(model, ".skel"), ec);
    focusWindow_ = true;
}

AssetId ModelerEditor::convertModel(AssetId model, const ConvertOptions& options, ConvertReport* report, std::string* error) {
    AssetDatabase& assets = context_->assets();
    const AssetInfo* info = assets.find(model);
    if (!info) {
        if (error) *error = "no such model";
        return 0;
    }
    MeshData mesh;
    if (!readMesh(assets.importedPath(model, ".mesh"), mesh, error)) return 0;
    if (mesh.skinned()) {
        if (error) *error = "models with a skeleton cannot be edited (their points follow bones)";
        return 0;
    }
    const PolyMesh poly = fromMeshData(mesh, options, report);
    if (poly.faces.empty()) {
        if (error) *error = "the model has no triangles";
        return 0;
    }
    return createMeshAsset(poly, pathToUtf8(info->path.stem()) + " (editable)", info->path.parent_path());
}

// ============================================================================ menus

void ModelerEditor::windows(std::vector<WindowEntry>& out) const { out.push_back({"Modeler", tr("Tools"), tr("Modeler"), nullptr, true}); }

void ModelerEditor::drawMenu(Menu menu) {
    if (menu == Menu::Gizmos) {
        if (ImGui::MenuItem(tr("Graybox wireframe"), nullptr, &settings_.wireframe)) saveSettings();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Edges of the selected graybox objects (modeler)."));
        return;
    }
    if (menu == Menu::Entity && ImGui::BeginMenu(tr("Graybox"))) {
        const ShapeKind kinds[] = {ShapeKind::Box,  ShapeKind::Cylinder, ShapeKind::Cone, ShapeKind::Sphere, ShapeKind::Plane, ShapeKind::Stairs,
                                   ShapeKind::Ramp, ShapeKind::Arch,     ShapeKind::Door, ShapeKind::Pipe,   ShapeKind::Torus};
        for (ShapeKind k : kinds) {
            if (!ImGui::MenuItem(tr(shapeName(k)))) continue;
            const PolyMesh mesh = makeShape(shapeDefaults(k));
            const EntityId e = createGraybox(mesh, shapeName(k), {}, 0.0f);
            // at the point the view looks at (createEntity put it there; keep that)
            (void)e;
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Draw shapes in the scene view..."))) context_->windowOpen("Modeler", true) = true, focusWindow_ = true;
        ImGui::EndMenu();
    }
}

std::string ModelerEditor::statusText() const {
    if (!editing()) return {};
    const char* modes[] = {"", TR_NOOP("Vertex"), TR_NOOP("Edge"), TR_NOOP("Face")};
    return trf("Modeler: {}", tr(modes[static_cast<int>(mode_)]));
}

void ModelerEditor::drawCreateMenu(const fs::path& folder) {
    if (!ImGui::BeginMenu(tr("Graybox Mesh"))) return;
    const ShapeKind kinds[] = {ShapeKind::Box,  ShapeKind::Cylinder, ShapeKind::Cone, ShapeKind::Sphere, ShapeKind::Plane, ShapeKind::Stairs,
                               ShapeKind::Ramp, ShapeKind::Arch,     ShapeKind::Door, ShapeKind::Pipe,   ShapeKind::Torus};
    for (ShapeKind k : kinds)
        if (ImGui::MenuItem(tr(shapeName(k)))) {
            const AssetId id = createMeshAsset(makeShape(shapeDefaults(k)), shapeName(k), folder);
            if (const AssetInfo* info = context_->assets().find(id)) context_->selectFile(info->path);
        }
    ImGui::EndMenu();
}

void ModelerEditor::drawFileContextMenu(const AssetInfo& asset) {
    if (asset.type != AssetType::Model) return;
    if (isPolyMeshFile(asset.path)) {
        if (ImGui::MenuItem(tr("Export OBJ (for Blender, ...)"))) opExportObj(asset.id);
        return;
    }
    if (ImGui::MenuItem(tr("Make an editable copy (.polymesh)"))) openConvert(asset.id, kInvalidEntity);
}

bool ModelerEditor::drawAssetInspector(const AssetInfo& asset) {
    if (asset.type != AssetType::Model || !isPolyMeshFile(asset.path)) {
        if (asset.type == AssetType::Model) {
            ImGui::SeparatorText(tr("Modeler"));
            ui::hint(tr("A model from a file is read-only. To change its shape, make an editable copy for the modeler."));
            if (iconTextButton(tr("Make an editable copy..."), ModelerIcon::Box)) openConvert(asset.id, kInvalidEntity);
        }
        return false;  // the importer draws its settings
    }
    Doc* d = doc(asset.id);
    ImGui::SeparatorText(tr("Graybox mesh"));
    if (!d) {
        ui::helpBox(tr("This file could not be read (see the console)."), 2);
        return true;
    }
    size_t triangles = 0;
    for (const Face& f : d->mesh.faces) triangles += f.v.size() >= 3 ? f.v.size() - 2 : 0;
    const Topology topo = buildTopology(d->mesh);
    ImGui::TextUnformatted(trf("{} faces, {} points, {} triangles", d->mesh.faces.size(), d->mesh.points.size(), triangles).c_str());
    if (d->mesh.shape) ImGui::TextDisabled("%s", trf("Shape: {} (still editable through its parameters)", tr(shapeName(d->mesh.shape->kind))).c_str());
    if (topo.boundaryEdges) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", trf("{} open edges (holes)", topo.boundaryEdges).c_str());
    if (topo.nonManifoldEdges) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", trf("{} non-manifold edges", topo.nonManifoldEdges).c_str());
    if (iconTextButton(tr("Export OBJ"), ModelerIcon::Export, tr("Writes Exports/<name>.obj in the project (for Blender and other tools)."))) opExportObj(asset.id);
    ImGui::SameLine();
    if (iconTextButton(tr("Recompile"), ModelerIcon::Grid)) compile(asset.id, d->mesh, true);
    ui::hint(tr("Edit it in the scene: select an object using it and press Tab (or pick Vertex / Edge / Face in the scene view's toolbar)."));
    return false;  // the editor still shows its size and "Place in scene" below
}

bool ModelerEditor::drawComponentExtras(World& world, EntityId e, const ComponentDesc& component) {
    if (component.name != kModelName || context_->playSession() || &world != &context_->editWorld()) return false;
    const AssetId id = modelOf(e);
    if (!id) return false;
    if (isPolyMesh(id)) {
        if (iconTextButton(editing() && editEntity_ == e ? tr("Stop editing (Tab)") : tr("Edit in the modeler (Tab)"), ModelerIcon::Face, nullptr,
                           editing() && editEntity_ == e))
            editing() && editEntity_ == e ? endEdit() : (void)beginEdit(e, ElementMode::Face);
    } else if (context_->assets().find(id)) {
        if (iconTextButton(tr("Edit a copy in the modeler..."), ModelerIcon::Box, tr("Imported models are read-only: the modeler makes an editable copy.")))
            openConvert(id, e);
    }
    return false;
}

}  // namespace me::editor
