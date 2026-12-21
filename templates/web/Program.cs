// The web game's entry point: the browser's .NET runtime runs this, and it starts the engine (MultiEngine.Interop.WebHost).
// The game's files are in the page's file system under /game (main.js put them there); the game's assemblies are
// listed in GameAssemblies.g.cs (generated from the game's Managed/ folder).
using MultiEngine.Interop;

return await WebHost.Run("/game", args, GeneratedGame.Assemblies);
