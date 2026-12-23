# Native HardRPG launcher

HardRPG uses a C++ launcher with a FreeType text canvas and an
SDL/vitaGL presenter. Browsing does not initialize Ruby, the RGSS game renderer
or OpenAL. Games continue to use the same RGSS runtime.

It is the only launcher: the Ruby/RGSS picker of 0.2 was retired after 0.3.1.
Its library, settings, game/save identities and ZIP caches are read
unchanged, so a library set up with it keeps working. The default Title ID is
`HARDRPG01`. See [BUILDING.md](BUILDING.md) for the container and packaging
commands.

## Library and navigation

Home shows the library as a cover carousel, a grid or a list. In the carousel
Left/Right move between games and Cross plays the focused one, or opens a
collection (Circle goes back out). Square opens the game's details in place.
The card after the last game adds games.

The list shows names only: no art loader, hero picture, title music or
automatic game-info lookup, and the release check waits until the player has
been idle for 5 seconds. Up/Down move a row, Left/Right a page of ten, Cross
plays, a tap picks or plays and a vertical drag scrolls. Carousel and grid load
their pictures and music only when switched to.

Each full scan saves the library to `library-snapshot.txt` (only when it
changed). A start shows that list at once and scans the card again on a worker
thread; moving around and opening game details or menus use the saved list
without waiting for the scan to finish. Without a saved library, or with a
damaged one, the start scans first. RPG Maker MV and MZ games appear in their
own engine tabs and launch through `app0:/mvmz.self` (early alpha support).

- Up reaches the toolbar: view (carousel, grid, list), Add games, search and filter.
  Up again reaches the top bar's About and Settings (the gear). L/R switch the
  engine tabs.
- Select opens the Vita keyboard to search by display name; Circle clears the
  search.
- Triangle opens the game's options: favourite, artwork for this game or all
  games, game settings and rename. Rename changes the display name without
  renaming files, caches or saves; a blank name restores the original. Names
  persist in `game-names.json`.
- Game settings hold controls, display, audio/MIDI, performance metrics, RTP
  locations, game information, Play and Remove from library. Circle returns to
  the same game.
- The filter panel hides engines, shows favourites or unplayed games only, and
  sorts by recent play, name, play time or size (choosing the same sort
  reverses it). Its header adds up the size of the games shown.
- The library scans automatically on each fresh app boot, including extra
  search folders. Start opens the storage browser; Square scans its folder
  and adds references without moving game files.
- Touch: swipe the carousel; tap a card to focus it, again for its details and
  again to play. The toolbar, top bar and hint bar are tappable. On other
  screens, tap a row to focus it and tap it again to open it.

Folders and ZIP games show engine labels (XP, VX, VX Ace, 2000/2003, MV, MZ
and Dante 98). ZIP metadata is inspected
without extraction. Launching shows a Starting game panel immediately; ZIP
preparation displays progress and can be cancelled. Completed working copies
are reused and never automatically evicted. See [library and save details](../launcher/README.md).

## Storage

Settings -> Storage lists every game by size, largest first, with its engine,
play time and, for a ZIP game, the size of its unpacked copy. Above the list, a
card for each storage device that holds games shows the games, HardRPG's own
files (artwork, save backups, RTPs, caches), everything else and the free
space. Cross opens the game's settings, where it can be removed; Circle comes
back to the list. Square measures every game again.

Sizes also show in a game's details, in the list view, in Game information and
in the question before deleting a game's files. They are kept in
`game-sizes.txt`. A thread at the lowest launcher priority measures games new
to the library once the player has been idle for 2 seconds (5 in the list
view); opening Storage measures all of them once after each start. Measuring
stops before a game starts or its files are deleted. A game inside a listed
collection counts once in the totals.

## Sound

The launcher has its own interface sounds (moving, opening, going back,
starting a game) and plays the highlighted game's title music once the
focus has stayed on it for a moment. The music fades between games and
fades out when a game starts. Settings -> Sound turns each on or off and
sets its volume; the choices persist in `launcher-preferences.json`.

The music comes from the game's own files; nothing is downloaded. For RPG
Maker XP, VX and VX Ace it is the title BGM named in `Data/System.*`, loose
or inside the encrypted archive, played from `Audio/BGM`; for 2000/2003 the
title music in `RPG_RT.ldb`, from `Music/`. OGG (with its loop tags), MP3
and WAV play; MIDI titles stay silent. When the named track is missing (for
example, it is in the RTP), a track with "title" in its name is used. A
`hardrpg-theme.ogg`, `.mp3` or `.wav` in the game folder overrides the
choice. ZIP games play once unpacked.

Sound runs on its own threads and the Vita's BGM audio port, without
OpenAL; it stops before a game starts. The interface sounds are generated by
`launcher/art/tools/make_sfx.py` (see `launcher/art/README.md`).

## Settings and errors

Settings contains global defaults and shared library preferences, including
**Library opens in** (last used, carousel, grid or list). Game settings
opened with Triangle save per-game overrides for display, audio/MIDI and metrics.
Square on an override restores inheritance from the global default. Existing
config fields are preserved. Wrapped single-game ZIPs can be configured before
launch without extracting the archive; collections must be opened first.

