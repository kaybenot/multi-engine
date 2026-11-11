using MultiEngine;
using MultiEngine.Editor;

namespace {{NAMESPACE}};

/// <summary>
/// How the Inspector shows a component (Scripts/Editor: editor only). Replace Transform with your
/// component; its usual fields are drawn below unless ReplaceDefaultFields is true.
/// </summary>
public sealed class {{NAME}} : ComponentInspector<Transform>
{
    public override void OnGui()
    {
        ref var t = ref Component;  // the entity's data: changes are saved and can be undone
        if (Gui.Button("Put on the ground", Icon.Up)) t.Position.Y = 0;
    }
}
