---
title: Work in the background
description: Work on the project without disturbing the user: an editor without a window, the UI as data, input simulated
arg project: The game project's folder (required)
arg task: What to do
---
Work on the Multi Engine project in {{project}} while the user does something else on this computer (they may be playing a full-screen game): never take their screen, mouse, keyboard or sound.

1. editor_start with project = "{{project}}" (background is the default). If an editor already has the project open, it is used as it is.
2. Look before acting, as data: editor_state (windows, open dialogs with their buttons, running tasks, new console errors) and editor_ui_tree for the window you need (its widgets with paths). Do not take screenshots to find things out.
3. Prefer the editor's own tools (scene_*, file_*, scripts_*, play_*). For what only the UI does, editor_ui_action with a path from editor_ui_tree (click, setValue, select, key). Answer dialogs the same way. Wait with editor_wait (tasksDone, popupOpen, log) instead of calling editor_state again and again.
4. Test with play_run (inputs: actions and {pointer: ...} steps), ui_interact for the game's UI, play_pointer for the mouse. A built game: game_build with run = true and background = true, then build_client_status / build_client_input / build_client_ui / build_client_screenshot and game_log; game_stop at the end.
5. Screenshots (editor_screenshot, view_screenshot, build_client_screenshot) only to judge how something looks.
6. Do not show the editor's window (editor_window show) unless the user asks for it. When you are done, stop play mode and close the editor you started with editor_quit (not one the user had open). One you leave alone closes itself after a while without tool calls: unsaved changes are kept, and editor_start brings them back.

Task: {{task}}
