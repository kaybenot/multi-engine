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
- **The logo is drawn from outlines** (`EngineLogo.inl`, made by `branding/render.mjs` from the SVG): sharp in every size, no file next to the game and no texture to load before the first frame. The outlines come cut into triangles, with the letters' holes left out, and get a rim that fades to nothing: ImGui fills no shapes with holes, and this way the logo can lie over any picture and fade. The first version painted the holes in the color of the background, which only worked on a plain one.
- Not shown with `--background`, `--automation` and `--benchmark`: tools and measurements go straight to the game. Not in Play mode either, where it would cost two seconds at every start.

## The game's own picture

Added on 2026-12-30: a start screen that shows only the engine's logo says nothing about the game, and developers would turn it off for that.

- **The middle belongs to the game**, if it wants it: a picture (`ScreenLook::picture`) or a UI document (`StartScreenSettings::document`). The engine's logo then moves to a corner and gets small, 16 % of the screen's width. It is never below 10 %, or 120 pixels, and always seen in full for a second, so the license is kept with every setting. The license says so, and allows the logo to be animated and to stand next to pictures of the game.
- **One look for two screens.** `ScreenLook` (picture, background, colors, movement, bar) is part of `LoadingScreenSettings`, and the start screen takes it from the loading screen it holds. Players see both one after the other, so two sets of settings would mostly be a way to make them differ by accident. Who wants different screens has documents for both.
- **Simple settings first, documents for the rest.** A picture and a color need no knowledge of the UI Builder. A document can do everything else, and the engine only adds its logo on top. The same document can be the start screen and the loading screen: then it keeps running as the start screen leaves, and only the logo fades.
- **Movement is small and never waits for anything**: parts of the logo arrive one after another (0.8 s), pictures come a little closer, the bar runs after the real progress instead of jumping. All of it eases in and out.
- **The game's picture may be late** (it is a texture like any other): the plain background is up until it is there, three seconds at most, and the time on the screen counts from the picture. A missing one gives way to the engine's logo, with a line in the log.
- **Text on any background picture** can be read because the background color comes up from the edge where the text is.
- **The bar and its captions are the game's too**: place, size, colors, font, and words for each of the engine's steps, because "Shaders" says little to a player. A document gets the same words in `$step` and `$note`. The font comes from me.ui through `LoadingScreenHooks`, so the renderer still knows no fonts but its own.
- **The preview** in Project Settings runs the same code with a loading that is only played.

Left out: a sequence of several logos, which a document's timeline does.
