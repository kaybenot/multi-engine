# Multi Engine logo

An M that holds the core: the server in the middle, players on both sides.

| File | Use |
|---|---|
| `icon.svg`, `icon-16.svg` | the icon of the engine and its editor (`-16`: drawn on the pixel grid, for 16 and 20 px) |
| `icon-dark.svg`, `icon-dark-16.svg` | the icon of [Multi Engine Hub](https://github.com/kaybenot/multi-engine-hub), so both can be told apart on a taskbar |
| `logo-on-light.svg`, `logo-on-dark.svg` | the mark with the name, transparent background |
| `made-with-on-light.svg`, `made-with-on-dark.svg` | "Made with Multi Engine", for games: the [license](../LICENSE) asks for it on their start screen or in their menu ([how](../docs/manual/en/19-engine-logo.md)). PNG files are in `generated/` |
| `banner.svg` | the top of the README |
| `social-preview.svg` | the picture GitHub shows for links (repository Settings > General > Social preview) |
| `avatar.svg` | square with no rounded corners: a Discord server, a webhook, any avatar that gets cut to a circle |

Colours: blue `#2f6fed`, amber `#ffb224`, ink `#12151c`, white. The name is set in [Chakra Petch](https://fonts.google.com/specimen/Chakra+Petch) (SIL Open Font License), saved as outlines, so no font is needed.

`generated/` holds the bitmaps made from these files by `node branding/render.mjs`; run it after changing an SVG. It also writes the outlines the start screen of games draws (`packages/me.render.universal/src/EngineLogo.inl`) and the pictures of the me.ui sample *Engine Logo*. The hub repository keeps copies of `hub.ico`, `hub.icns` and `hub.png` in its `assets/`.