Display settings control aspect ratio, scaling and filtering. Extra game
folders and custom RTP folders, collections or ZIPs persist in the same path
files the 0.2 picker used. RTP inspection results are cached during the
launcher session; Triangle or a changed path refreshes detection. Missing RTP
shows a message before game preparation or restart.

Settings -> Game error history lists retained errors newest first, with the
game name and UTC timestamp. Cross opens a trace. Square exports the selected
report to `ux0:/data/hardrpg/reports/error-000001.txt` with a unique number.
Retrieve it with VitaShell USB or FTP to share a bug report. A write failure is
shown explicitly. Reports include the version, backend, engine and source
build identifier plus the retained trace; game data, saves and network settings
are not collected. A native crash without a trace cannot be listed.

Crash rescue (Performance and speed, global, per game and in the in-game
menu; on by default) has the game's own save code make an in-memory copy at
each map change and battle start, written by a background thread to
`ux0:/data/hardrpg/rescue/`, never to the save slots. Map data the game has not
changed is stored by reference and checked with a fingerprint when the copy is
made and again at resume. After an error, a closed app or a power loss,
starting that game offers Resume, Start normally or Discard. Saving in the game
drops the copy.

Hold L+R+Select in a game, or choose Back to library in the in-game menu, to
return to the launcher. With crash rescue on, the game is copied where it is
and the launcher offers Resume where you left. Handled script failures also return to the menu. The splash
appears only on a fresh app launch. About includes dated release notes.

## Languages and the welcome guide

The launcher is in English, Spanish, Brazilian Portuguese, Japanese and
Simplified Chinese. Settings ->
Language switches at once (Left/Right or Cross) and is kept in
`launcher-preferences.json`; until one is chosen the launcher follows the
Vita's system language. Texts are written in English in the code and looked
up in the table in `src/native_launcher/i18n.cpp` (with Japanese and
Simplified Chinese in `src/native_launcher/i18n_cjk.inc`); a text missing there
shows in English. In-app release notes stay in English. Text is drawn with the
full Liberation Sans (`font.ttf`, Latin, Greek and Cyrillic), WenQuanYi Micro
Hei (`font-cjk.ttf`, Japanese and Chinese) and Rajdhani for titles; the
launcher tests check that every translation has its glyphs.

On the first start a short welcome guide shows: language, where games go
(with an example folder list and what ZIP games cost), the RTP (the folder
names it looks for), the library view, a few defaults and game info. Cross
moves on, Circle goes back, Start skips it. On the view slide Left/Right pick
the carousel, the grid or the list. Finishing or skipping it records `welcomeSeen` in
`launcher-preferences.json`; Settings -> Welcome guide shows it again.

The library view is kept there too (`homeView`): the toolbar's view button and
the guide both save it. `homeStartView` (Settings -> Library opens in) picks
the view at start; "Last used" opens the view used last. `homeGrid` is still
written so 0.4.0 keeps its choice.

Text can show button icons: `<cross>`, `<circle>`, `<square>`, `<triangle>`
draw the face button icons and `<start>`, `<select>`, `<l>`, `<r>` and the
arrows a small badge. Translations must keep the same tokens (tested).

## Rendering and keyboard integration

The launcher is a GPU scene of image quads; text is drawn on the CPU into
cached layers only when it changes, and the memory-backed font and glyph
bitmaps are cached. The Vita keyboard composites over the scene each frame and
waits for presentation.
A native-only linker adapter directs the pinned vitaGL common-dialog update to
the next presented buffer. Review this adapter when changing vitaGL because it
uses that backend's internal buffer symbols.

## Desktop iteration

Linux prerequisites: a C++ compiler, pkg-config, PhysicsFS, FreeType, libpng,
SDL2 and GLESv2 development libraries; libjpeg-turbo, libwebp and libcurl for
artwork.

```bash
python3 scripts/preview-native-launcher.py --work /path/to/native-preview --demo
python3 scripts/preview-native-launcher.py --work /path/to/native-preview --demo \
  --keys up,up,cross --screenshot /path/to/about.png
```

The metadata-only demo builds and runs the production model, UI and canvas.
Arrow keys navigate, Enter selects, Escape goes back, Space is Square, R is
Triangle (the game's options), F is Select, Q and E are L and R, and Tab is
Start. The mouse stands in for the touch screen. Use `--data-root` for a copied test library and
`--browse-root` for another host folder. Launch prepares a ZIP if needed,
writes a host handoff and closes the preview; it does not run a Vita game.
Keep preview libraries separate from original game data.

```bash
./scripts/test-native-launcher.sh /path/to/test-output
```

The first builds the desktop host and runs the launcher's three suites: the
UI and library tests (`tests/native-launcher.py`), the artwork downloader
against canned Steam, RAWG and VNDB replies (`tests/art-fetch.cpp`, no
network), and the cover cache (`tests/art-loader.cpp`). They need the
development packages for SDL2, GLES2, PhysFS, FreeType, libpng,
libjpeg-turbo, libwebp and libcurl; CI does not run them yet.

Host checks and an offscreen GLES render test cover the launcher state and
presentation paths. Physical-Vita results are recorded in
[VALIDATION.md](VALIDATION.md).
