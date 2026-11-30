# HardRPG 0.6.2 Alpha

New: fixes for games that stopped at the start, Exit Fate's lava
and a smoother launcher.

## Fixes

- **The Last Sovereign** (#39): now starts. It stopped at boot with
  a SyntaxError, from a comma before `end` that Ruby 1.9 accepted.
- **Desecration of Wings** (#38): now starts. It stopped at boot with
  a SyntaxError from older Ruby 1.8 code in its text system,
  including code the game runs while playing.
- **Exit Fate lava** (#37): every lava tile now glows and changes
  colour, not only the tiles at the edges.
- **VX and VX Ace games that stopped at the start**, such as Sheryl
  The Alchemist of the Island Ruins, Queen Diary, Pain sharing and
  Servant Valkyrie: their screen-size scripts now get the desktop
  size they ask Windows for.
- **King Exit and other games translated with Langscore:** no longer
  run out of memory while loading their translation at the start.
- **Older games that use TRUE, FALSE or NIL** no longer stop with an
  "uninitialized constant" error.
- **A black bar over the left of the screen** in games with a sight
  limit around the player no longer appears.
- **A rare crash or hang while a game starts** is fixed.

## Launcher

- **Smoother:** the launcher holds 60 fps in every view, including
  the grid, the list, filters and game details.

## Updating

- **VitaDB Downloader, NeoVitaDB Downloader or VitaForge:** search
  for HardRPG on the Vita and install the update from there. The
  stores can take a few hours or more after the GitHub release to
  show the new version.
- **GitHub:** download HardRPG-0.6.2.vpk from the release page and
  install it over HardRPG.

Either way, it keeps the same application ID and your game folders,
saves and settings stay.

This is still an alpha: compatibility and speed vary by game. See
the [compatibility list](COMPATIBILITY.md).

## Enjoying HardRPG?

- **Star it on GitHub:** a star at github.com/Asukate/mkxp-z-vita
  helps other PS Vita players find HardRPG.

<!-- 4fa1f207dde40a8a20b5f864b955fd2dad49fc7dbce47464386a29e60044a4df -->
