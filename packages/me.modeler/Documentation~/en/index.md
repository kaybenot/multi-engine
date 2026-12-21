# Modeler (graybox)

Block out levels with simple shapes and model in 3D without leaving the editor. You draw shapes straight in the scene view, snapping to the grid and to the corners of other shapes. Then you edit their points, edges and faces: extrude, inset, bevel, loop cut, knife, bridge, booleans, mirror and paint. The modeler can also make an editable copy of an imported model.

The package runs only in the editor. The game gets ordinary `.mesh` meshes and `.col` collision meshes, so the modeler is never part of a build.

## Files

| File | What it is |
|---|---|
| `Assets/Models/Graybox/<scene>/<name>.polymesh` | The source: points and faces with any number of corners. Each face has a color, a material, a UV mapping and a smoothing group. It is JSON with one face per line, so it diffs well in git. |
| `Library/Imported/<id>.mesh` | Triangles for the renderer, compiled by the modeler after every change. |
| `Library/Imported/<id>.col` | Triangles for `Mesh` colliders (the [Physics](package:me.physics) package). The dedicated server gets them too. |

A `.polymesh` file is a model (`AssetType::Model`) like any other: the `Model` component, prefabs, thumbnails and dragging from the Project panel work unchanged. Several objects can use one file. They then change together, and the *Own copy* button gives an object a file of its own. The modeler does this by itself when you start editing such an object.

## The Modeler window and the scene view

The modeler's tools are in the **Modeler** group of the Scene view's tool palette (the strip on the left of the view, see the editor manual):

| Tool | What it does | Key |
|---|---|---|
| **Draw shape** | draws the shape picked in its options (box, cylinder, stairs, ... below) | B, C, T, N pick a shape |
| **Cut opening** | a hole through an object, dragged on one of its faces | |
| **Measure** | distances between clicked points | U |
| **Paint** | gives faces the palette's color | G |
| **Edit mesh** | edits the selected graybox object's points, edges and faces | Tab |

Esc (or Q) goes back to moving objects with the editor's gizmo; while a shape is being drawn, Esc first drops the shape. The active tool's options (the shape and its settings, the palette of colors) are at the top right of the Scene view.

While **Edit mesh** is active, its options have the kind of element and the edit-mode tools (select, knife, loop cut, paint):

| Element | What it does | Key |
|---|---|---|
| **Vertex** | pick and move points | 1 |
| **Edge** | edges; Alt+click or double-click selects a loop, Ctrl+Alt+click a ring | 2 |
| **Face** | faces; a double-click selects the whole piece, Alt+click a face loop | 3 |

Tab on a selected graybox object starts editing its faces, and Tab again leaves editing. Esc first leaves the knife or loop cut, then clears the selection, then leaves editing. On an imported model, Tab (or Edit mesh) opens the dialog that makes an editable copy. The **Modeler** window (Window → Modeler, docked next to the Inspector the first time) has the same modes in its top row and the sections for the selected objects.

Over the scene view the modeler shows its panels:

- the **operations on the selection** at the top (they depend on the mode),
- the **last operation** in the bottom-left corner. Its values (distance, width, number of cuts) can still change after it ran, and the whole thing is one undo step,
- a **hint** about what to do next, at the bottom.

## Drawing shapes

| Shape | How to draw it | Key |
|---|---|---|
| Box | drag the base, move the mouse for the height, click | B |
| Cylinder, Cone, Pipe | click the center, drag the radius, set the height | C (cylinder) |
| Sphere, Torus | click the center, drag the radius | |
| Stairs, Ramp | drag from the bottom of the stairs to the top, set the height | T (stairs) |
| Arch, Wall with opening | drag along the wall (the longer side is its length), set the height | |
| Plane | drag a rectangle (a floor without thickness) | |
| Draw shape | click the corners of a floor plan, close it on the first one (or Enter), set the height | N |

- A single click instead of a drag makes the shape at the size set in the Draw shape tool's options.
- Shapes stand on the floor (y = 0) or on top of other shapes. The grid step and height step are in the *Grid and snapping* section. Ctrl does the opposite of the snap setting, and *Snap to corners* catches the corners of other shapes.
- A new object gets the palette's color and a `Mesh` collider, so characters walk on it as it looks: up stairs, ramps and arches. The collider can be switched off in the *New objects* section.
- A new object also gets the `Static` component: level geometry the server does not replicate (every process loads it from the scene). Leave it off a shape that has to move (a door, a platform with a Kinematic `RigidBody`): Inspector → remove `Static`.
- Until its geometry is edited by hand, an object stays a shape. Its size, steps, sides, opening or thickness change in the *Selected object* section, and the faces keep their colors.

