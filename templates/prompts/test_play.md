---
title: Test in play mode
description: Run the game in play mode for a while and report errors, warnings and anything that looks wrong
arg seconds: How long to run, in seconds (default 20)
arg check: What to watch for in particular (optional)
---
Test the open Multi Engine project in play mode. {{check}}

1. play_run with seconds = {{seconds}} (20 if that is empty) and stopOnError = false.
2. Read the summary: errors, warnings, the log and which server components changed. If something looks wrong, look closer: scene_list_entities(world='server' or 'client0'), scene_get_entity, view_screenshot, console_read with a filter.
3. play_stop at the end.
4. Report what works, what fails (with the log lines that show it) and the likely cause in the code (csharp_find helps). Do not change code unless I ask.
