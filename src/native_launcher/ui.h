#pragma once
#include "achievement_fetch.h"
#include "achievements.h"
#include "art_fetch.h"
#include "i18n.h"
#include "image.h"
#include "model.h"
#include "save_backups.h"
#include "sounds.h"
#include "storage_usage.h"
#include "update_check.h"
#include <map>
#include <memory>
#include <set>

namespace hardrpg {
enum class Button {
  None,
  Up,
  Down,
  Cross,
  Circle,
  Square,
  Triangle,
  Left,
  Right,
  Start,
  Select,
  L,
  R,
  Paths
};
// Home is the home screen; Settings and About are sheets over it.
// Cross and Circle exchanged when Circle confirms (the Confirm button
// setting): the screens treat Cross as "confirm" and Circle as "back".
// Applied to each press, after edges are found on the real buttons, so a
// press that changes the setting is not seen again under the new mapping.
inline Button confirmSwapped(Button b) {
  if (!confirmIsCircle())
    return b;
  return b == Button::Cross ? Button::Circle : b == Button::Circle ? Button::Cross : b;
}
enum class Focus { Home, Settings, About };
enum class Page {
  Home,
  Display,
  Rtp,
  Folders,
  Errors,
  Metrics,
  Controls,
  Updates,
  Game,
  Audio,
  GameInfo,
  Remove,
  Keys, // artwork source keys
  Sound,
  Rescue, // a game left a crash rescue: resume from it, start normally, discard
  Cheats,  // over a running game: the game's script owns these pages (see UI::cheat)
  Saves,        // a game's backed up saves, one row per save file
  SaveVersions, // the kept versions of one save file
  SaveConfirm,  // restore, delete or adopt, asked first
  Backups,      // Settings: every game with backups, installed or not
  Achievements,
  Storage // Settings: every game by size, and how full the card is
};
enum class BrowseMode { Games, Rtp, Folder };
// The home screen: a centred cover carousel over the library, with an
// in-place details panel, an options menu and a filter panel. The grid shows
// covers five across; the list shows names only, with no pictures, title
// music or game info lookups, so it starts and moves the fastest.
struct Home {
  enum Sort { Recent, Name, PlayTime, Size, SortCount };
  enum Panel { NoPanel, Filter, Options, Artwork };
  enum Zone { Shelf, Toolbar, Top };
  enum View { Carousel, Grid, List, ViewCount };
  int view = Carousel;
  bool grid() const { return view == Grid; }
  bool list() const { return view == List; }
  int sort = Recent, direction = 1;
  bool favouritesOnly = false, unplayedOnly = false;
  unsigned hiddenEngines = 0; // bit n hides format n (1 XP ... 4 2000/2003)
  double position = 0;        // animated carousel position, in cards
  int target = 0;             // the card the carousel settles on
  bool details = false;
  double detailsAmount = 0;   // 0 shelf centred, 1 details open
  // In the details panel: the focused screenshot (-1 none), and the one
  // shown full screen (-1 none).
  int shotFocus = -1, viewing = -1;
  bool achievementFocus = false;
  double sideAmount = 0;      // 1 while the filter panel holds the right half
  Panel panel = NoPanel;
  int panelFocus = 0;
  Zone zone = Shelf;
  int toolbarFocus = 0, topFocus = 0;
  // Front touch: a press becomes a drag after 10 px; flings keep momentum.
  bool pressed = false, dragging = false;
  int pressX = 0, pressY = 0, lastX = 0, lastY = 0;
  double dragFrom = 0, velocity = 0, gridVelocity = 0;
  uint32_t lastMove = 0;
  // Grid selection elevation: rises from 0 to 1 when the focused card changes.
  double gridLift = 1.0;
  int gridLiftFor = 0;
};
// A control mapping's name in the launcher's language.
inline std::string controlText(int code) {
  if (controlIsKey(code)) {
    int key = controlPickIndex(code);
    return key >= 0 ? trf("Key {}", {controlPicks[key].name}) : tr("Off");
  }
  return tr(controlName(code));
}
// A Vita button's name (controlSources order); SELECT and START keep theirs.
inline std::string buttonText(int index) {
  return index == 4 || index == 5 ? controlSources[index] : tr(controlSources[index]);
}
// The token that draws a Vita button's icon in text (controlSources order).
inline const char *buttonIcon(int index) {
  static const char *const tokens[] = {"<vcross>", "<vcircle>", "<square>", "<triangle>", "<select>", "<start>",
                                       "<up>",    "<down>",   "<left>",   "<right>",    "<l>",      "<r>"};
  return index >= 0 && index < 12 ? tokens[index] : "";
}
// The welcome guide shown on the first start: language, where games go, the
// RTP, the library view, a few defaults, game info. Cross moves on, Circle
// goes back.
struct Welcome {
  enum Slide { Language, Games, Rtp, View, Playing, Safety, Artwork, MvMz, SlideCount };
  bool active = false;
  int slide = 0, from = -1; // from: the slide sliding out, or -1
  int direction = 1;        // 1 forward, -1 back
  double amount = 1;        // 0 when a slide change starts, 1 once it is done
  double clock = 0;         // seconds since the slide came in, for its own animations
  int languageFocus = 0;
};
// This state machine is shared by the Vita front end and the desktop preview.
// It owns no Ruby values, RGSS objects, audio devices, or engine threads.
struct RtpCheck;
class UI {
public:
  // scan = false defers reading the library to scanLibrary(), which the
  // launcher runs on a worker thread while the screen starts up.
  explicit UI(Paths paths = {}, bool scan = true);
  void scanLibrary();
  // A cold start: the library as the last scan left it, shown at once while
  // the card is read again. False when there is none.
  bool showSnapshot();
  // Takes the library that scan read on another thread, keeping the focused
  // game. Ignored when this library was refreshed since the scan started.
  void adoptScan(Model &scan, unsigned startedAt);
  Model model;
  // Home screen state (see home.cpp).
  Home home;
  std::map<std::string, Activity> activity;
  std::set<std::string> favourites;
  void loadHome();
  bool homeActive() const;
  // Library entries shown on the home screen, in order (indices into model.list).
  std::vector<size_t> homeList() const;
  // The entry shown in the middle of the carousel, or null on the Add card.
  const Entry *homeEntry() const;
  // Cross on the shelf would only open the focused game's details panel.
  bool crossOpensDetails() const;
  const GameAchievements &detailsAchievements(const Entry &, bool allowSync = true) const;
  void openDetailsAchievements(const Entry &);
  // Achievement summaries loaded asynchronously by ArtLoader (keyed by entryKey).
  mutable std::map<std::string, GameAchievements> cachedAchievements;
  mutable std::string detailsAchievementKey;
  mutable GameAchievements detailsAchievementData;
  mutable uint64_t homeCacheRev = 0;
  struct HomeListStamp {
    unsigned gen = ~0u;
    size_t listSize = 0;
    const Entry *listData = nullptr;
    uint64_t rev = ~0ull;
    int engineFilter = 0, sort = 0, direction = 0;
    unsigned hiddenEngines = 0;
    bool favOnly = false, unplayedOnly = false;
    size_t actSize = 0, favSize = 0;
    std::string query;
    bool operator==(const HomeListStamp &o) const {
      return gen == o.gen && listSize == o.listSize && listData == o.listData && rev == o.rev &&
             engineFilter == o.engineFilter && sort == o.sort && direction == o.direction &&
             hiddenEngines == o.hiddenEngines && favOnly == o.favOnly && unplayedOnly == o.unplayedOnly &&
             actSize == o.actSize && favSize == o.favSize && query == o.query;
    }
  };
  mutable HomeListStamp cachedHomeStamp;
  mutable std::vector<size_t> cachedHomeList;
  mutable unsigned cachedTabsGen = ~0u;
  mutable size_t cachedTabsListSize = 0;
  mutable const Entry *cachedTabsListData = nullptr;
  mutable unsigned cachedTabsHidden = ~0u;
  mutable uint64_t cachedTabsRev = ~0ull;
  mutable std::vector<int> cachedTabs;
  std::string entryKey(const Entry &) const;
  // Storage (storage_page.cpp): what each game takes on the card. Sizes are
  // kept between starts; games not measured yet are measured in the
  // background, and the Storage page measures them all again.
  StorageUsage storageUsage;
  std::map<std::string, GameSize> gameSizes; // by entryKey
  std::vector<StorageDevice> storageDevices;
  int64_t storageData = -1; // HardRPG's own files (see StorageUsage)
  int storageDone = 0, storageTotal = 0; // progress while measuring all
  bool storageMeasured = false;          // all games measured since the start
  bool gameFromStorage = false; // the open game settings go back to the Storage page
  int storageSettingRow = 0;    // and to this row, when the game is gone
  GameSize gameSize(const Entry &) const;
  void measureSizes(bool all);
  // Measures games new to the library; cheap when there are none.
  void measureNewSizes();
  unsigned sizesGeneration = ~0u;
  size_t sizesCount = 0;
  bool pollSizes();
  void openStorage();
  void showStorage(const std::string &key); // with this game focused
  void storageAction(Button);
  // Closes the game settings: back home, or to the Storage page.
  void closeGameMenu();
  struct StorageRow {
    size_t index; // in model.list
    std::string key;
    int64_t bytes; // -1 not measured
  };
  std::vector<StorageRow> storageRows() const; // largest first
  std::string storageDevice(const std::string &path) const;
  // Bytes of every listed game, on one device or ("") all; a game inside
  // another listed folder or sharing its ZIP counts once.
  int64_t gamesBytes(const std::string &device = "") const;
  // Engine tabs present in the library: 0 is All, then format numbers.
  std::vector<int> engineTabs() const;
  void homeAction(Button);
  void homeTap(int x, int y);
  // state 0 press, 1 move, 2 release; ms is a monotonic clock.
  bool homePointer(int state, int x, int y, uint32_t ms);
  bool animating() const;
  void tick(double seconds);
  // Artwork downloads (see art_fetch.h).
  std::unique_ptr<ArtFetch> artFetch;
  mutable std::vector<std::string> artUpdated; // games whose art the view must reload
  // The folders under art/ that may hold a game's pictures, best first.
  std::vector<std::string> artFolders(const Entry &) const;
  void fetchArt(bool all);
  bool pollArt();
  // Game info for every game not looked up before, in the background and
  // without messages. A download the player asks for stops it.
  bool autoGameInfo = true;
  void fetchArtAutomatically();
  bool artQuiet = false;
  std::vector<std::string> artQuietKeys;
  // The artwork chooser: what the sources offered, and the picks so far.
  ArtFetch::Choices artChoices;
  int artPick[3] = {-1, -1, -1}, artRow = 0;
  void finishChoosing(bool save);
  bool lastArtRow() const; // Cross saves here instead of going to the next row
  // Launcher preferences, kept in launcher-preferences.json: the adult
  // artwork blur, the language and whether the welcome guide was seen.
  bool blurAdult = false; // off unless chosen in Settings
  bool welcomeSeen = false;
  // Sound: interface sounds and each game's title music while it is
  // highlighted, with their levels (0-100).
  bool menuSounds = true, themeMusic = true;
  int effectsVolume = 70, musicVolume = 80;
  void savePreferences();
  // Plays interface sounds; the front end sets it. Unset plays nothing.
  std::function<void(Sound)> sound;
  void emit(Sound) const;
  // Where the title music of the game to play now comes from (its folder,
  // unpacked copy or ZIP), or "".
  std::string themeFolder() const;
  // The same for one game, then for every game listed and for the games on
  // either side of the highlighted one (made ready in the background).
  std::string themeSource(const Entry &) const;
  // Where each ZIP game's music is read from, found once per library load:
  // the home loop asks every 100 ms, and a memory card check can wait
  // behind the artwork loader for a long time.
  mutable std::map<std::string, std::string> themeSourceCache;
  // Title music the player put beside a game's pictures (art/<folder>/theme.*),
  // by entry key, as the picture loader finds it.
  mutable std::map<std::string, std::string> customThemes;
  std::vector<std::string> themeSources() const;
  std::vector<std::string> themeNearby() const;
  // RTP folders set in Settings, where a game's title track may be.
  std::vector<std::string> rtpFolders() const;
  // Nesting of input handlers, so one input makes one sound.
  int feedbackDepth = 0;
  void changeLanguage(int step);
  void selectLanguage(int lang);
  // The welcome guide (see Welcome).
  Welcome welcome;
  void openWelcome();
  void welcomeAction(Button);
  void welcomeTap(int x, int y);
  void finishWelcome();
  void chooseWelcomeView(int view);
  // Filter rows: engines, favourites, unplayed, then sorts.
  int filterRows() const;
  void filterActivate(int row);
  // Hit boxes the view records while drawing, so touch matches what is shown.
  mutable int filterHit[16][4] = {};
  struct HintHit {
    int x, w;
    Button button;
  };
  mutable std::vector<HintHit> hintHit;
  // Screenshots in the details panel as last drawn: how many, and where.
  mutable int shotsShown = 0;
  mutable int shotHit[4][4] = {};
  mutable int gridScroll = 0;
  // The list view's scroll, in pixels from its first row.
  mutable int listScroll = 0;
  // The view the library opens in: -1 the one used last, else a Home::View.
  int startView = -1;
  int lastView = Home::Carousel;
  // Shows view (a Home::View) now; remember saves it as the one used last.
  void setView(int view, bool remember);
  // The settings row's choices, in order: last used, then each view.
  void changeStartView(int step);
  // Settings, Confirm button: System, Cross, Circle, round and round.
  void changeConfirmButton(int step);
  // Scrolls the list or grid so its selection shows, after input that moved it.
  void followList();
  void followGrid();
  int gridMaxScroll(int count) const;
  // Engine tab boxes, left edge and width, as last drawn.
  // Drawn engine tabs: left edge, width and engine, for touch.
  struct TabHit {
    int x, w, engine;
  };
  mutable std::vector<TabHit> tabHit;
  // Set by the host each frame: "21:14" and 0-100, or -1 when unknown.
  std::string clockText;
  // Frame timing readout for testing, toggled by tapping the HardRPG logo.
  bool showFrameTime = false;
  std::string frameText;
  int batteryPercent = -1;