**Cut opening.** Drag a rectangle on a face of a shape to make a hole through it (a door, a window, a tunnel).

**Measure (U).** Click two points (corners snap). It shows the distance and the differences in x, y and z.

**Paint (G).** A click paints a face with the palette's color, and Shift+click paints the whole object.

## Editing points, edges and faces

- **Selecting.** Click, Shift+click (add or remove), Ctrl+click (remove), or drag a rectangle. Ctrl+A selects everything, and Ctrl+plus and Ctrl+minus grow and shrink the selection. *See through (X-ray)* also shows and picks what is behind.
- **Gizmo.** W moves, E rotates, R scales (around the selection's center, on the grid's steps). **Shift+drag** on the gizmo extrudes the faces or open edges and moves them right away.
- **Operations that follow the mouse.** Ctrl+E extrudes, I insets, B bevels: the amount follows the mouse, a click confirms and Esc cancels.

| Mode | Operations |
|---|---|
| Face | Extrude, Inset, Bevel, Subdivide, Triangulate, Merge, Flip, Split off (from the rest of the mesh, or into a new object), Delete |
| Edge | Extrude (open edges), Bevel, Connect (J), Bridge two open edges, Dissolve, Fill hole (F), Delete |
| Vertex | Connect (J), Weld, Collapse into one point, Fill hole, Delete |

The **Knife (K)** tool (a point on one edge, then on another edge of the same face) and the **Loop cut (L)** tool (a new loop across a ring of quads; its position and number of cuts change in the last operation's panel) work on the edges you click.

**Color and UVs.** Faces take the graybox palette's colors (*Floor*, *Wall*, *Structure*, *Interactive*, *Path*, *Hazard*, ...). UVs are in world meters by default (*World*), so textures never stretch. The other modes are *Planar* (in the face's own plane) and *Manual* (an imported model's UVs). The repeat size and the rotation can be set too. *Smooth shading* makes the selected faces share their normals, which suits round parts.

**Undo.** Every operation is one Ctrl+Z / Ctrl+Y step, shared with the rest of the scene. Undo also restores the `.polymesh` file.

## Several objects

With two or more shapes selected, the Modeler window shows the *Several objects* section. The result stays in the object selected last (the one in the Inspector), and the others are deleted.

| Operation | Result |
|---|---|
| Union | one solid from all of them |
| Subtract | the other shapes are cut out of the last one (doors, windows, tunnels) |
| Intersect | only what the shapes share |
| Combine into one object | one mesh without cutting (fewer objects to draw) |

Booleans work on closed meshes, such as the modeler's shapes.

## Imported models

A model from a file (FBX, glTF, OBJ, ...) is read-only. The **Edit a copy in the modeler...** button (in the model's Inspector, the `Model` component, the Modeler window, or Tab) makes `<name> (editable).polymesh` next to the model. On the way:

- points the importer split at UV and normal seams are joined again,
- neighbor triangles of one plane become quads and polygons, so they are easy to edit,
- UVs, colors and the parts' materials stay.

The dialog shows beforehand how many faces you will get and warns about holes and about edges shared by more than two faces. The object in the scene switches to the copy, and the original file stays as it is. Models with a skeleton cannot be edited this way, because their points follow bones.

## Export

*Export OBJ* writes `Exports/<name>.obj` in the project folder (outside `Assets`, so it is not imported a second time). It holds polygons with UVs and groups by color, ready for detail work in Blender. The finished model goes back to `Assets` as an ordinary FBX or glTF and replaces the shape in the `Model` component.

## AI assistants (MCP)

| Tool | What it does |
|---|---|
| `modeler_create_shape` | creates a shape (kind, size, position, rotation, color, steps, opening, ...) with a collider |
| `modeler_describe` | returns a mesh's faces: index, center, normal, color |
| `modeler_edit` | runs an operation on faces chosen by index or by direction (`facesFacing: [0,1,0]` means the tops): extrude, inset, bevel, subdivide, triangulate, flip, merge, delete, paint, mirror, fill_holes, smooth/flat |
| `modeler_select` | switches the scene view to editing an object's points, edges or faces, with chosen faces selected (to show the user) |
| `modeler_boolean` | union, subtract, intersect, combine |
| `modeler_convert_model` | makes an editable copy of an imported model |
| `modeler_export_obj` | exports OBJ |

For example: "put a 12 × 0.5 × 8 m platform, stairs 3 m up at its edge and cut a 2 × 2.5 m passage in the wall". The assistant does it in a few calls, and each call is one undo step.
