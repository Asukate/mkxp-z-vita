// The Storage page and the game sizes shown in the library: state and input.
// Drawing is in sheet_view.cpp (View::storageList), measuring in
// storage_usage.cpp.
#include "home_layout.h"
#include "ui.h"
#include <algorithm>

namespace hardrpg {
using namespace homeLayout;
namespace {
// A ZIP as its unpacked copy names it: the identity up to "!/".
std::string zipId(const Node &node, const Paths &paths) {
  if (!node.archive)
    return "";
  auto id = node.identity(paths);
  return id.substr(0, id.find("!/"));
}
} // namespace

GameSize UI::gameSize(const Entry &e) const {
  auto found = gameSizes.find(entryKey(e));
  return found == gameSizes.end() ? GameSize{} : found->second;
}

std::string UI::storageDevice(const std::string &path) const {
  for (auto &s : model.paths.storage)
    if (path.compare(0, s.size(), s) == 0)
      return s;
  return "";
}

void UI::measureSizes(bool all) {
  StorageUsage::Request r;
  r.root = model.paths.root;
  r.file = model.paths.at("game-sizes.txt");
  std::set<std::string> devices{storageDevice(model.paths.root)};
  for (auto &e : model.list) {
    auto k = entryKey(e);
    auto zip = zipId(e.node, model.paths);
    auto known = gameSizes.find(k);
    if (known != gameSizes.end())
      r.known[k] = known->second;
    if (all || known == gameSizes.end())
      r.jobs.push_back({k, e.node.path(), zip});
    if (zip.empty())
      r.folders.insert(e.node.path());
    else
      r.zips.insert(zip);
    devices.insert(storageDevice(e.node.path()));
  }
  // Inside a collection the list holds only its games: keep the others' sizes.
  if (model.stack.size() > 1)
    r.known.insert(gameSizes.begin(), gameSizes.end());
  for (auto &d : model.paths.storage)
    if (devices.count(d))
      r.devices.push_back(d);
  storageMeasured = storageMeasured || all;
  storageDone = 0;
  storageTotal = int(r.jobs.size());
  storageUsage.start(std::move(r));
}

void UI::measureNewSizes() {
  if ((sizesGeneration == model.generation && sizesCount == model.list.size()) || storageUsage.running())
    return;
  sizesGeneration = model.generation;
  sizesCount = model.list.size();
  for (auto &e : model.list)
    if (!gameSizes.count(entryKey(e))) {
      measureSizes(false);
      return;
    }
}

bool UI::pollSizes() {
  auto p = storageUsage.poll();
  if (!p.changed)
    return false;
  if (!p.devices.empty())
    storageDevices = p.devices;
  if (p.data >= 0)
    storageData = p.data;
  storageDone = p.done;
  storageTotal = p.total;
  if (p.updated.empty())
    return page == Page::Storage;
  // A new size can move games in a list sorted by size: the focus stays on
  // the same game (on the Storage page's first row, on the largest).
  const bool onPage = page == Page::Storage && !gameOptions;
  std::string row, card;
  if (onPage && setting > 0) {
    auto rows = storageRows();
    if (setting < int(rows.size()))
      row = rows[size_t(setting)].key;
  }
  const bool sorted = home.sort == Home::Size;
  if (sorted)
    if (auto *e = homeEntry())
      card = entryKey(*e);
  for (auto &u : p.updated)
    gameSizes[u.first] = u.second;
  if (!row.empty())
    showStorage(row);
  if (sorted) {
    ++homeCacheRev;
    auto list = homeList();
    for (size_t i = 0; i < list.size() && !card.empty(); ++i)
      if (entryKey(model.list[list[i]]) == card && home.target != int(i)) {
        // The same card stays in the middle: only its place changed.
        home.position += int(i) - home.target;
        home.target = int(i);
        followList();
        followGrid();
      }
  }
  return true;
}

std::vector<UI::StorageRow> UI::storageRows() const {
  std::vector<StorageRow> rows;
  for (size_t i = 0; i < model.list.size(); ++i)
    rows.push_back({i, entryKey(model.list[i]), gameSize(model.list[i]).total()});
  std::stable_sort(rows.begin(), rows.end(), [](const StorageRow &a, const StorageRow &b) { return a.bytes > b.bytes; });
  return rows;
}

int64_t UI::gamesBytes(const std::string &device) const {
  std::map<std::string, int64_t> paths; // sorted: a folder comes before what is in it
  int64_t total = 0;
  const auto own = storageDevice(model.paths.root);
  std::set<std::string> zips;
  for (auto &e : model.list) {
    auto size = gameSize(e);
    if (!size.known())
      continue;
    auto path = e.node.path();
    if (device.empty() || storageDevice(path) == device)
      paths[path + "/"] = size.files;
    // Unpacked copies are in HardRPG's cache, wherever the ZIP is.
    if (size.unpacked && (device.empty() || own == device) && zips.insert(path).second)
      total += size.unpacked;
  }
  std::string outer;
  for (auto &p : paths) {
    if (!outer.empty() && p.first.compare(0, outer.size(), outer) == 0)
      continue;
    outer = p.first;
    total += p.second;
  }
  return total;
}

void UI::openStorage() {
  // The whole library, also from inside a collection.
  if (model.stack.size() > 1) {
    model.stack.resize(1);
    if (!model.loadSnapshot())
      model.refresh();
    ++model.generation;
    home.target = 0;
    home.position = 0;
  }
  openPage(Page::Storage);
  // Games change outside HardRPG (a patch copied over, saves): measured again
  // once after each start.
  if (!storageMeasured)
    measureSizes(true);
}

void UI::showStorage(const std::string &k) {
  auto rows = storageRows();
  const int n = int(rows.size()), offset = setting - settingFirst;
  const bool stay = page == Page::Storage;
  page = Page::Storage;
  focus = Focus::Settings;
  int at = -1;
  for (int i = 0; i < n; ++i)
    if (rows[size_t(i)].key == k)
      at = i;
  setting = std::max(0, std::min(at >= 0 ? at : gameSetting, n - 1));
  // Keeps the row at the same height on the screen where it can.
  settingFirst = setting - (stay ? offset : storageRowsShown / 2);
  settingFirst = std::max(0, std::min(settingFirst, n - storageRowsShown));
}

void UI::closeGameMenu() {
  gameOptions = false;
  page = Page::Home;
  focus = Focus::Home;
  if (!gameFromStorage)
    return;
  gameFromStorage = false;
  const auto k = entryKey(gameMenuSource);
  const bool gone = !gameSizes.count(k);
  gameSetting = storageSettingRow;
  showStorage(k);
  if (gone) // its files or the game went: how full the card is changed
    measureSizes(false);
}

void UI::storageAction(Button b) {
  auto rows = storageRows();
  const int n = int(rows.size());
  auto go = [&](int to) {
    setting = std::max(0, std::min(n - 1, to));
    if (setting < settingFirst)
      settingFirst = setting;
    else if (setting >= settingFirst + storageRowsShown)
      settingFirst = setting - storageRowsShown + 1;
    message.clear();
  };
  if (b == Button::Circle) {
    openPage(Page::Home);
    setting = storageSetting;
    settingFirst = std::max(0, setting - sheetRows + 1);
  } else if (b == Button::Square) {
    measureSizes(true);
    message.clear();
  } else if (!n) {
    return;
  } else if (b == Button::Up || b == Button::Down) {
    go((setting + (b == Button::Up ? n - 1 : 1)) % n);
  } else if (b == Button::Left || b == Button::L || b == Button::Right || b == Button::R) {
    go(setting + (b == Button::Left || b == Button::L ? -storageRowsShown : storageRowsShown));
  } else if (b == Button::Cross) {
    const int row = setting;
    openGameMenu(rows[size_t(row)].index);
    gameFromStorage = true;
    storageSettingRow = row;
  }
}
} // namespace hardrpg
