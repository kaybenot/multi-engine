# Giving the game to players

Give away the whole folder `Builds/<Platform>/<Game>` (zipped, for example), not only the executable. It has everything the game needs, so players install nothing:

| In the folder | |
|---|---|
| `<Game>.exe`, `*.dll` (`lib*.so` on Linux) | the game's program, the engine and the packages your game uses |
| `msvcp140.dll`, `vcruntime140.dll`, ... | Microsoft's C++ runtime (Windows): no Visual C++ Redistributable needed |
| `dotnet/` | the .NET runtime, for a build made on the system it is for. A Linux build made on Windows (through WSL) has none: its players need the .NET 11 runtime |
| `Managed/`, `*.mepak`, `game.json` | your C# code, the content and the settings |

`Builds/<Platform>/Symbols` is for you: keep it with the version you gave away, a crash report can be read only with it.

At the end of a Windows build the editor reads what every `.exe` and `.dll` in the folder needs, and adds what is missing. What it does not find is a **warning** in the Console: read the lines that begin with `build: warning`, because such a game runs on your computer and does not start on others.

## What a player's computer needs

- 64-bit Windows 10 (version 1903) or newer, or Linux.
- A graphics card and driver with Vulkan 1.1 ([Supported hardware](graphics-hardware.md)). With the package [Graphics (WebGPU)](package:me.graphics.webgpu) also Windows computers without Vulkan, through Direct3D.

## When the game does not start

The game says why in a message, and in its log **`client.log`**, next to the executable. When that folder cannot be written to, the log is in the temporary folder (`%TEMP%\client.log`); the message names the place. Ask the player for that file: it begins with the computer and the versions of the game and the engine, and its last `ERROR` line is the reason. After a crash there are also `Crashes/crash-*.txt` and `.dmp` beside it.

| What the player sees | Why, and what helps |
|---|---|
| Windows says that a `.dll` was not found, or the log has `cannot open ... game.json` | only a part of the folder is there: the program was started from inside the zip, or the executable was copied alone. Unpack everything |
| `cannot start its graphics`, or nothing works on a laptop with an old card | the driver has no Vulkan 1.1: update it. Enable the package Graphics (WebGPU) for your game to reach such computers |
| `no .NET 11 or newer` | `dotnet/` is missing from the build: the build's warnings say why |
| `The C# files are from another version of the engine` | files of two versions in one folder: unpack the new version into an empty one |
| Windows says that it protected your PC | the program is not signed with a certificate: More info, then Run anyway |
| nothing at all, and there is no `client.log` | an antivirus program has stopped or removed the file |

Engines up to 0.11.2 ended without any message when the path of the game had letters outside English, such as a user called `Łukasz`. Build the game again with a newer engine.
