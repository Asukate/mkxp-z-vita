# HardRPG 0.7.0 Alpha

<!-- picture: GitHub only --><p><img src="https://raw.githubusercontent.com/Asukate/mkxp-z-vita/v0.7.0-alpha/docs/images/070-mvmz-library.png" width="100%" alt="The HardRPG library with Fear & Hunger, Termina and Felvidek"></p>

**RPG Maker MV and MZ games now play on your Vita:** Fear & Hunger,
Fear & Hunger 2: Termina, The Coffin of Andy and Leyley, Look Outside,
Felvidek, Trench Face and Saihate Station have been tested so far. This
is their first alpha: copy an MV or MZ game into `games/`, try it, and
tell us how it runs. Every report helps get more games working, fast.

## RPG Maker MV and MZ (early alpha)

- **Report every game you try:** even the ones that run well. Open
  github.com/Asukate/mkxp-z-vita/issues, then **MV / MZ game report**.
  Say the game, its version and how far it got. A save helps a lot.
- **Where games go:** copy the whole game folder into
  `ux0:/data/hardrpg/games/` like any other game, with no MV or MZ
  subfolder. For example:
  `ux0:/data/hardrpg/games/Fear & Hunger/www/` (MV) or
  `ux0:/data/hardrpg/games/Look Outside/index.html` (MZ). No RTP is
  needed. The games show up in the library's new MV and MZ tabs.
- **Same in-game menu as other games:** controls, display, cheats, the
  keyboard, fast forward, volume boost and crash rescue. On games that
  fill the screen, the menu and keyboard buttons sit in a dock that
  hides by itself.
- **Tested so far:** Fear & Hunger, Fear & Hunger 2: Termina, The Coffin
  of Andy and Leyley, Felvidek, Trench Face, Look Outside and Saihate
  Station start and play. None has been played to the end yet.
- **Expect problems:** heavy maps and battles run below 60 fps, big maps
  and pictures can pause the game while they load, and some plugins may
  not work. When a game stops, HardRPG shows the error back in the
  library. Settings, Game error history, then Square exports it as a
  file to attach to your report.
- **Open source:** the runtime is built on V8, and its source is in this
  repository under `backends/mvmz/`, like the other engines.

<!-- picture: GitHub only --><p><img src="https://raw.githubusercontent.com/Asukate/mkxp-z-vita/v0.7.0-alpha/docs/images/070-mvmz-covers.png" width="100%" alt="Fear & Hunger, Termina, The Coffin of Andy and Leyley, Look Outside, Saihate Station, Trench Face and Felvidek"></p>

## Fixes

- **Japanese text** (#41): fonts with built-in bitmap sizes, such as
  MS Gothic, draw smooth text instead of stripes. A game's own `.ttc`
  and `.otc` fonts in its `Fonts` folder load under all their names.
  Japanese text in a font that has no Japanese draws from the bundled
  Japanese font instead of disappearing.
- **King Exit 3.0.0j** (#42) and other games with an older Langscore
  translation: no longer stop with an ArgumentError at the start.

## Faster

- **Battles:** BLACK SOULS II, N.P.C. Dreams and other VX Ace games
  with ATB or many battle phases pause much less and run faster. Item
  and skill lists open faster.
- **After loading a save,** VX Ace games run steadier from the first
  steps. Loading takes about a second longer in big games.

## Launcher

- **Resume from crash** shows a picture of the moment it returns to.
- **Game details and menus** open at once after returning from a game,
  without waiting for the library to be checked again.
- **WOLF RPG game folders** no longer show up as folders of games.
- **Faster in-game keyboard** drawing.
- **New welcome guide** for first-time players: which engines are
  supported, the in-game buttons, crash rescue and save backups, and the
  MV/MZ alpha.

## Compatibility

- **Exit Fate** (#40) has been played start to finish on the Vita,
  postgame included.

## Updating

- **VitaDB Downloader, NeoVitaDB Downloader or VitaForge:** search
  for HardRPG on the Vita and install the update from there. The
  stores can take a few hours or more after the GitHub release to
  show the new version.
- **GitHub:** download HardRPG-0.7.0.vpk from the release page and
  install it over HardRPG.

Either way, it keeps the same application ID and your game folders,
saves and settings stay.

This is still an alpha: compatibility and speed vary by game. See
the [compatibility list](COMPATIBILITY.md).

## Enjoying HardRPG?

- **Star it on GitHub:** a star at github.com/Asukate/mkxp-z-vita
  helps other PS Vita players find HardRPG.

<!-- c3f063aac730cfa631355c1def5bbccca763aa8a74d2674348f67124c414d984 -->
