# HardRPG 0.7.5 Alpha

**Faster MV and MZ games, and fixes for 15 reported games.** MV and MZ
games now draw on their own CPU core, start faster and use less
memory. More RPG Maker games start, and the in-game menu follows your
Vita's Circle/Cross setting.

## RPG Maker MV and MZ

- **Save anywhere:** the in-game menu (L+R+Start) has six save-state
  slots. Square saves where you stand on a map, even where the game
  does not let you save, and the confirm button loads the slot, even
  in the middle of a battle. They are kept apart from the game's own
  saves.
- **Faster:** drawing runs on its own CPU core, and many common
  plugins (YEP, VisuStella, Olivia, Terrax lights, PrettySleekGauges)
  do less work each frame. Fear & Hunger 1 and 2 battles and menus
  are faster, screen fades run at full speed, and the Fear & Hunger 2
  item menu no longer crashes (#46, #59). In Fear & Hunger 2,
  climbing a ladder no longer shows another character for a moment,
  and battles stay smooth in long sessions.
- **Faster start and lower memory use:** boot, the database load and
  music start sooner, and big games keep more memory free.
- **Resume from crash** saves smaller snapshots less often, so games
  with huge event data no longer pause for it.
- **Idol of Fear** (#44): no longer stops after the title screen.
- **Your Turn To Die** (#47): the touchscreen works as a mouse. A tap
  clicks where you touch, a two-finger tap is a right-click, and a
  pointer arrow shows where the game sees the mouse.
- **Noelle Does Her Best!** (#50): the menu opens, and games with
  thousands of files in one folder open them fast. Games run at full
  speed after loading a save.
- **Older MV games** (before MV 1.5), such as Nymphomania Paradox
  (#49), get past the loading screen.
- **Harem in Another World** (#63): no longer runs out of memory while
  loading its translation.
- **Escaped Chasm** (#64): its WebM videos play, and waiting for a
  button press no longer slows the game to a crawl.
- **WebP pictures, autoplay videos** and more browser features that
  plugins use.
- **Encrypted games:** when a game needs a decryption key, a guide
  explains where to put it.

## RPG Maker XP, VX and VX Ace

- **Vitamin Quest 2ND Attract** (#51): starts. Games with very big
  data files use less memory.
- **Princess of Zeven** (#52): a standing picture no longer stays on
  screen after its scene ends.
- **Kodachi** (#53) and **Bible Violet** (#55): the title screen,
  maps, characters and darkness draw. HardRPG stands in for the
  Windows picture DLLs these games use.
- **Demoness Litty** (#54): its translation's broken event scripts and
  text codes no longer stop the game.
- **Didnapper** (#57): the video scenes play and pictures wider or
  taller than 4096 pixels draw.
- **Pokémon Iberia** (#61), **Pokémon Reborn** and **Pokémon Nova**:
  start.
- **To the Moon** repacks (#45) with a version picker start straight
  into the game.
- **N.P.C. Dreams:** QuickSkill no longer starts another turn after a
  battle ends.
- **LonaRPG and other big VX Ace games:** no longer freeze the Vita
  when graphics memory runs low on a map change. Very large map
  pictures load in pieces.
- **Faster:** VX Ace games start faster, and Continue and Load screens
  with many saves open sooner.

## Everywhere

- **Circle or Cross** (#56): the launcher and HardRPG's own menus in
  every engine (L+R+Start menu, cheats, keyboard) confirm with the
  button your Vita uses. Games keep their own controls.
- **CPU speed setting** in Settings, and an opt-in power log.
- **The stats overlay** in MV and MZ games shows the full stats.
- **Background art** in the launcher changes without a flash.
- **DLsite games** whose folder or title has the product code (RJ...)
  get the right artwork and details.
- **Fewer files on your memory card:** MV and MZ games no longer write a
  log for every session. A log is written only when a game stops with
  an error, and only the newest 5 are kept.

## Updating

- **VitaDB Downloader, NeoVitaDB Downloader or VitaForge:** search
  for HardRPG on the Vita and install the update from there. The
  stores can take a few hours or more after the GitHub release to
  show the new version.
- **GitHub:** download HardRPG-0.7.5.vpk from the release page and
  install it over HardRPG.

Either way, it keeps the same application ID and your game folders,
saves and settings stay.

This is still an alpha: compatibility and speed vary by game. See
the [compatibility list](COMPATIBILITY.md).

## Support HardRPG

HardRPG is free and made by one person, and this release alone took more than
a week and a half of daily work. A star helps more players find it. Sponsoring,
monthly or one-time, pays for the time and tools that bring more games and
engines to the Vita: Pokémon games, bigger games, and every new MV and MZ
release.

- **Star:** press Star at the top of github.com/Asukate/mkxp-z-vita.
- **Sponsor:** github.com/sponsors/Asukate, monthly or one-time, any amount.

<!-- --><p align="center"><a href="https://github.com/Asukate/mkxp-z-vita"><img src="https://github.com/Asukate/mkxp-z-vita/raw/v0.7.5-alpha/docs/images/how-to-star.gif" width="440" alt="How to star HardRPG"></a> <a href="https://github.com/sponsors/Asukate"><img src="https://github.com/Asukate/mkxp-z-vita/raw/v0.7.5-alpha/docs/images/how-to-sponsor.gif" width="440" alt="How to sponsor HardRPG"></a></p>

<!-- ea82c1e52020b12e93b0b9c0bd794a2f9c2a31e102f4cae5b837349f083cb5e0 -->
