---
title: Review the scene
description: Look over the edited scene for mistakes (missing scripts, wrong components, objects out of place) and report them
arg focus: What to look at in particular (optional)
---
Review the scene that is open in the Multi Engine editor. {{focus}}

1. project_info, then scene_list_entities (page through it if there are many) and components_list.
2. Look for: entities with missingScripts, server-only objects (spawners, player starts) without ServerOnly, models without a collider where things should collide (physics tools), duplicated or overlapping objects, odd positions (far away, below the ground), unnamed entities.
3. Take one or two view_screenshot pictures from useful angles.
4. Report the problems as a short list with entity ids and a proposed fix each. Do not change anything until I say which fixes to make; then do them in batches (scene_update_entities, scene_delete_entities).
