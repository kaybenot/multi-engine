---
title: New gameplay feature
description: Plan and build a gameplay feature end to end (components, messages, server and client systems, scene), then test it in play mode
arg feature: What the feature should do, e.g. "players can pick up coins that respawn after 30 s" (required)
---
Build this gameplay feature in the open Multi Engine project: {{feature}}

Work in this order and keep tool calls few:
1. project_info, then components_list and csharp_find / files_search for anything the feature touches. Read only what you need (csharp_outline, file_read with line ranges).
2. Plan briefly: which components (Scripts/Shared, data only, [Sync] only for what clients must see), which messages ([ServerRpc] / [ClientRpc]), which server systems (all rules and validation) and client systems (presentation). Tell me the plan in a few lines.
3. Write the code (file_write for new files, file_edit for changes). Run csharp_check after each file and fix everything it reports.
4. scripts_build, then put what the scene needs (spawners, objects) in with scene_create_entities.
5. Test with play_run (stopOnError) and check the server world with scene_list_entities(world='server') if needed. Fix and repeat until it works.
6. Summarize what you made and what I should try myself. Do not save the scene unless I ask.
