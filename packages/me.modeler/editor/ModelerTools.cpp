// Modeler tools for AI assistants (MCP): block out a level, change shapes, cut, combine, make
// imported models editable.
#include <algorithm>
#include <cmath>

#include "Modeler.h"
#include "me/editor/EditorTools.h"
#include "me/editor/Platform.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

using namespace me::modeler;

namespace {

const char* const kKinds[] = {"box", "cylinder", "cone", "sphere", "plane", "stairs", "ramp", "arch", "door", "pipe", "torus"};
const ShapeKind kKindValues[] = {ShapeKind::Box,   ShapeKind::Cylinder, ShapeKind::Cone, ShapeKind::Sphere, ShapeKind::Plane, ShapeKind::Stairs,
                                 ShapeKind::Ramp,  ShapeKind::Arch,     ShapeKind::Door, ShapeKind::Pipe,   ShapeKind::Torus};

uint32_t parseColor(const std::string& s) {
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const PaletteColor& p : grayboxPalette()) {
        std::string n = p.name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (n == lower) return p.color;
    }
    if (s.size() == 7 && s[0] == '#') {
        const unsigned v = static_cast<unsigned>(std::strtoul(s.c_str() + 1, nullptr, 16));
        return ((v >> 16) & 255) | (((v >> 8) & 255) << 8) | ((v & 255) << 16) | 0xFF000000u;
    }
    throw ToolError("Unknown color '" + s + "': a palette name (Floor, Wall, Structure, Interactive, Path, Hazard, Nature, Dark, White, Red) or #rrggbb.");
}

nlohmann::json vec(Vec3 v) { return {std::round(v.x * 1000) / 1000, std::round(v.y * 1000) / 1000, std::round(v.z * 1000) / 1000}; }

}  // namespace

