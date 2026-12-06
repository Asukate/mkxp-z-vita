# MZ compatibility assets (shipped in the VPK under `mz/`)

These files let the runtime boot RPG Maker MZ games WITHOUT modifying the
game directory. They are loaded by the MZ branch of `bootGame()` in
`src/vita_main.cpp`, which activates when `<root>/js/rmmz_core.js` exists.
MV games take the stock path and are unaffected.

## Files

- `pixi-legacy-5.2.4.min.js` — official PixiJS Legacy build, exact-match for
  the stock MZ template's Pixi version (newdata ships Pixi 5.2.4).
  Loaded INSTEAD OF the game's `js/libs/pixi.js` (WebGL-only, unusable here).
  MIT licensed, (c) PixiJS contributors. Source:
  https://pixijs.download/v5.2.4/pixi-legacy.min.js
- `pixi-legacy-5.3.12.min.js` — same, exact-match for Look Outside (ships
  Pixi 5.3.12). The boot branch picks the bundle matching the game's own
  `js/libs/pixi.js` header version, falling back to 5.2.4. Source:
  https://pixijs.download/v5.3.12/pixi-legacy.min.js
- `mz_adapter_early.js` — loaded after pixi-legacy, before `rmmz_*.js`:
  real HTMLCanvasElement/HTMLImageElement/... prototypes (pixi v5 resource
  detection), 2D color translation, Uint8Array statics, QuickJS/V8 parity
  (`Function.prototype.fileName/lineNumber` writable).
- `mz_adapter_late.js` — loaded after `rmmz_*.js` + `plugins.js`, before
  `SceneManager.run`: particle capability downgrade, filesystem save driver,
  DOM shims, Tilemap.Layer + WindowLayer canvas rendering.
- `mz_font_fallback.ttf` — Noto Sans Regular (SIL Open Font License 1.1)
  substituted at runtime under the `rmmz-mainfont` / `rmmz-numberfont`
  family names. stb_truetype cannot parse the WOFF faces MZ ships, so game
  fonts are NOT used; no game file is modified. Source: Noto fonts
  (https://fonts.google.com/noto), selectable metrics-compatible face.

## Deliberately unsupported (reported, not faked)

The late adapter publishes `window.__mzproto`:

- Effekseer particle rendering (the shipped JS build needs WebGL + wasm):
  disabled. Stock animation delay, sound/flash timing and completion remain
  active without an effect handle; shader-based flashes still need rendering support.
- Saves: persistent compressed strings through the game-relative filesystem
  localforage driver in `save/.mz-store`.
- WOFF webfonts: substituted with the fallback TTF above.
- `PIXI.filters.ColorFilter` and other shader filters: not supported by
  the Canvas2D backend (see feasibility report).
