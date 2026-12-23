#include "storage_usage.h"
#include "model.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <set>
#include <sstream>
#ifdef __vita__
#include <psp2/appmgr.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <chrono>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#endif

namespace hardrpg {
namespace {
struct Item {
  std::string name;
  bool directory;
  int64_t size;
};
// A folder's entries. The Vita gives each one's size with its name, in 64
// bits (newlib's stat has 32, and asks the card again for every file).
bool listFolder(const std::string &path, std::vector<Item> &out) {
  out.clear();
#ifdef __vita__
  SceUID d = sceIoDopen(path.c_str());
  if (d < 0)
    return false;
  SceIoDirent e{};
  int rc;
  while ((rc = sceIoDread(d, &e)) > 0) {
    std::string name = e.d_name;
    if (name != "." && name != "..")
      out.push_back({name, bool(SCE_S_ISDIR(e.d_stat.st_mode)), int64_t(e.d_stat.st_size)});
    e = SceIoDirent{};
  }
  sceIoDclose(d);
  return rc == 0;
#else
  DIR *d = opendir(path.c_str());
  if (!d)
    return false;
  while (auto *e = readdir(d)) {
    std::string name = e->d_name;
    struct stat st;
    if (name == "." || name == ".." || lstat((path + "/" + name).c_str(), &st))
      continue;
    // Links are not followed: what they point at is not in this folder.
    if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))
      out.push_back({name, S_ISDIR(st.st_mode), int64_t(st.st_size)});
  }
  closedir(d);
  return true;
#endif
}
bool statItem(const std::string &path, bool &folder, int64_t &size) {
#ifdef __vita__
  SceIoStat st{};
  if (sceIoGetstat(path.c_str(), &st) < 0)
    return false;
  folder = SCE_S_ISDIR(st.st_mode);
#else
  struct stat st;
  if (lstat(path.c_str(), &st))
    return false;
  folder = S_ISDIR(st.st_mode);
#endif
  size = int64_t(st.st_size);
  return true;
}
StorageDevice readDevice(const std::string &root) {
  StorageDevice d;
  d.root = root;
#ifdef __vita__
  uint64_t capacity = 0, free = 0;
  if (sceAppMgrGetDevInfo(root.substr(0, root.find(':') + 1).c_str(), &capacity, &free) >= 0 && capacity) {
    d.capacity = int64_t(capacity);
    d.free = int64_t(free);
  }
#else
  struct statvfs v;
  if (!statvfs(root.c_str(), &v)) {
    d.capacity = int64_t(v.f_blocks) * int64_t(v.f_frsize);
    d.free = int64_t(v.f_bavail) * int64_t(v.f_frsize);
  }
#endif
  return d;
}
constexpr const char *sizesHeader = "hardrpg-sizes 1";
} // namespace

std::string sizeText(int64_t bytes) {
  if (bytes < 0)
    return "-";
  char text[32];
  const double mb = bytes / (1024.0 * 1024.0);
  if (bytes < 1024 * 1024)
    std::snprintf(text, sizeof text, "%d KB", int((bytes + 1023) / 1024));
  else if (mb < 9.95)
    std::snprintf(text, sizeof text, "%.1f MB", mb);
  else if (mb < 1023.5)
    std::snprintf(text, sizeof text, "%.0f MB", mb);
  else
    std::snprintf(text, sizeof text, mb < 99.95 * 1024 ? "%.1f GB" : "%.0f GB", mb / 1024);
  return text;
}

std::map<std::string, GameSize> readGameSizes(const std::string &file) {
  std::map<std::string, GameSize> out;
  try {
    std::istringstream in(readFile(file, 1024 * 1024));
    std::string line;
    if (!std::getline(in, line) || line != sizesHeader)
      return out;
    while (std::getline(in, line)) {
      std::istringstream fields(line);
      std::string key;
      long long files = -1, unpacked = -1;
      if (fields >> key >> files >> unpacked && key.size() == 16 && files >= 0 && unpacked >= 0) {
        out[key].files = files;
        out[key].unpacked = unpacked;
      }
    }
  } catch (const std::exception &) {
    // None yet: the games are measured again.
  }
  return out;
}

struct StorageUsage::State {
  Request request;
  std::atomic<bool> cancel{false}, done{false};
  std::mutex lock;
  Progress progress;

