#include "art_loader.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <dirent.h>
#include <sys/stat.h>
#include <chrono>

namespace hardrpg {
namespace {
// Memory card folder names ignore case.
std::string folded(std::string s) {
  for (auto &c : s)
    c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
void nap() {
#ifdef __vita__
  sceKernelDelayThread(6000);
#else
  std::this_thread::sleep_for(std::chrono::milliseconds(6));
#endif
}
// Requests not wanted for this many frames are dropped from the queue.
constexpr uint64_t staleFrames = 20;
// Bump to throw away cached generated covers when their look changes.
constexpr int generatedLook = 1;
std::string hashed(const std::string &s) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s)
    h = (h ^ c) * 1099511628211ull;
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)h);
  return buf;
}
// The cache name of a picture: its path, size and time, so a changed file
// is decoded again.
bool source(const std::string &path, std::string &stamp) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
    return false;
  stamp = path + "|" + std::to_string((long long)st.st_size) + "|" + std::to_string((long long)st.st_mtime);
  return true;
}
void makeDirs(const std::string &dir) {
  for (size_t at = dir.find('/', 1); at != std::string::npos; at = dir.find('/', at + 1))
    mkdir(dir.substr(0, at).c_str(), 0777);
}
} // namespace

ArtLoader::ArtLoader() : state(std::make_shared<State>()) {
#ifdef __vita__
  // Core 2 is free while the launcher runs; the UI draws on core 0.
  // The worker owns a shared_ptr copy so switching to List view never stalls
  // Core 0 waiting for an in-flight decode to finish.
  SceUID thread = sceKernelCreateThread("hardrpg_art_loader", entry, 0x10000100, 256 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
  auto *arg = new std::shared_ptr<State>(state);
  if (thread < 0 || sceKernelStartThread(thread, sizeof(arg), &arg) < 0) {
    if (thread >= 0)
      sceKernelDeleteThread(thread);
    delete arg;
  }
#else
  auto s = state;
  thread = std::thread([s] { s->run(); });
#endif
}
ArtLoader::~ArtLoader() {
  state->stop = true;
  {
    std::lock_guard<std::mutex> hold(state->lock);
    state->queue.clear();
    state->done.clear();
    state->saves.clear();
  }
#ifndef __vita__
  if (thread.joinable())
    thread.join();
#endif
}
#ifdef __vita__
int ArtLoader::entry(SceSize, void *argument) {
  auto *holder = *static_cast<std::shared_ptr<State> **>(argument);
  std::shared_ptr<State> s = std::move(*holder);
  delete holder;
  s->run();
  s.reset();
  sceKernelExitDeleteThread(0);
  return 0;
}
#endif

void ArtLoader::beginFrame() {
  std::lock_guard<std::mutex> hold(state->lock);
  ++state->frame;
}
namespace {
std::string queueId(const std::string &key, bool shots, int shot, bool hero, bool achOnly = false) {
  return key + (achOnly ? std::string("|ach") : shots ? (shot ? "|shot" + std::to_string(shot) : std::string("|shots")) : hero ? "|hero" : "|cover");
}
} // namespace
void ArtLoader::want(const Request &r, double distance) {
  std::lock_guard<std::mutex> hold(state->lock);
  auto id = queueId(r.key, r.shots, r.shot, r.hero, r.achOnly);
  if (state->active.count(id))
    return;
  auto found = state->queue.find(id);
  if (found == state->queue.end())
    state->queue.emplace(id, Pending{r, distance, state->frame});
  else {
    found->second.distance = distance;
    found->second.frame = state->frame;
  }
}
bool ArtLoader::take(Result &out) {
  std::lock_guard<std::mutex> hold(state->lock);
  if (state->done.empty())
    return false;
  out = std::move(state->done.front());
  state->done.pop_front();
  state->active.erase(queueId(out.key, out.shots, out.shot, out.hero, out.achOnly));
  return true;
}
bool ArtLoader::busy() {
  std::lock_guard<std::mutex> hold(state->lock);
  return !state->queue.empty() || state->working || !state->done.empty();
}
bool ArtLoader::ready() {
  std::lock_guard<std::mutex> hold(state->lock);
  return !state->done.empty();
}
void ArtLoader::store(const std::string &path, Image image) {
  if (path.empty())
    return;
  std::lock_guard<std::mutex> hold(state->lock);
  state->saves.push_back({path, std::move(image)});
}
void ArtLoader::rescan(const std::string &key) {
  state->rescanWanted = true;
  std::lock_guard<std::mutex> hold(state->lock);
  // A request already decoding would bring back the old art.
  state->queue.erase(key + "|cover");
  state->queue.erase(key + "|hero");
  state->queue.erase(key + "|ach");
}

void ArtLoader::State::run() {
  while (!stop) {
    Request next;
    bool have = false;
    {
      std::lock_guard<std::mutex> hold(lock);
      // Drop what scrolled away, then take the newest, nearest request.
      for (auto it = queue.begin(); it != queue.end();) {
        if (frame - it->second.frame > staleFrames) {
          Result gone;
          gone.key = it->second.request.key;
          gone.hero = it->second.request.hero;
          gone.shots = it->second.request.shots;
          gone.shot = it->second.request.shot;
          gone.achOnly = it->second.request.achOnly;
          gone.cancelled = true;
          done.push_back(std::move(gone));
          it = queue.erase(it);
        } else
          ++it;
      }
      auto best = queue.end();
      for (auto it = queue.begin(); it != queue.end(); ++it)
        if (best == queue.end() || it->second.frame > best->second.frame ||
            (it->second.frame == best->second.frame && it->second.distance < best->second.distance))
          best = it;
      if (best != queue.end()) {
        next = std::move(best->second.request);
        active.insert(best->first);
        queue.erase(best);
        ++working;
        have = true;
      }
    }
    if (!have) {
      std::pair<std::string, Image> save;
      bool saving = false;
      {
        std::lock_guard<std::mutex> hold(lock);
        if (!saves.empty()) {
          save = std::move(saves.front());
          saves.pop_front();
          saving = true;
        }
      }
      if (saving) {
        makeDirs(save.first.substr(0, save.first.find_last_of('/') + 1));
        save.second.saveJpeg(save.first);
      } else
        nap();
      continue;
    }
    Result r = load(next);
    std::lock_guard<std::mutex> hold(lock);
    done.push_back(std::move(r));
    --working;
  }
}

ArtLoader::Result ArtLoader::State::load(const Request &q) {
  Result r;
  r.key = q.key;
  r.hero = q.hero;
  r.shots = q.shots;
  r.shot = q.shot;
  r.achOnly = q.achOnly;
  if (rescanWanted.exchange(false)) {
    foldersRead = false;
    achFoldersRead = false;
  }
  auto loadAch = [&] {
    if (!q.achLoader)
      return;
    r.achLoaded = true;
    const std::string &root = q.achRoot;
    if (!root.empty() && (!achFoldersRead || achRoot != root)) {
      achFoldersRead = true;
      achRoot = root;
      achFolders.clear();
      achFoldersOk = false;
      if (DIR *d = opendir(root.c_str())) {
        achFoldersOk = true;
        while (auto *e = readdir(d))
          achFolders.insert(folded(e->d_name));
        closedir(d);
      }
    }
    const bool hasDir = root.empty() || !achFoldersOk || achFolders.count(folded(q.key)) != 0;
    if (!hasDir) {
      if (q.achGameJson.empty())
        return;
      struct stat st{};
      if (stat(q.achGameJson.c_str(), &st) != 0)
        return;
    }
    try {
      r.achievements = q.achLoader();
    } catch (const std::exception &) {
    }
  };
  if (q.achOnly) {
    loadAch();
    return r;
  }
  if (!foldersRead) {
    foldersRead = true;
    folders.clear();
    foldersOk = false;
    if (DIR *d = opendir(q.root.c_str())) {
      foldersOk = true;
      while (auto *e = readdir(d))
        folders.insert(folded(e->d_name));
      closedir(d);
    }
  }
  // The first art folder holding this picture, in any supported format.
  auto find = [&](const char *base, std::string &path, std::string &stamp) {
    for (auto &name : q.names) {
      if (foldersOk && !folders.count(folded(name)))
        continue;
      for (const char *ext : {".png", ".jpg", ".jpeg", ".webp", ".json"}) {
        path = q.root + name + "/" + base + ext;
        if (source(path, stamp))
          return true;
      }
    }
    return false;
  };
  auto cached = [&](const std::string &file) {
    if (cacheMade != q.cache) {
      makeDirs(q.cache);
      cacheMade = q.cache;
    }
    return q.cache + file;
  };
  std::string path, stamp;
  // Downloaded facts, and whether the game is marked adult.
  if (find("info", path, stamp)) {
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
      char buf[8192];
      r.info.assign(buf, std::fread(buf, 1, sizeof buf, f));
      std::fclose(f);
    }
  }
  bool blur = q.blurAdult && r.info.find("\"adult\": true") != std::string::npos;
  auto size = "|" + std::to_string(q.width) + "x" + std::to_string(q.height) + (blur ? "|blur" : "");
  auto scaled = [&](const std::string &file) {
    Image img = Image::load(file).cover(q.width, q.height);
    return blur ? img.blurred(std::max(6, q.width / 24)) : img;
  };
  if (q.shots && q.shot) {
    // One screenshot, as large as fits, for the viewer.
    if (find(("shot" + std::to_string(q.shot)).c_str(), path, stamp)) {
      auto file = cached("v-" + hashed(stamp + size) + ".jpg");
      Image img = Image::load(file);
      if (img.empty()) {
        Image full = Image::load(path);
        if (!full.empty()) {
          double k = std::min(double(q.width) / full.width, double(q.height) / full.height);
          img = full.resized(std::max(1, int(full.width * k)), std::max(1, int(full.height * k)));
          if (blur)
            img = img.blurred(std::max(6, img.width / 24));
          img.saveJpeg(file);
        }
      }
      if (!img.empty())
        r.pictures.push_back(std::move(img));
    }
    return r;
  }
  if (q.shots) {
    for (int i = 1; i <= 4; ++i) {
      if (!find(("shot" + std::to_string(i)).c_str(), path, stamp))
        break;
      auto file = cached("s-" + hashed(stamp + size) + ".jpg");
      Image img = Image::load(file);
      if (img.empty()) {
        img = scaled(path);
        if (!img.empty())
          img.saveJpeg(file);
      }
      if (!img.empty())
        r.pictures.push_back(std::move(img));
    }
    return r;
  }
  if (q.hero) {
    if (find("hero", path, stamp)) {
      auto file = cached("h-" + hashed(stamp + size) + ".jpg");
      r.background = Image::load(file);
      if (r.background.empty()) {
        r.background = scaled(path);
        r.background.saveJpeg(file);
      }
#ifdef __vita__
      if (!r.background.empty()) {
        if (r.background.width == 960 && r.background.height == 544)
          r.background.linear = false;
        if (r.background.opaque)
          r.background.toDitheredRgb565(true);
      }
#endif
    }
    return r;
  }
  // The player's own title music, kept beside the game's pictures.
  for (auto &name : q.names) {
    if (!r.theme.empty() || (foldersOk && !folders.count(folded(name))))
      continue;
    for (const char *ext : {".ogg", ".mp3", ".wav"})
      if (source(q.root + name + "/theme" + ext, stamp)) {
        r.theme = q.root + name + "/theme" + ext;
        break;
      }
  }
  if (find("cover", path, stamp)) {
    auto file = cached("c-" + hashed(stamp + size) + ".jpg");
    r.cover = Image::load(file);
    if (r.cover.empty()) {
      r.cover = scaled(path);
      r.cover.saveJpeg(file);
    }
  }
  if (r.cover.empty()) {
    r.generatedPath = cached("g-" + hashed(q.title + size + "|" + std::to_string(generatedLook)) + ".jpg");
    r.cover = Image::load(r.generatedPath);
    if (!r.cover.empty())
      r.generatedPath.clear();
  }
#ifdef __vita__
  if (!r.cover.empty() && r.cover.opaque)
    r.cover.toDitheredRgb565(true);
#endif
  if (find("logo", path, stamp)) {
    auto file = cached("l-" + hashed(stamp) + ".raw");
    r.logo = Image::loadRaw(file);
    if (r.logo.empty()) {
      Image l = Image::load(path);
      if (!l.empty()) {
        double k = std::min({1.0, 380.0 / l.width, 70.0 / l.height});
        r.logo = k < 1 ? l.resized(std::max(1, int(l.width * k)), std::max(1, int(l.height * k))) : std::move(l);
        r.logo.saveRaw(file);
      }
    }
  }
  r.hasShots = find("shot1", path, stamp);
  loadAch();
  return r;
}
} // namespace hardrpg
