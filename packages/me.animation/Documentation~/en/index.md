# Animation

Skeletal animation: models with a skeleton (characters, monsters, tentacles, machinery) imported with their clips and played by the [AnimationPlayer](api:AnimationPlayer) component. Every client poses the models itself and the GPU deforms the mesh. Only which clip plays goes over the network: a few bytes, and only when the clip changes.

| Where | What happens |
|---|---|
| import (editor) | FBX / glTF with bones or animated nodes → `.mesh` with weights, `.skel` (skeleton) and `.anim` (clips, sampled 30 times a second) |
| server | sets `AnimationPlayer` (which clip, speed, looping) and knows clip lengths ([Animation.ClipLength](api:Animation.ClipLength)), but never computes poses |
| client | plays the clip every frame, cross-fades to a new one, computes the bone matrices and the model's bounds |
| GPU | one compute pass deforms the mesh; every pass (camera, shadows, renderer features) draws the result like a static mesh |

## Example

A guard that walks and attacks once when told to (the clip names are in the model's Inspector → Animation):

```csharp
// Scripts/Server/GuardSystem.cs
using MultiEngine;

public sealed class GuardSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var guard in World.Query<Guard>())
            Animation.Play(guard, "Walk");
    }

    public void Attack(EntityId guard)
    {
        Animation.Play(guard, "Attack", fade: 0.1f, loop: false);   // once, then hold the last frame
        // the server does not pose models, but it knows the clip's length: the hit lands at 40%
        float hitAt = Animation.ClipLength(World.Get<Model>(guard).Mesh, "Attack") * 0.4f;
    }
}
```

A client can read a bone of the pose it shows, e.g. to put a sword in a hand:

```csharp
if (Animation.TryGetBone(guard, "mixamorig:RightHand", out var position, out var rotation))
{
    ref var t = ref World.Get<Transform>(sword);   // a client-local entity
    t.Position = position;
}
```

The **Waving Tentacles** sample has a glTF model with two clips, a server system that switches clips and a client system that attaches lights to the tentacles' tips.

## Models and clips

- **Import.** Every model with bones or animation is imported with its skeleton. The model's Inspector → *Animation* shows the bone count and the clips with their lengths: these are the names for `AnimationPlayer.Clip` / `Animation.Play`. A clip with a name its exporter gave every take ("mixamo.com", "Take 001") is named after the file (e.g. `Strut Walking`). Parts without weights (a sword parented to a hand in the file) move with their node.
- **Import settings** (the model's Inspector → Import, kept in its `.meta`): *Scale*; *Convert units to meters* (FBX from Mixamo and Maya is in centimeters: without it a character would be 170 m tall); *Rotate Y*: the engine's forward is -Z while Mixamo and glTF characters face +Z, so use **180**; *Root motion* (below).
- **Root motion.** Walk and run clips from Mixamo (without "In Place") move the hips forward. By default (*In place*) the import removes the horizontal movement of the root bone (the shallowest bone with animated position, e.g. the hips), keeps the vertical movement and stores the clip's average velocity. Game code moves the character, and [Animation.ClipVelocity](api:Animation.ClipVelocity) tells at which speed to play the clip so the feet do not slide: `speed = characterSpeed / ClipVelocity(...).Length()`. The Inspector shows it as *Root speed*. *Keep* leaves the movement as authored.
- **Clips from other files.** A clip's tracks find their bones by name, so a clip plays on every skeleton with the same bone names. Animations can live in files of their own (an FBX with only animation): set `AnimationPlayer.Clips` to that file.
- **No clip** (`Clip` empty, or no `AnimationPlayer`): the model shows the pose stored in the file (bind pose).

## Blend trees

A blend tree (`.blendtree`, Project → Create → Animation → Blend Tree) mixes clips by parameters:

- **1D**: clips at thresholds of one parameter, e.g. `Speed`: idle 0, walk 1.5, run 4. Between thresholds clips blend linearly.
- **2D**: clips at points of two parameters, X = right, Y = forward: idle (0, 0), walk (0, 1.5), run (0, 4), strafe left (−1.6, 0) and right. Weights come from gradient band interpolation (Johansen 2009), which works for points placed anywhere on the plane.

The file's Inspector lists the motions (model + clip, threshold or position, speed), previews the weights (a slider, or a point dragged over the 2D plot) and has two shortcuts: **Add all clips in this folder** and **Thresholds from root speed**, which sets thresholds and positions from how fast and where the clips moved their character before the import made them in place (the animation files need the same *Rotate Y* as the character). A tree's clips play in step (one normalized time), so the feet stay in rhythm while a walk turns into a run.

```csharp
public sealed class LocomotionSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Hero>())
        {
            ref var hero = ref World.Get<Hero>(e);
            if (!World.Has<AnimationPlayer>(e)) Animation.Play(e, hero.Locomotion);   // a .blendtree AssetRef set in the Inspector
            // velocity along the character's axes: X right, Y forward
            Vector3 v = World.Get<CharacterController>(e).Velocity;
            float yaw = World.Get<Transform>(e).Yaw;
            var forward = new Vector3(-MathF.Sin(yaw), 0, -MathF.Cos(yaw));
            var right = new Vector3(MathF.Cos(yaw), 0, -MathF.Sin(yaw));
            Animation.SetFloat(e, "X", Vector3.Dot(v, right));
            Animation.SetFloat(e, "Y", Vector3.Dot(v, forward));
        }
    }
}
```

Parameters live in the [AnimationParameters](api:AnimationParameters) component (eight names per entity): names replicate reliably, values over the fast channel since they change all the time. The server does not pose models, so only clients blend.

## Animator (state machine)

An animator controller (`.animator`, Project → Create → Animation → Animator Controller) is a state machine of animations: states play a clip or a blend tree, and transitions move between them when conditions on parameters hold. Double-clicking it opens the **Animator** window (also Window → Animator):

- **States** play a model's clip or a blend tree (the *Motion* field; a file can be dropped from the Project panel), with a speed and looping. The orange state is the default one. Right-click the background: new state; a state: *Make transition*, *Set as default state*, *Delete state*. The middle mouse button pans.
- **Transitions** (arrows) have conditions on parameters (`Speed > 0.1`, `Grounded true`, `Jump trigger`), an optional *exit time* (normalized time of the state, e.g. 0.95 = nearly the end of the clip) and a cross-fade time. **Any State** gives transitions from every state (a jump, a hit reaction).
- **Parameters**: `float`, `bool` and `trigger`. A trigger is a counter: [Animation.SetTrigger](api:Animation.SetTrigger) increments it and a transition uses one increment up. They all live in [AnimationParameters](api:AnimationParameters) (eight per entity), together with the parameters of the states' blend trees.
- **Events** of a state ("Hit" at 40 % of an attack): with *server* checked it is a gameplay event emitted in the server's world (damage, logic), unchecked a cosmetic one emitted in every client's world (footsteps, particles).

While playing, the window shows the selected entity's state (green, with a progress bar) and the transition in progress.

```csharp
// Scripts/Server/HeroAnimationSystem.cs
public sealed class HeroAnimationSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var e in World.Query<Hero>())
            Animation.UseController(e, World.Get<Hero>(e).Animator);   // an AssetRef to the .animator, set in the Inspector
    }

    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Hero>())
            Animation.SetFloat(e, "Y", World.Get<CharacterController>(e).Velocity.Length());
    }

    public void Jump(EntityId hero) => Animation.SetTrigger(hero, "Jump");

    // events with "server" checked arrive here
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "Hit" && Animation.IsInState(e.Entity, "Attack")) DealDamage(e.Entity);
    }
}
```

Over the network: the **server** runs the state machine (without poses: it only knows the lengths of clips and blend trees), so it decides when a state is entered and when gameplay events happen. Clients receive the [Animator](api:Animator) component: the state's name and an entry counter (a few bytes, only when they change). A client cross-fades to that state and computes the pose and the cosmetic events itself. A client's local entities (e.g. a preview in a menu) run the machine locally. `Animator` takes precedence over `AnimationPlayer` on the same entity.

The MCP tool `animation_controller` creates or changes a whole controller from JSON (states with a model and clip or a `.blendtree`, transitions, parameters, events).

## Shader Graph

The mesh is deformed before the shader runs, so graphs get the skinned positions and normals and work unchanged, Vertex offsets included. Two nodes give the mesh *before* skinning: **Bind Pose Position** and **Bind Pose Normal**, for procedural or triplanar textures that should stick to the skin instead of sliding while the model moves.

## Performance

- On the client a character costs a few microseconds: two keys and one interpolation per bone, then the matrices. The model's bounds come from per-bone boxes, not from vertices.
- Skinning is one dispatch per character and frame, however many passes draw it (shadow cascades, the atlas, features). Skinned characters are not instanced: each is a draw call of its own.
- An animated character always redraws the shadow tile of a local light it stands in.

## In C++

- `me/animation/AnimationComponents.h`: `AnimationPlayer`, `AnimationParameters`, `Animator`, `AnimationEvent` (the same layouts as in C#).
- `me/animation/AnimatorController.h`, `me/animation/StateMachine.h`: the `.animator` format and the state machine without poses (`stepMachine`, `enterState`); `AnimatorServerSystem` in `AnimationSystem.h` runs it on the server.
- `me/animation/AnimationSystem.h`: the client system (a `me::HostSystem` from package me.netcode), `AnimationSystem::forWorld(world)->boneMatrix(entity, "bone", m)`; `AnimationAssets` (loaded skeletons and clips).
- `me/animation/Skeleton.h`, `me/animation/AnimationClip.h`: the `.skel` / `.anim` formats, `sampleClip`, `localToModel`, `posedBounds`.
- The renderer does not depend on this package: it asks `me::skinPoseSource()` (`me/rendering/SkinnedPose.h`) for an entity's bone palette, so another package (a ragdoll, say) can provide poses the same way.