  // The bytes in a file or a whole folder, without the folders in skip; -1
  // when part of it cannot be read or the measuring was ended.
  int64_t measure(const std::string &path, const std::set<std::string> &skip = {}) {
    bool folder = false;
    int64_t total = 0;
    if (!statItem(path, folder, total))
      return -1;
    if (!folder)
      return total;
    total = 0;
    std::vector<std::string> pending{path};
    std::vector<Item> items;
    while (!pending.empty()) {
      auto at = std::move(pending.back());
      pending.pop_back();
      if (cancel || !listFolder(at, items))
        return -1;
      for (auto &i : items) {
        auto child = at + "/" + i.name;
        if (!i.directory)
          total += i.size;
        else if (!skip.count(child))
          pending.push_back(std::move(child));
      }
    }
    return total;
  }
  // The unpacked copies in cache/, by the ZIP each one says it came from.
  std::multimap<std::string, std::string> unpackedCopies() {
    std::multimap<std::string, std::string> out;
    std::vector<Item> items;
    const auto cache = request.root + "/cache";
    listFolder(cache, items);
    for (auto &i : items)
      if (i.directory && i.name.compare(0, 4, "zip-") == 0)
        try {
          auto id = json5pp::parse(readFile(cache + "/" + i.name + "/.hardrpg-source", 262144)).as_array().at(0).as_string();
          out.emplace(id.substr(0, id.find("!/")), cache + "/" + i.name);
        } catch (const std::exception &) {
          // Not a finished copy: it counts as HardRPG's own files.
        }
    return out;
  }
  void run() {
    try {
      work();
    } catch (const std::exception &) {
      // Out of memory or the like: the sizes found so far stand.
    }
    done = true;
  }
  void work() {
    std::vector<StorageDevice> devices;
    for (auto &d : request.devices)
      devices.push_back(readDevice(d));
    {
      std::lock_guard<std::mutex> hold(lock);
      progress.devices = std::move(devices);
      progress.changed = true;
    }
    const auto copies = unpackedCopies();
    for (auto &job : request.jobs) {
      if (cancel)
        break;
      GameSize size;
      size.files = measure(job.path);
      if (!job.zip.empty()) {
        auto range = copies.equal_range(job.zip);
        for (auto it = range.first; it != range.second; ++it)
          size.unpacked += std::max<int64_t>(0, measure(it->second));
      }
      std::lock_guard<std::mutex> hold(lock);
      ++progress.done;
      progress.changed = true;
      if (size.known() && !cancel) {
        progress.updated[job.key] = size;
        request.known[job.key] = size;
      }
    }
    if (!request.jobs.empty())
      save();
    // HardRPG's own files: artwork, save backups, RTPs, caches.
    std::set<std::string> skip = request.folders;
    skip.insert(request.root + "/games");
    for (auto &c : copies)
      if (request.zips.count(c.first))
        skip.insert(c.second);
    const int64_t data = measure(request.root, skip);
    std::lock_guard<std::mutex> hold(lock);
    if (data >= 0) {
      progress.data = data;
      progress.changed = true;
    }
  }
  void save() {
    std::string text = std::string(sizesHeader) + "\n";
    for (auto &k : request.known)
      text += k.first + " " + std::to_string(k.second.files) + " " + std::to_string(k.second.unpacked) + "\n";
    try {
      atomicWrite(request.file, text);
    } catch (const std::exception &) {
      // Only costs measuring again next time.
    }
  }
#ifdef __vita__
  static int entry(SceSize, void *argument) {
    auto holder = *static_cast<std::shared_ptr<State> **>(argument);
    auto self = *holder;
    delete holder;
    self->run();
    self.reset();
    sceKernelExitDeleteThread(0);
    return 0;
  }
#endif
};

StorageUsage::~StorageUsage() {
  if (state)
    state->cancel = true;
}

void StorageUsage::start(Request request) {
  stop();
  state = std::make_shared<State>();
  state->request = std::move(request);
  state->progress.total = int(state->request.jobs.size());
#ifdef __vita__
  // Below the artwork, achievement and library threads: it only fills time.
  auto holder = new std::shared_ptr<State>(state);
  auto thread = sceKernelCreateThread("hardrpg_storage", State::entry, 0x10000100 + 40, 128 * 1024, 0,
                                      SCE_KERNEL_CPU_MASK_USER_1, nullptr);
  if (thread < 0 || sceKernelStartThread(thread, sizeof(holder), &holder) < 0) {
    if (thread >= 0)
      sceKernelDeleteThread(thread);
    delete holder;
    state->done = true;
  }
#else
  auto owned = state;
  // The thread keeps the state alive when this object goes first.
  std::thread([owned] { owned->run(); }).detach();
#endif
}

bool StorageUsage::running() const { return state && !state->done; }

StorageUsage::Progress StorageUsage::poll() {
  if (!state)
    return {};
  std::lock_guard<std::mutex> hold(state->lock);
  auto p = state->progress;
  state->progress.updated.clear();
  state->progress.changed = false;
  return p;
}

void StorageUsage::stop() {
  if (!state)
    return;
  state->cancel = true;
  while (!state->done) {
#ifdef __vita__
    sceKernelDelayThread(1000);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
  }
}
} // namespace hardrpg