  int setting = 0, settingFirst = 0, rtpSelected = 0;
  int engineFilter = 0, aboutScroll = 0;
  std::string query, launchingName, preparationLabel;
  // A step-by-step job before launch (0..1); below 0 when there is none.
  double preparationFraction = -1;
  std::vector<ErrorRecord> errors;
  int rtpPending = -1;
  std::shared_ptr<RtpCheck> rtpCheck;
  unsigned rtpGeneration = 0;
  int browserSelected = 0, browserFirst = 0, errorScroll = 0;
  Focus focus = Focus::Home;
  Page page = Page::Home;
  BrowseMode browseMode = BrowseMode::Games;
  std::unique_ptr<Browser> browser;
  std::string message, missingRtp;
  std::string missingKeyGame, missingKeyFolder;
  Entry missingKeyEntry;
  int missingKeyRow = 0;
  // Asked before Power saving turns on: it slows every game down.
  bool powerConfirm = false;
  int powerConfirmRow = 0; // 0 keep full speed, 1 use power saving
  void answerPowerSaving(bool yes);
  std::vector<std::string> errorReport;
  Json displayValues, rtpChoices;
  Entry controlsEntry;
  Entry gameEntry, gameMenuSource;
  bool gameOptions = false;
  int gameSetting = 0;
  bool canFreeZip = false;
  bool hasAchievementsPage() const { return achievements.available; }
  int gameOptionsCount() const {
    return inGame ? int(inGameRows().size()) : (canFreeZip ? 11 : 10) + int(hasAchievementsPage());
  }
  GameAchievements achievements;
  bool achievementsFromDetails = false;
  // The achievements page scrolls by pixels: its first shown pixel of the
  // list (see homeLayout::achievementRowY).
  int achievementScroll = 0;
  void followAchievement();
  // Achievement names, descriptions and icons from Steam (achievement_fetch.h):
  // once for each game that uses achievements, after the artwork lookup.
  std::unique_ptr<AchievementFetch> achievementFetch;
  std::vector<AchievementFetch::Job> achievementQueue;
  void fetchAchievementsAutomatically();
  // Looks the game up again (Square on its achievements page).
  void lookUpAchievements(const Entry &);
  bool pollAchievements();
  // Seconds east of UTC, for unlock times (the Vita's localtime is UTC).
  int clockOffset = 0;
  // Cheats over a running game. The engine's script owns the pages and rows
  // (launcher/cheats.rb for XP/VX/VX Ace/Essentials, launcher/cheats.js for
  // MV/MZ): cheat sends it a button ("open", "back", "cross", "left",
  // "right", "square") with the focused row and gets the page back as JSON
  // (see cheats.rb). Unset when the engine has no cheats: no Cheats row.
  std::function<bool(const char *cmd, int row, std::string &reply)> cheat;
  // In-game menu: why crash rescue is paused for this game (empty: it is not).
  std::string rescueNote;
  // In-game menu: the engine keeps save states (Save anywhere row, its page
  // comes through cheat with "saves").
  bool saveStates = false;
  bool savesPageOpen = false; // the Cheats page is showing Save anywhere
  enum InGameRow { InResume, InSaves, InControls, InDisplay, InAudio, InMetrics, InCheats, InLeave };
  std::vector<InGameRow> inGameRows() const {
    std::vector<InGameRow> r = {InResume};
    if (saveStates && cheat)
      r.push_back(InSaves);
    for (auto x : {InControls, InDisplay, InAudio, InMetrics})
      r.push_back(x);
    if (cheat)
      r.push_back(InCheats);
    r.push_back(InLeave);
    return r;
  }
  struct CheatRow {
    std::string kind, label, value, note, square; // square: what Square does, if anything
    std::vector<std::string> noteArgs; // fill the note's {}
    bool on = false, raw = false; // raw: game text (names), not translated
    // A number row (lo <= hi): Cross opens the number editor on x.
    long long x = 0, lo = 0, hi = -1;
    bool editable() const { return kind == "number" && lo <= hi; }
  };
  std::vector<CheatRow> cheatRows;
  // The number editor over a number row: the value being typed, the digit
  // Up and Down change (0: ones), and the row it belongs to (-1: closed).
  // Nothing reaches the game until Cross sets it.
  int cheatEditRow = -1, cheatEditDigit = 0;
  long long cheatEditValue = 0;
  int cheatEditDigits() const; // how many digits the row's limit has
  std::string cheatEditText() const; // the value, the chosen digit marked
  std::string cheatTitle, cheatSubtitle;
  void openCheats(const char *cmd = "open");
  void cheatRequest(const char *cmd, int row);
  // PC-98 games have no crash rescue (their runtimes keep no quick save).
  // RPG Maker 2000/2003 (EasyRPG) sets its own CPU speed and writes no power
  // log, so it has neither row.
  int metricsRows() const {
    return gameOptions && gameEntry.version == formatPC98 ? 2 : gameOptions && gameEntry.version == 4 ? 4 : 6;
  }
  // The menu opened over a running game (L+R+Start or the corner icon): the
  // game's page with Resume, Controls, Display, Audio, Performance and speed
  // and Back to library. Its changes apply at once (see inGameChanged).
  bool inGame = false;
  enum InGameExit { Staying, Resume, BackToLibrary };
  InGameExit inGameExit = Staying;
  void openInGame(const Entry &);
  // Set when a setting changed, so the game applies it; the host clears it.
  bool inGameChanged = false;
  // Opens the game settings of model.list[index].
  void openGameMenu(size_t index);
  // "Remove from library" takes the game off the list, then asks about its
  // files one question at a time: the game files (folder or ZIP), then the
  // unpacked copy of a ZIP game. Each question defaults to No.
  enum RemoveQuestion { DeleteFiles, DeleteUnpacked, DeleteZipOnly };
  Model::Removal removeInfo;
  std::vector<RemoveQuestion> removeQuestions;
  size_t removeStep = 0;
  bool removeFiles = false, removeUnpacked = false;
  void openRemove();
  void openFreeZip();
  void answerRemove(bool yes);
  void finishRemove();
  std::string removePath(RemoveQuestion) const;
  // Starting a game that a Ruby error ended, with a rescue kept (see
  // Model::rescue), asks first. From home, Circle goes back to home.
  Model::Rescue rescueInfo;
  Image rescuePreview;
  bool rescueFromHome = false;
  bool offerRescue(const Entry &chosen, const Entry &source, bool fromHome);
  void answerRescue();
  void startGame(const Entry &chosen);
  void setLaunchExecutable(const Json &request);
  // Rows on the current page of the game settings.
  int optionRows() const;
  // Save backups (see save_backups.h). The Saves pages open from a game's
  // page or from Settings, Save backups; restoring needs the game in the
  // library.
  SaveBackups backups;
  int backupKeep = SaveBackups::defaultKeep; // versions kept per save (launcher preference)
  std::string backupKey, adoptFrom;
  BackupGame backupGame;
  std::vector<SaveSlot> saveSlots;
  std::vector<BackupGame> backupGames;
  int slotIndex = 0, versionIndex = 0, backupsSetting = 0, savesSetting = 0;
  bool savesFromSettings = false;
  enum SaveRow { AdoptRow, SlotRow, BackUpRow, RestoreMissingRow, ForgetRow };
  std::vector<std::pair<SaveRow, int>> saveRows() const;
  // The versions of the chosen slot shown on its page: a copy of the file the
  // game has now is left out while the game has it.
  std::vector<SaveVersion> shownVersions() const;
  enum SaveQuestion { RestoreVersion, DeleteVersion, ForgetGame, RestoreMissing, AdoptBackups };
  SaveQuestion saveQuestion = RestoreVersion;
  bool restoreReplacesNewer() const;
  int saveRowsCount() const;
  void openSaves(const std::string &key, bool fromSettings);
  void openBackups();
  void refreshSaves();
  void savesAction(Button);
  bool savesPage() const {
    return page == Page::Saves || page == Page::SaveVersions || page == Page::SaveConfirm || page == Page::Backups;
  }
  // The game's folder as the engine runs it, and its EasyRPG save folder.
  std::string gameFolderOf(const Entry &) const;
  std::string saveFolderOf(const Entry &) const;
  bool backupsEnabled(const Entry &) const;
  // Records the game being started and keeps its EasyRPG saves; never stops
  // a launch.
  void prepareBackups(const Entry &chosen);
  // The game played last: its changed saves are copied in (the host runs
  // this on a worker thread after the library shows).
  void syncReturnedGame();
  // Waits for that worker; set by the host. Unset: nothing runs in the background.
  std::function<void()> waitBackground;
  ControlProfile controls;
  ControlState controlsTestState;
  ControlSample controlsSample;
  ControlResult controlsResult;
  bool controlsTesting = false;
  // Choosing a keyboard key for the selected input on the on-screen keyboard.
  bool controlPicking = false;
  int controlPickKey = 0;
  // Showing the touch, stick and pointer list instead of the buttons.
  bool controlsAdvanced = false;
  // The controls row the sticks page goes back to: Sticks and pointer (16)
  // or the right stick on the drawing (19).
  int controlsReturnRow = 16;
  static constexpr int controlsMapRows = 20;
  std::string rightStickName() const;
  // Showing a touch surface's page (1 front screen, 2 rear pad): its mode
  // and a diagram of the zones that mode reads, each mappable.
  int controlsPad = 0;
  // The zones the shown pad's mode reads, as a touchZones mask, and which
  // zone a row of the page is (row 0 is the mode).
  unsigned padMask() const {
    return touchZones(controlsPad == 2, controlsPad == 2 ? controls.rear : controls.front);
  }
  int padZone(int row) const {
    unsigned mask = padMask();
    for (int zone = 0; zone < 4; ++zone)
      if (mask & (1u << zone) && --row == 0)
        return zone;
    return -1;
  }
  // The pad page draws the console (front, or its back for the rear pad)
  // and each zone where it really is on the surface. These are the surface
  // (the screen in the picture, or the rear pad), and the example game
  // picture the drawn buttons sit in (4:3, centred; it varies by game).
  static constexpr int padArtX = 200, padArtY = 210, padArtW = 540;
  static void padSurface(int &x, int &y, int &w, int &h, bool rear = false) {
    if (rear) {
      // The patterned touch area of ui/vita-rear-640.png (640x270).
      const double k = padArtW / 640.0;
      x = padArtX + int(131 * k + .5);
      y = padArtY + int(41 * k + .5);
      w = int((509 - 131) * k + .5);
      h = int((192 - 41) * k + .5);
      return;
    }
    const double k = padArtW / 1800.0;
    x = padArtX + int(356 * k + .5);
    y = padArtY + int(66 * k + .5);
    w = int((1443 - 356) * k + .5);
    h = int((673 - 66) * k + .5);
  }
  static void padGamePicture(int &x, int &y, int &w, int &h) {
    padSurface(x, y, w, h);
    int gw = h * 4 / 3;
    x += (w - gw) / 2;
    w = gw;
  }
  // Where each row of the pad page is drawn and touched: the mode bar, then
  // each zone at its place on the surface, left and right as seen when
  // holding the console.
  void padRowRect(int row, int &x, int &y, int &w, int &h) const {
    if (row == 0) {
      x = 184; y = 151; w = 744; h = 35;
      return;
    }
    bool rear = controlsPad == 2;
    int mode = rear ? controls.rear : controls.front;
    int zone = padZone(row);
    unsigned mask = padMask();
    padSurface(x, y, w, h, rear);
    if (zone < 0 || mask == 1)
      return;
    auto part = [&](double fx, double fy, double fw, double fh) {
      int sx = x, sy = y, sw = w, sh = h;
      x = sx + int(sw * fx + .5);
      y = sy + int(sh * fy + .5);
      w = int(sw * fw + .5);
      h = int(sh * fh + .5);
    };
    if (!rear && (mode == 1 || mode == 3)) {
      // Drawn buttons: the bottom corners of the game picture.
      padGamePicture(x, y, w, h);
      part(zone % 2 ? .75 : 0, .8, .25, .2);
      return;
    }
    if (rear && mode == 1) {
      // Two zones along the top edge of the rear pad.
      part(zone % 2 ? .65 : 0, 0, .35, .35);
      return;
    }
    if (mask == 15) {
      part(zone % 2 ? .5 : 0, zone >= 2 ? .5 : 0, .5, .5);
      return;
    }
    part(zone % 2 ? .5 : 0, 0, .5, 1);
  }
  // The controls page's main view is a drawing of the Vita: each button's
  // mapping in a label beside it, with a line to the button; the screen in
  // the drawing opens the screen's touch zones; the other rows are pills
  // along the bottom. Rows keep their numbers (0 custom controls, 1-12 the
  // buttons in controlSources order, 13 tap to walk, 14 front screen, 15
  // rear pad, 16 sticks, 17 test, 18 reset, 19 right stick); only where
  // they are changes.
  bool controlsMap() const {
    return page == Page::Controls && !controlsAdvanced && !controlsPad && !controlPicking && !controlsTesting;
  }
  static constexpr int mapArtX = 225, mapArtY = 176, mapArtW = 510;
  // Where row is drawn and touched.
  static bool controlsRect(int row, int &x, int &y, int &w, int &h);
  // The button a row's label points at, on the drawing.
  static bool controlsAnchor(int row, int &x, int &y);
  // The row the D-pad goes to from row: the nearest one that way.
  static int controlsNeighbor(int row, Button);
  // The mapping the selected controls row edits, or null for other rows.
  int *controlTarget(int row);
  void pickControlKey(Button);
  void openControlPicker();
  void assignControl(int value);
  int controlsCount() const;
  bool automaticUpdates = true, checkReleaseRequested = false;
  ReleaseNotice releaseNotice;
  std::vector<std::string> releaseReport;
  int releaseScroll = 0;
  mutable int releaseLaidOut = 0; // lines the view laid the notes out in
  void offerRelease(const ReleaseNotice &);
  void showRelease();
  // "What's new": the current release's own notes (releaseNews in
  // release.h), shown once on the first start after an update. It borrows
  // the release sheet; a newer release found meanwhile waits behind it.
  std::string newsSeen;          // last version whose news was shown
  bool releaseIsNews = false;    // the release sheet shows the news
  ReleaseNotice heldRelease;     // releaseNotice while the news is up
  ReleaseNotice waitingRelease;  // a newer release found while the news is up
  bool offerNews();
  void closeRelease();
  // "Support HardRPG": star and Sponsors QR codes. It follows the news once
  // per update and opens from About (Triangle). It borrows the release sheet
  // too, so everything that waits for that sheet waits for it.
  bool releaseIsSupport = false, supportFromNews = false;
  void openSupport(bool fromNews);
  std::string controlLabel(int row) const;
  // A touch zone's name on the pad page ("Top left").
  std::string zoneName(int row) const;
  std::string controlValue(int row) const;
  void openControls();
  void changeControl(int step);
  std::vector<std::string> gameFolders;
  std::vector<std::string> rtpStatuses;
  int launchFormat = 0;
  std::string launchExecutable; // the program LoadExec starts
  bool launchRequested = false, exitRequested = false;
  std::function<void()> progressPump;
  // Returning false cancels without changing the persistent display name.
  std::function<bool(const std::string &, std::string &)> editName;
  std::function<bool(const std::string &, std::string &)> searchText;
  std::function<void()> beginLaunch;
  void launchFailed(int code, const std::string &executable);
  void action(Button);
  std::vector<size_t> visible() const;
  bool service();
  void search(const std::string &);
  void touch(int x, int y);
  // Touch on the sheets (every screen but home).
  void sheetTouch(int x, int y);
  // Rows on the settings page; the last is Exit.
  int settingsRows() const { return 15; }
  static constexpr int storageSetting = 13;
  // Rows on the Sound page.
  static constexpr int soundRows = 4;
  void changeSound(int step, bool reset = false);
  // The game info page (Page::Keys): the adult artwork blur, then the source
  // keys, typed on the Vita keyboard.
  static constexpr int keyCount = 4;
  static constexpr int keysRows = 2 + keyCount;
  std::string keyFile(int index) const;
  std::string readKey(int index) const;
  void editKey(int index);
  // Asks for text on the system keyboard: heading, initial text, result.
  std::function<bool(const std::string &, const std::string &, std::string &)> enterText;
  void scroll(int rows);
  void openPage(Page);
  void refreshRtp();
  void refreshFolders();

private:
  void openBrowser(BrowseMode);
  void browserAction(Button);
  // Plays model.list[index], or opens it when it is a collection.
  void play(size_t index);
  void openSetting();
  void changeDisplay(int step = 1, bool reset = false);
  void changeMetrics(int step = 1, bool reset = false);
  void changeAudio(int step = 1, bool reset = false);
  void renameGame(const Entry &);
  void gameAction(Button);
  void progress(uint64_t, uint64_t);
  void preparation(const std::string &);
  void scanProgress(size_t, const std::string &);
  void chooseRtp(const std::string &);
};
} // namespace hardrpg
