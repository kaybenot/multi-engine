# The start screen and the engine's license

A game made with the engine shows "Made with Multi Engine" when it starts, or in its main menu. Status: written (2026-12-29). How to use it: [manual](../manual/en/19-engine-logo.md).

## Decision

- **The license changes** from MIT to the [Multi Engine License](../../LICENSE): the text of MIT with a condition that published games show the logo. A condition added to MIT makes it another license, so it has a name of its own, and `package.json` says `LicenseRef-MultiEngine` (the SPDX way to name a license that is not in its list). Versions up to 0.11.0 stay under MIT: a license that was given cannot be taken back.
- **The engine does it for the game.** The start screen is on by default, also for projects from older versions, so nobody breaks the license by not knowing it.
- **It can be turned off**, for games with an opening of their own. The logo then goes into the main menu, and the engine says so where the switch is, in the build's log and in the project's `AGENTS.md`. Nothing is checked or blocked: the engine cannot tell what a menu shows.

Considered and left out: licenses that ask for a notice in the documentation or credits only (BSD with four clauses, zlib-acknowledgement), because players would not see it; CPAL, which asks for a logo but is copyleft, and games would have to open the engine's changes; a logo nobody can turn off, because a game must be able to have its own opening.

## The screen

`render::StartScreen` (`me/render/StartScreen.h`), used by the game client only.

- **It holds the player's [loading screen](loading-screens.md)** for as long as it has to be seen. The game waits behind it as behind any other one, so no game code needs to know about it, and the time is used: the first map loads and the first launch prepares its shaders.
- **After that time** it looks at what still loads. With a loading screen of the game's own it leaves to that one; without, it stays with its bar until the loading screen ends. The engine's last look at the surroundings of the camera takes a few frames and does not count: the game's own screen would only flash.
- **Time counts from the first picture**, not from the start of the process, and a long first frame counts as a quarter of a second at most.
- **The logo is drawn from outlines** (`EngineLogo.inl`, made by `branding/render.mjs` from the SVG): sharp in every size, no file next to the game and no texture to load before the first frame. The letters' holes are painted in the color of the background, so the logo fades by mixing its colors with the background's, and only then the background fades.
- Not shown with `--background`, `--automation` and `--benchmark`: tools and measurements go straight to the game. Not in Play mode either, where it would cost two seconds at every start.
