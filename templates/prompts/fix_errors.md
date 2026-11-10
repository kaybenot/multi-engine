---
title: Fix all errors
description: Find and fix every C# error and analyzer warning in the project, then check play mode starts cleanly
---
Fix the errors in the open Multi Engine project.

1. csharp_check (minSeverity 'warning'). For each problem, read just the code around it (file_read with startLine / maxLines, or csharp_outline first for big files) and fix it with file_edit. Engine rules (MExxx) explain themselves in the message; csharp_api_search helps with engine API.
2. Repeat csharp_check until it reports no errors; fix warnings too unless the fix would change behaviour, then ask.
3. scripts_build, then play_run for 5 seconds. Fix any runtime errors it reports the same way.
4. List what you changed, file by file, in one line each.
