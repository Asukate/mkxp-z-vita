# Game compatibility

Results from testing on a real PS Vita. Versions are noted for relevant fixes.
Games change between versions and editions, so your copy may behave differently.
"Runs" means the game has been played on the Vita. A few fixes were checked
only in the Vita3K emulator so far; their notes say so.

| Status | Meaning |
| --- | --- |
| ✅ Runs | Plays well in testing. |
| 🟡 Partial | Plays, with known problems or parts not yet tested. |
| ⛔ Not supported | Does not start, or stops early. |

**Frame rates:** each RPG Maker version has its own speed limit. XP games run
at up to **40 fps**, so 40 fps is full speed for an XP game; a few set their
own limit (Pokémon Uranium runs at up to 50). VX, VX Ace, 2000, 2003, MV and MZ
games target up to **60 fps** (demanding MV and MZ games often run below 60 fps
on the Vita or pause briefly when loading heavy maps and assets). Dante 98 games
run at the PC-98's 56 fps.

## RPG Maker XP, VX and VX Ace

Of these, Ao Oni, Exit Fate and Hello Charlotte EP1, EP2 and EP3 have been
played from start to finish on the Vita. The others have been played for a while
but not end to end, so problems later in those games are still possible.

| Game | Engine | Status | Notes |
| --- | --- | --- | --- |
| BLACK SOULS | VX Ace | ✅ Runs | Steam edition: achievements recorded on the Vita (0.6.1). |
| BLACK SOULS II | VX Ace | ✅ Runs | Long sessions no longer run out of memory (0.4.5). Large weapon upgrade lists render correctly and no longer fail at the texture-size limit (0.4.7). Reaches its title about 5 seconds sooner, and an interrupted save keeps the old one (0.4.9). Multi-phase boss fights no longer crash (0.5.1, [#18](https://github.com/Asukate/mkxp-z-vita/issues/18)). Steam edition: achievements recorded on the Vita (0.6.1). Smoother multi-phase boss fights with far fewer mid-battle stalls and steadier frame pacing after loading a save (0.7.0). |
| Shin Megami Tensei VX: The Genesis | VX | ✅ Runs | Loading games, 3D dungeons and crash rescue fixed in 0.4.6. |
| Pocket Mirror (original 2016 VX Ace edition) | VX Ace | 🟡 Partial | Startup crash fixed in 0.4.8. Opening room, movement, item pickup and inventory checked; later progression untested. Menus close in under half a second since 0.5.0 (up to 5 s before). Large pictures need much less memory, and the out-of-graphics-memory crash after some play, including in the Rose Labyrinth, is fixed (0.5.2, [#19](https://github.com/Asukate/mkxp-z-vita/issues/19)). |
| Hello Charlotte EP1 (English v2.0) | VX Ace | ✅ Runs | Item popup TypeError fixed in 0.4.8. Played to the true ending on 0.4.8 (itch.io version, community report), 50–60 fps; bad ending untested. Long dialogue lines no longer lose two or three letters at the right edge: text is sized as on Windows since 0.6.0. |
| Hello Charlotte EP2: Requiem Aeternam Deo (English, itch.io) | VX Ace | ✅ Runs | Played from start to finish on 0.4.8 (community report): about three hours with no failures or frame drops. |
| Hello Charlotte EP3: Childhood's End (English, version unknown) | VX Ace | ✅ Runs | Played from start to finish on 0.4.8 Alpha ([community report #16](https://github.com/Asukate/mkxp-z-vita/issues/16)): no problems or noticeable frame drops reported. |
| Ao Oni | XP | ✅ Runs | Played from start to finish. |
| Ao Oni R | VX Ace | ✅ Runs | Rooms 58–60 fps since 0.5.2 ([#20](https://github.com/Asukate/mkxp-z-vita/issues/20)); the Mines drop to about 55 fps while walking. |
| The Witch's House | VX | ✅ Runs | |
| To the Moon | XP | ✅ Runs | Slowdowns in some areas, shorter since 0.4.9. Repacks with a version picker start straight into the game (0.7.5, [#45](https://github.com/Asukate/mkxp-z-vita/issues/45); checked in the Vita3K emulator). |
| LISA: The Painful | VX Ace | ✅ Runs | Map W/A/S/D for combo attacks in Controls. |
| LISA: The Joyful | VX Ace | ✅ Runs | The archer cave runs at 60 fps since 0.5.2 (about 31 before, [#21](https://github.com/Asukate/mkxp-z-vita/issues/21)). |
| FNaF b Final Mix | VX Ace | ✅ Runs | |
| Red Hood's Woods | VX Ace | ✅ Runs | Japanese text as wide as on Windows since 0.6.0. |
| Hylics | VX Ace | ✅ Runs | Faster since 0.4.5, still slow in some areas. Crystal Beach takes about 13 seconds to load. |
| Mogeko Castle (English VX Ace edition) | VX Ace | ✅ Runs | |
| The Endless Empty | VX Ace | ✅ Runs | |
| VorlorN | XP | ✅ Runs | |
| (Mario) The Music Box 1.3.1 (itch.io) | XP | 🟡 Partial | Starts since 0.4.9 (it stopped with "Unable to load scripts" before). Title, intro and the mansion checked, including a quick save and resume; later progression untested. Picture colours fixed in 0.5.0; the picture gallery takes about 28 s to open with all 222 pictures unlocked. |
| N.P.C. Dreams | VX Ace | ✅ Runs | Faster walking and battles since 0.5.2; some frame drops remain. Map layers share one tileset copy since 0.6.0: the swamp keeps 32 MB more video memory free instead of running out. Faster maps with its layer, light and popup scripts (0.6.1). Smoother ATB battles with fewer stalls and higher frame rates (0.7.0). |
| Cat in the Box | VX Ace | 🟡 Partial | Ran at 22-32 fps; about 51-60 fps since 0.6.1 ([#35](https://github.com/Asukate/mkxp-z-vita/issues/35)), with some slowdowns left. |
| Country Girl Keiko | VX Ace | 🟡 Partial | Its menu of inner games no longer stops with a `method_added` error, and each inner game loads (0.6.1, [#33](https://github.com/Asukate/mkxp-z-vita/issues/33)); not played further. |
| Get Violated By EVERY Girl You Encounter RPG ~MAX Volume!~ | VX Ace | 🟡 Partial | The CG Gallery no longer stops with "incomplete format specifier" (0.6.1, [#32](https://github.com/Asukate/mkxp-z-vita/issues/32)); not played further. |
| The Last Sovereign 1.2.2 (itch.io) | VX Ace | 🟡 Partial | Starts since 0.6.2 ([#39](https://github.com/Asukate/mkxp-z-vita/issues/39)); it stopped with a SyntaxError before. Title and New Game checked; about 45 fps on maps with many characters. |
| Desecration of Wings 1.0.1 | VX | 🟡 Partial | Starts since 0.6.2 ([#38](https://github.com/Asukate/mkxp-z-vita/issues/38)); it stopped with a SyntaxError before. Title, New Game, its message choices and the first map checked, at 60 fps. |
| Mysta's Vore RPG | XP | 🟡 Partial | Name entry, text cut off at window edges and slow maps (18–37 fps, now the game's own 36–40) fixed in 0.5.3. Lines sized as on Windows, and the Enter that ends name entry no longer loads a save (0.6.0). Later progression untested. |
| Person of Courage | VX | 🟡 Partial | Starts since 0.5.3 ([#27](https://github.com/Asukate/mkxp-z-vita/issues/27)); it stopped with "not a PNG" before. Opening, a busy map and a battle checked; battles pause for about 2 s at the start and at the victory music. Later progression untested. |
| Finding Paradise (Steam) | XP | ✅ Runs | Starts since 0.5.0 ([#17](https://github.com/Asukate/mkxp-z-vita/issues/17)). Intro 39–40 fps, first town map 35–37 fps (XP games run at up to 40); later progression untested. |
| Exit Fate | XP | ✅ Runs | Played start to finish on the Vita, postgame bosses included (about 31 hours, 0.6.2, [#40](https://github.com/Asukate/mkxp-z-vita/issues/40)); saving, loading, controls and audio all work. Change Party screen crash fixed in 0.5.0 ([#15](https://github.com/Asukate/mkxp-z-vita/issues/15)), checked with a community save. Fonts, sky and sea noise, a stray box after some lines and a music stall fixed in 0.5.2 ([#22](https://github.com/Asukate/mkxp-z-vita/issues/22)–[#25](https://github.com/Asukate/mkxp-z-vita/issues/25)). The world map no longer turns invisible or ends the game after long sessions (0.6.0, [#31](https://github.com/Asukate/mkxp-z-vita/issues/31)). Busy maps no longer pause briefly every few seconds (0.6.1). Lava glows on every tile (0.6.2, [#37](https://github.com/Asukate/mkxp-z-vita/issues/37)). |
| King Exit | VX Ace | 🟡 Partial | Langscore translation loading no longer runs out of memory at startup (0.6.2, [#36](https://github.com/Asukate/mkxp-z-vita/issues/36)); English edition reaches title in testing. Older Langscore builds such as Japanese 3.0.0j no longer stop with an `ArgumentError` in `changeLanguage` (0.7.0, [#42](https://github.com/Asukate/mkxp-z-vita/issues/42)). Later progression untested. |
| Orc Strike (trial) | VX | 🟡 Partial | Starts and its first battle plays through since 0.6.0 ([#29](https://github.com/Asukate/mkxp-z-vita/issues/29)); it stopped with a NoMethodError before. Later progression untested. |
| A New Game (RJ273807, Chinese translation) | VX Ace | 🟡 Partial | Starts since 0.4.9 (it stopped with "class variable access from toplevel" before). Later progression untested. |
| Vitamin Quest 2ND Attract | VX Ace | 🟡 Partial | Starts since 0.7.5 ([#51](https://github.com/Asukate/mkxp-z-vita/issues/51)); it ran out of memory loading its very large event data before. Checked in the Vita3K emulator; not yet played on a Vita. |
| Princess of Zeven | VX Ace | 🟡 Partial | A standing picture no longer stays on screen after its scene ends (0.7.5, [#52](https://github.com/Asukate/mkxp-z-vita/issues/52)). Not played further. |
| Kodachi | VX Ace | 🟡 Partial | The title screen draws (0.7.5, [#53](https://github.com/Asukate/mkxp-z-vita/issues/53)): HardRPG stands in for the Windows picture DLL it uses. Checked in the Vita3K emulator; not yet played on a Vita. |
| Bible Violet | VX Ace | 🟡 Partial | Maps, characters and darkness draw (0.7.5, [#55](https://github.com/Asukate/mkxp-z-vita/issues/55)). Checked in the Vita3K emulator; not yet played on a Vita. |
| Demoness Litty (English translation) | VX Ace | 🟡 Partial | Its translation's broken event scripts and text codes no longer stop the game (0.7.5, [#54](https://github.com/Asukate/mkxp-z-vita/issues/54)). Checked in the Vita3K emulator; not yet played on a Vita. |
| Didnapper | VX Ace | 🟡 Partial | Video scenes play and pictures over 4096 pixels draw (0.7.5, [#57](https://github.com/Asukate/mkxp-z-vita/issues/57)). Checked in the Vita3K emulator; not yet played on a Vita. |

## RPG Maker 2000 and 2003 (EasyRPG)

These run through the bundled EasyRPG Player.

| Game | Engine | Status | Notes |
| --- | --- | --- | --- |
| OFF | 2000/2003 | ✅ Runs | |
| Ib | 2000/2003 | ✅ Runs | |
| Yume Nikki | 2000/2003 | ✅ Runs | |
| Flow | 2000/2003 | ✅ Runs | |

## RPG Maker Dante 98 and Dante 98 II

Dante 98 games (PC-98) run natively on HardRPG's port of
[OpenDT](https://github.com/MaxSignal/OpenDT), straight from their disk image
(`.hdi`, `.fdi`, `.d88` and similar) or from the game's own files, with the
same in-game menu, controls, screen filters and fast forward as other games.

| Game | Engine | Status | Notes |
| --- | --- | --- | --- |
| Peret em Heru: For the Prisoners | Dante 98 | ✅ Runs | Played on the Vita from its disk image at full speed, with sound and saving. |
| Corpse Party (1996) | Dante 98 | 🟡 Partial | The PC-98 original by Kenix Soft, from its `.hdi` disk image. Plays at full speed with sound and saving; later parts untested. |

## Pokémon Essentials

> [!NOTE]
> **Pokémon Essentials support is new in 0.5.2.** These games start and play,
> but some maps and battles run below the game's own speed limit, and
> progression has not been tested far.

| Game | Engine | Status | Notes |
| --- | --- | --- | --- |
| Pokémon Uranium | XP (Essentials) | 🟡 Partial | Starts, loads saves and plays at 30–50 fps depending on the map. Progression untested. |
| Pokémon Insurgence | XP (Essentials) | 🟡 Partial | Reaches its title and gameplay. Progression untested. |
| Pokémon Iberia | XP (Essentials) | 🟡 Partial | Starts since 0.7.5 ([#61](https://github.com/Asukate/mkxp-z-vita/issues/61)). Checked in the Vita3K emulator; not yet played on a Vita. |
| Pokémon Reborn | XP (Essentials) | 🟡 Partial | Starts since 0.7.5. Checked in the Vita3K emulator; not yet played on a Vita. |
| Pokémon Nova | XP (Essentials) | 🟡 Partial | Starts since 0.7.5. Checked in the Vita3K emulator; not yet played on a Vita. |
| Pokémon Infinite Fusion | XP (Essentials) | ⛔ Not supported | Its data is larger than the memory the Vita gives the game; needs memory work. |

## RPG Maker MV and MZ (early alpha)

> [!NOTE]
> **RPG Maker MV and MZ support is new in 0.7.0 and is in early alpha testing.**
> Frame rates below are from HardRPG 0.7.5 on a real Vita, on the maps and
> battles its test runs visit.
> Games run natively on a built-in V8 JavaScript and vitaGL runtime. None of the
> games below have been played from start to finish yet, and frame drops,
> loading stalls, memory limits and plugin incompatibilities can still happen.

| Game | Engine | Status | Notes |
| --- | --- | --- | --- |
| Fear & Hunger | MV | 🟡 Partial | Starts and plays (up to ~50–60 fps in lighter areas and menus; battles about 53 fps since 0.7.5, with occasional loading stalls). The white strips at the right and bottom edge of foggy maps are gone (0.7.5). Later progression untested. |
| Fear & Hunger 2: Termina | MV | 🟡 Partial | Starts and plays. Busy maps went from about 36 to 50 fps and battles from 42 to 51 fps in 0.7.5; battles stay smooth in long sessions, and the item menu no longer crashes ([#46](https://github.com/Asukate/mkxp-z-vita/issues/46), [#59](https://github.com/Asukate/mkxp-z-vita/issues/59)). Startup is still long. Later progression untested. |
| The Coffin of Andy and Leyley | MV | 🟡 Partial | Starts and plays around 57–60 fps in tested areas, with brief stalls on map changes and auto-saves. Later progression untested. |
| Felvidek | MV | 🟡 Partial | Starts and plays; opening video playback, large collision maps and saving checked, battles about 58 fps, with occasional loading stalls. Later progression untested. |
| Trench Face | MV | 🟡 Partial | Starts and plays around 60 fps between map transfers, with short stalls on map changes. Battles run at about 50 fps (0.7.5). Later progression untested. |
| Look Outside | MZ | 🟡 Partial | Starts and plays with streaming audio fixes; later progression untested. |
| Saihate Station | MZ | 🟡 Partial | Starts and plays (unpacked from its Electron archive); native APNG playback and Unicode text work. About 51 fps in the opening since 0.7.5 (36 before). Later progression untested. |
| Your Turn To Die | MV | 🟡 Partial | Starts since 0.7.5 ([#47](https://github.com/Asukate/mkxp-z-vita/issues/47)). The touchscreen works as a mouse: a tap clicks, a two-finger tap is a right-click, and an arrow shows where the game sees the pointer. Tested areas 52–60 fps. Later progression untested. |
| Idol of Fear | MV | 🟡 Partial | No longer stops after the title screen (0.7.5, [#44](https://github.com/Asukate/mkxp-z-vita/issues/44)). Most tested areas 52–60 fps; the Catacombs Depths and the Ceremonial site run at about 28–35 fps. Later progression untested. |
| Noelle Does Her Best! | MV | 🟡 Partial | The menu opens and the game runs at 59–60 fps after loading a save (0.7.5, [#50](https://github.com/Asukate/mkxp-z-vita/issues/50)). Later progression untested. |
| Escaped Chasm | MV | 🟡 Partial | Its WebM videos play, and waiting for a button no longer slows the game to a crawl (0.7.5, [#64](https://github.com/Asukate/mkxp-z-vita/issues/64)). Maps run at 59–60 fps. One stretch of a heavy video lags. Later progression untested. |
| Karryn's Prison | MV | 🟡 Partial | Starts and plays: maps about 55 fps. It can run out of memory in its menus and stop with an error report, so it is not playable for long yet. |
| Nymphomania Paradox | MV (1.4) | 🟡 Partial | Gets past the loading screen since 0.7.5 ([#49](https://github.com/Asukate/mkxp-z-vita/issues/49)), like other MV games older than 1.5. Checked in the Vita3K emulator; not yet played on a Vita. |

## Tested a game?

Tell us about any game you play, **even if it runs fine with no problems**.
There are far more RPG Maker games than can be tested by hand, and every
report helps this list grow.

Open an [issue](https://github.com/Asukate/mkxp-z-vita/issues) with:

- the game's name, and where you got it (Steam, itch.io, a free download)
- the HardRPG version
- how it went: runs well, or what did not work

If something went wrong, an exported error report and a save file from just
before the problem make it much easier to fix; see
[Something went wrong?](../README.md#something-went-wrong).
