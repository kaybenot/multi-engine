# The engine's logo in your game

Multi Engine is free, and your game is yours: closed source or open, sold or given away, with nothing to pay. In return the [license](https://github.com/kaybenot/multi-engine/blob/main/LICENSE) asks for two things in every game you publish:

1. **Players see the logo "Made with Multi Engine"**, on the start screen or in the main menu.
2. **The copyright notices stay with the game**: put the engine's `LICENSE` and `THIRD_PARTY_NOTICES.md` (both in the engine's folder) next to it.

## The start screen

There is nothing to do: a built game shows the logo when it starts. The game loads behind it, and at the first launch it prepares its shaders there, with a bar that says how far it is. When the game has a [loading screen of its own](loading-screens.md) and still loads after two seconds, that one takes over; otherwise the start screen stays until the game is ready.

### With your own picture

The start screen can be yours. Project Settings → Player → **Look of the start and loading screens** shows both screens as players will see them, and changes them at once:

| Setting | |
|---|---|
| **Your picture** | your game's logo or title in the middle, best a PNG with a transparent background. "Made with Multi Engine" is then a small one in the bottom right corner |
| **Size**, **Movement** | how much of the screen it fills at most, and whether it stands still, comes closer, rises from below or breathes. It fades in and out with all of them |
| **Background picture** | covers the whole screen and comes slowly closer (*Comes slowly closer*) |
| **Background color** | without a picture, and where the picture gets darker towards the bar. Texts and the engine's logo are dark on a light color |
| **Accent color**, **Glow** | the bar, and the light in the middle of a plain background |
| **Progress** | a bar, a line along the lower edge or nothing. Its height on the screen, width, thickness, round ends and colors are yours too |
| **Captions** | what loads now, a percentage and the line that explains the first launch, each on or off, with your font, size and color |
| **Your own words** | your text for each of the engine's steps: "Lighting the lanterns" instead of "Shaders". Empty: the engine's, in English or Polish. `@loading.shaders` is a text of your [translations](package:me.ui) |

The engine's [loading screen](loading-screens.md) has the same look, so the game shows one style from its start to its last map.

Project Settings → Player → **Start screen**:

| Setting | |
|---|---|
| **Show the engine's logo** | on by default. Off: no start screen; put the logo in your menu (below) |
| **UI document** | a document of yours instead of the picture: animations, tips, anything a [loading screen's document](loading-screens.md) can do. The engine's logo stays in its corner: leave that free |
| **Engine's logo**, **Size of the engine's logo** | its corner, and its width as a part of the screen's (16 %, at least 10 %). Only with a picture or a document of yours |
| **Shown for at least** | 2 s by default, 1 s or more. Loading counts, so a game that takes longer starts no later |
| **Fade in**, **Fade out** | how softly it comes and goes |

Sizes are those of a screen 900 pixels high and grow with it. A font and `@keys` need the package [me.ui](package:me.ui).

If your picture is missing or takes too long to load, the engine's logo is shown in the middle, and the log says so.

While the logo is up, the game waits as behind any loading screen: input actions read as released, a local game stands still, and [LoadingScreenHidden](api:LoadingScreenHidden) comes when the player sees the game. Play mode in the editor does not show it, and neither do games that AI assistants run in the background or that measure their speed (`--benchmark`).

## Without the start screen: the logo in the menu

Turn the start screen off when your game has an opening of its own, and show the logo in the main menu instead. A game without a menu shows it in another place that every player sees. A list of credits that players have to open is not enough.

With [me.ui](package:me.ui): Package Manager → UI → Samples → **Engine Logo** → Import. Then, in the UI Builder, either

- add a *Template* element with `EngineLogo.meui` to your menu: the logo in the bottom right corner, or
- add an *Image* with `made-with-on-dark.png` (for dark backgrounds) or `made-with-on-light.png`, with *Image mode* *Fit*, where it suits the menu.

The same pictures are in the engine's folder, in `branding/`, as PNG and SVG files, for a menu made in another way.

Scale it, and animate it as it appears and disappears, but leave its colors, proportions and text as they are, and keep it easy to see and to read.

A build with the start screen off says in the Console that the logo belongs in the menu.

## Who does not need it

- Dedicated servers and other programs that show no picture.
- Games you have not published: prototypes, builds for testers and friends.
- Games made with version 0.11.0 or older, which were released under the MIT License.

You may also use the logo to say that your game is made with Multi Engine, on its store page for example, but not in a way that looks as if the engine's author recommended the game.