void ModelerEditor::registerTools(ToolRegistry& tools) {
    auto entityMesh = [this](const ToolArgs& args) -> std::pair<EntityId, AssetId> {
        if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
        const auto e = static_cast<EntityId>(args.integer("id"));
        if (!context_->editWorld().alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
        const AssetId id = meshOf(e);
        if (!id) throw ToolError("Entity " + std::to_string(e) + " has no modeler mesh (.polymesh). modeler_convert_model makes one from an imported model.");
        return {e, id};
    };

    tools.add({
        .name = "modeler_create_shape",
        .title = "Create a graybox shape",
        .description =
            "Blocks out level geometry: creates an entity with a modeler mesh (a .polymesh under Assets/Models/Graybox/<scene>/, editable "
            "later) standing on `position` (its bottom center), with a Mesh collider so characters walk on it as it looks. Kinds: box, "
            "cylinder, cone, sphere, plane, stairs (go up towards -Z before `yaw`), ramp (up towards -Z), arch, door (a wall with an "
            "opening; sill > 0 makes a window), pipe, torus. Sizes in meters: [width x, height y, depth z]; round shapes take the diameter "
            "in x and z. Returns the entity id. One undo step.",
        .input = ToolSchema()
                     .choice("kind", "The shape", std::vector<std::string>(std::begin(kKinds), std::end(kKinds)), true)
                     .vec3("size", "[x, y, z] in meters (default: the shape's usual size)")
                     .vec3("position", "Where its bottom center goes (default: the view's center on the ground)")
                     .number("yaw", "Rotation around Y in degrees (stairs and ramps rise towards -Z at 0)")
                     .string("color", "Palette name (Floor, Wall, Structure, Interactive, Path, Hazard, Nature, Dark, White, Red) or #rrggbb")
                     .string("name", "Entity name (default: the kind)")
                     .integer("steps", "stairs: number of steps")
                     .integer("sides", "round shapes: sides around; arch: segments of the curve")
                     .number("thickness", "pipe wall / arch / torus tube, meters")
                     .property("opening", {{"type", "array"}, {"items", {{"type", "number"}}}, {"description", "door: [width, height] of the hole in meters"}})
                     .number("sill", "door: height of the hole above the bottom (0 = door, > 0 = window)")
                     .boolean("inward", "Faces look inside (a room to stand in)")
                     .boolean("collider", "Add a Mesh collider (default true)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                const std::string k = args.string("kind");
                const auto it = std::find(std::begin(kKinds), std::end(kKinds), k);
                if (it == std::end(kKinds)) throw ToolError("Unknown kind '" + k + "'.");
                const ShapeKind kind = kKindValues[it - std::begin(kKinds)];
                ShapeParams s = shapeDefaults(kind);
                s.kind = kind;
                s.color = grayboxPalette()[1].color;
                if (args.has("size")) {
                    const Vec3 v = args.vec3("size");
                    if (!(v.x > 0 && v.y >= 0 && v.z > 0)) throw ToolError("size must be positive.");
                    s.size = v;
                }
                if (args.has("color")) s.color = parseColor(args.string("color"));
                if (args.has("steps")) s.steps = static_cast<int>(std::clamp<int64_t>(args.integer("steps"), 1, 256));
                if (args.has("sides")) s.sides = static_cast<int>(std::clamp<int64_t>(args.integer("sides"), 2, 256));
                if (args.has("thickness")) s.thickness = static_cast<float>(args.number("thickness"));
                if (args.has("opening") && args.get("opening").is_array() && args.get("opening").size() == 2)
                    s.opening = {args.get("opening")[0].get<float>(), args.get("opening")[1].get<float>()};
                if (args.has("sill")) s.sill = static_cast<float>(args.number("sill"));
                s.inward = args.boolean("inward", false);
                const bool collider = settings_.collider;
                settings_.collider = args.boolean("collider", true);
                const std::string name = args.string("name", shapeName(kind));
                const PolyMesh mesh = makeShape(s);
                const EntityId e = createGraybox(mesh, name, {}, static_cast<float>(args.number("yaw", 0.0) * 3.14159265 / 180.0));
                settings_.collider = collider;
                if (e == kInvalidEntity) throw ToolError("Could not create the shape (see the console).");
                if (args.has("position"))
                    if (Transform* t = context_->editWorld().get<Transform>(e)) t->position = args.vec3("position");
                const AssetInfo* info = context_->assets().find(meshOf(e));
                Vec3 mn, mx;
                bounds(mesh, mn, mx);
                return ToolResult::json({{"id", e},
                                         {"mesh", info ? info->relative : ""},
                                         {"faces", mesh.faces.size()},
                                         {"size", vec(mx - mn)}});
            },
    });

    tools.add({
        .name = "modeler_describe",
        .title = "Describe a graybox mesh",
        .description =
            "The faces of an entity's modeler mesh: index, center and normal (in the entity's own space, meters), corner count and "
            "color, plus bounds. Use the indices with modeler_edit (or its facesFacing filter instead of indices).",
        .input = ToolSchema().integer("id", "Entity id", true).integer("limit", "At most this many faces (default 200)"),
        .readOnly = true,
        .handler =
            [this, entityMesh](const ToolArgs& args, ToolCall&) {
                const auto [e, id] = entityMesh(args);
                Doc* d = doc(id);
                if (!d) throw ToolError("The mesh file could not be read.");
                const PolyMesh& m = d->mesh;
                nlohmann::json faces = nlohmann::json::array();
                const auto limit = static_cast<size_t>(std::max<int64_t>(1, args.integer("limit", 200)));
                for (size_t i = 0; i < m.faces.size() && i < limit; ++i) {
                    const Face& f = m.faces[i];
                    char color[8];
                    std::snprintf(color, sizeof(color), "#%02x%02x%02x", f.color & 255, (f.color >> 8) & 255, (f.color >> 16) & 255);
                    faces.push_back({{"index", i}, {"center", vec(faceCenter(m, f))}, {"normal", vec(faceNormal(m, f))}, {"corners", f.v.size()}, {"color", color}});
                }
                Vec3 mn, mx;
                bounds(m, mn, mx);
                const Topology topo = buildTopology(m);
                nlohmann::json out{{"id", e},
                                   {"faceCount", m.faces.size()},
                                   {"pointCount", m.points.size()},
                                   {"boundsMin", vec(mn)},
                                   {"boundsMax", vec(mx)},
                                   {"openEdges", topo.boundaryEdges},
                                   {"faces", faces}};
                if (m.shape) out["shape"] = shapeName(m.shape->kind);
                return ToolResult::json(out);
            },
    });

    tools.add({
        .name = "modeler_edit",
        .title = "Edit a graybox mesh",
        .description =
            "Runs a modeling operation on faces of an entity's modeler mesh. Pick the faces by `faces` (indices from modeler_describe) "
            "or by `facesFacing` [x, y, z] (every face whose normal points that way, within 10 degrees; e.g. [0,1,0] = the tops). "
            "Operations: extrude (amount = meters out along the normal; negative digs in), inset (amount = meters from the edges), "
            "bevel (the faces' edges, amount = width), subdivide, triangulate, flip, merge, delete, paint (color), mirror (axis x/y/z "
            "across the pivot, no faces needed), fill_holes (no faces needed), smooth / flat (shading). One undo step; returns the new "
            "face count and the indices of the resulting faces.",
        .input = ToolSchema()
                     .integer("id", "Entity id", true)
                     .choice("operation", "What to do",
                             {"extrude", "inset", "bevel", "subdivide", "triangulate", "flip", "merge", "delete", "paint", "mirror", "fill_holes", "smooth", "flat"},
                             true)
                     .integerArray("faces", "Face indices")
                     .vec3("facesFacing", "Instead of indices: faces whose normal points this way")
                     .number("amount", "extrude / inset / bevel: meters")
                     .string("color", "paint: palette name or #rrggbb")
                     .choice("axis", "mirror: the axis", {"x", "y", "z"}),
        .handler =
            [this, entityMesh](const ToolArgs& args, ToolCall&) {
                const auto [e, id] = entityMesh(args);
                Doc* d = doc(id);
                if (!d) throw ToolError("The mesh file could not be read.");
                if (id == editAsset_ && modal_.op != ModalOp::None) throw ToolError("The user is in the middle of an operation in the scene view.");
                PolyMesh& m = d->mesh;
                std::set<uint32_t> faces;
                for (int64_t i : args.has("faces") ? args.get("faces").get<std::vector<int64_t>>() : std::vector<int64_t>{}) {
                    if (i < 0 || static_cast<size_t>(i) >= m.faces.size()) throw ToolError("No face " + std::to_string(i) + " (the mesh has " + std::to_string(m.faces.size()) + ").");
                    faces.insert(static_cast<uint32_t>(i));
                }
                if (args.has("facesFacing")) {
                    const Vec3 dir = normalize(args.vec3("facesFacing"));
                    for (uint32_t i = 0; i < m.faces.size(); ++i)
                        if (dot(faceNormal(m, m.faces[i]), dir) > 0.985f) faces.insert(i);
                }
                const std::string op = args.string("operation");
                const bool needsFaces = op != "mirror" && op != "fill_holes";
                if (needsFaces && faces.empty()) throw ToolError("No faces chosen: give `faces` or `facesFacing`.");
                const float amount = static_cast<float>(args.number("amount", op == "extrude" ? 1.0 : op == "inset" ? 0.2 : 0.1));
                touch(id);
                Selection s;
                if (op == "extrude") s = extrudeFaces(m, faces, amount, false);
                else if (op == "inset") s = insetFaces(m, faces, amount, false);
                else if (op == "bevel") {
                    std::set<EdgeKey> edges;
                    for (uint32_t f : faces)
                        for (size_t c = 0; c < m.faces[f].v.size(); ++c) edges.insert(edgeKey(m.faces[f].v[c], m.faces[f].v[(c + 1) % m.faces[f].v.size()]));
                    s = bevelEdges(m, edges, amount);
                } else if (op == "subdivide") s = subdivideFaces(m, faces);
                else if (op == "triangulate") s = triangulateFaces(m, faces);
                else if (op == "flip") s = flipFaces(m, faces);
                else if (op == "merge") s = mergeFaces(m, faces);
                else if (op == "delete") s = deleteFaces(m, faces);
                else if (op == "paint") {
                    const uint32_t color = parseColor(args.string("color", "Wall"));
                    for (uint32_t f : faces) m.faces[f].color = color;
                    s.faces = faces;
                } else if (op == "mirror") {
                    const std::string a = args.string("axis", "x");
                    mirror(m, a == "y" ? 1 : a == "z" ? 2 : 0, 0.0f, true);
                } else if (op == "fill_holes") s = fillHoles(m, Selection{});
                else if (op == "smooth" || op == "flat") {
                    for (uint32_t f : faces) m.faces[f].smooth = op == "smooth" ? 1u : 0u;
                    s.faces = faces;
                }
                if (op != "paint" && op != "smooth" && op != "flat") m.shape.reset();
                if (id == editAsset_) sel_.clear();
                store(id, true);
                history_.push_back(op);
                return ToolResult::json({{"id", e}, {"faceCount", m.faces.size()}, {"resultFaces", std::vector<uint32_t>(s.faces.begin(), s.faces.end())}});
            },
    });

    tools.add({
        .name = "modeler_select",
        .title = "Show a graybox mesh in edit mode",
        .description =
            "Selects an entity with a modeler mesh and switches the scene view to editing its points, edges or faces (like Tab in "
            "the editor), with the given faces selected (indices or facesFacing), e.g. to show the user what will change. "
            "mode 'object' leaves edit mode.",
        .input = ToolSchema()
                     .integer("id", "Entity id (not needed for mode 'object')")
                     .choice("mode", "object, vertex, edge or face (default face)", {"object", "vertex", "edge", "face"})
                     .integerArray("faces", "Face indices to select")
                     .vec3("facesFacing", "Select the faces whose normal points this way"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string mode = args.string("mode", "face");
                if (mode == "object") {
                    endEdit();
                    return ToolResult::text("Object mode.");
                }
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                const auto e = static_cast<EntityId>(args.integer("id"));
                if (!meshOf(e)) throw ToolError("Entity " + std::to_string(e) + " has no modeler mesh.");
                const ElementMode m = mode == "vertex" ? ElementMode::Vertex : mode == "edge" ? ElementMode::Edge : ElementMode::Face;
                if (!beginEdit(e, m)) throw ToolError("Could not start editing.");
                mode_ = m;
                PolyMesh* mesh = editMesh();
                sel_.clear();
                std::set<uint32_t> faces;
                for (int64_t i : args.has("faces") ? args.get("faces").get<std::vector<int64_t>>() : std::vector<int64_t>{})
                    if (i >= 0 && mesh && static_cast<size_t>(i) < mesh->faces.size()) faces.insert(static_cast<uint32_t>(i));
                if (args.has("facesFacing") && mesh) {
                    const Vec3 dir = normalize(args.vec3("facesFacing"));
                    for (uint32_t i = 0; i < mesh->faces.size(); ++i)
                        if (dot(faceNormal(*mesh, mesh->faces[i]), dir) > 0.985f) faces.insert(i);
                }
                if (mesh && !faces.empty()) {
                    if (m == ElementMode::Face) sel_.faces = faces;
                    else {
                        Selection s;
                        s.faces = faces;
                        const std::set<uint32_t> pts = s.touchedPoints(*mesh);
                        if (m == ElementMode::Vertex) sel_.points = pts;
                        else
                            for (EdgeKey k : allEdges(*mesh))
                                if (pts.count(edgeA(k)) && pts.count(edgeB(k))) sel_.edges.insert(k);
                    }
                }
                return ToolResult::json({{"id", e}, {"mode", mode}, {"selectedFaces", sel_.faces.size()}, {"selectedEdges", sel_.edges.size()},
                                         {"selectedPoints", sel_.points.size()}});
            },
    });

    tools.add({
        .name = "modeler_boolean",
        .title = "Combine graybox objects",
        .description =
            "Boolean operation between graybox entities (closed modeler meshes): union (one solid), subtract (cut the others out of "
            "the target: doors, windows, tunnels) or intersect. The target keeps the result; the others are deleted. `combine` joins "
            "the meshes into one without cutting. One undo step.",
        .input = ToolSchema()
                     .integer("target", "Entity that keeps the result", true)
                     .integerArray("others", "Entities used up", true)
                     .choice("operation", "union, subtract, intersect or combine", {"union", "subtract", "intersect", "combine"}, true),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                const auto target = static_cast<EntityId>(args.integer("target"));
                if (!meshOf(target)) throw ToolError("The target has no modeler mesh.");
                std::vector<EntityId> sel;
                for (int64_t o : args.get("others").get<std::vector<int64_t>>()) {
                    if (!meshOf(static_cast<EntityId>(o))) throw ToolError("Entity " + std::to_string(o) + " has no modeler mesh.");
                    sel.push_back(static_cast<EntityId>(o));
                }
                sel.push_back(target);  // the last one is the primary one
                context_->selectEntities(sel);
                const std::string op = args.string("operation");
                if (op == "combine") opCombine();
                else opBoolean(op == "union" ? BooleanOp::Union : op == "subtract" ? BooleanOp::Subtract : BooleanOp::Intersect);
                Doc* d = doc(meshOf(target));
                return ToolResult::json({{"id", target}, {"faceCount", d ? d->mesh.faces.size() : 0}});
            },
    });

    tools.add({
        .name = "modeler_convert_model",
        .title = "Make an imported model editable",
        .description =
            "Makes an editable copy (.polymesh next to the model file) of an imported model (FBX, glTF, OBJ, ...): points of UV seams "
            "are welded and triangles of one plane become quads / polygons. With `id`, that entity switches to the copy. Models with "
            "a skeleton cannot be converted. Returns the copy's path and how many faces it has.",
        .input = ToolSchema()
                     .string("path", "The model file, e.g. 'Assets/Models/Rock.fbx' (or give `id`)")
                     .integer("id", "An entity whose Model to convert (it then uses the copy)")
                     .boolean("mergeCoplanar", "Triangles of one plane into polygons (default true)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                AssetId source = 0;
                EntityId e = kInvalidEntity;
                if (args.has("id")) {
                    e = static_cast<EntityId>(args.integer("id"));
                    source = modelOf(e);
                } else if (args.has("path")) {
                    fs::path p = pathFromUtf8(args.string("path"));
                    if (p.is_relative()) p = context_->project().root / p;
                    if (const AssetInfo* info = context_->assets().findByPath(p.lexically_normal())) source = info->id;
                }
                if (!source) throw ToolError("No model found: give an existing model `path` or an entity `id` with a Model.");
                if (isPolyMesh(source)) throw ToolError("That is already a modeler mesh.");
                ConvertOptions options;
                options.mergeCoplanar = args.boolean("mergeCoplanar", true);
                ConvertReport report;
                std::string error;
                const AssetId id = convertModel(source, options, &report, &error);
                if (!id) throw ToolError("Conversion failed: " + error);
                if (e != kInvalidEntity) {
                    World& world = context_->editWorld();
                    if (auto* model = static_cast<Model*>(world.get(world.registry().idOf(kModelName), e))) model->mesh = id;
                    context_->markSceneChanged();
                }
                const AssetInfo* info = context_->assets().find(id);
                return ToolResult::json({{"path", info ? info->relative : ""},
                                         {"triangles", report.triangles},
                                         {"faces", report.faces},
                                         {"points", report.points},
                                         {"openEdges", report.boundaryEdges}});
            },
    });

    tools.add({
        .name = "modeler_export_obj",
        .title = "Export a graybox mesh as OBJ",
        .description = "Writes an entity's modeler mesh as Wavefront OBJ to <project>/Exports/<name>.obj (for Blender and other tools). Returns the path.",
        .input = ToolSchema().integer("id", "Entity id", true),
        .handler =
            [this, entityMesh](const ToolArgs& args, ToolCall&) {
                const auto [e, id] = entityMesh(args);
                opExportObj(id);
                Doc* d = doc(id);
                fs::path file = d ? d->file : fs::path();
                file.replace_extension(".obj");
                return ToolResult::text(pathToUtf8(context_->project().root / "Exports" / file.filename()));
            },
    });
}

std::unique_ptr<EditorPackage> createModelerEditor() { return std::make_unique<ModelerEditor>(); }

}  // namespace me::editor
