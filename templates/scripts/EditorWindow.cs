using System.Numerics;
using MultiEngine;
using MultiEngine.Editor;

namespace {{NAMESPACE}};

/// <summary>A window of the editor (Scripts/Editor: editor only, never in the game).</summary>
[EditorWindow("Tools/{{NAME}}")]
public sealed class {{NAME}} : EditorWindow
{
    private int _count = 3;

    // Ctrl+Z in this window: the scene's undo (it creates entities). A window with data of its own overrides
    // CaptureUndoState / RestoreUndoState instead; one that edits nothing to undo returns WindowUndo.None.
    protected override WindowUndo UndoMode => WindowUndo.Scene;

    protected override void OnGui()
    {
        Gui.Hint("Draw the window with Gui every frame: fields return true when changed.");
        Gui.Field("Count", ref _count, 1, 100);

        var world = EditorScene.World;  // the edited scene (null while playing)
        Gui.Label(world is null ? "Play mode" : $"Selected: {EditorSelection.Entities.Count} entities");
        if (world is not null && Gui.Button("Create entities", Icon.Plus))
        {
            for (int i = 0; i < _count; i++)
            {
                var e = EditorScene.CreateEntity($"Entity {i + 1}");
                world.Get<Transform>(e).Position += new Vector3(i * 2, 0, 0);
            }
            EditorScene.MarkChanged();  // one undo step
        }
    }
}
