#include "asset_prefetch.h"

#include <new>
#include "filesystem/filesystem.h"

#include <SDL_image.h>
#include <SDL_mutex.h>
#include <SDL_sound.h>
#include <SDL_thread.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif
#include <SDL_timer.h>
#include <physfs.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <deque>
#include <cstring>
#include <iterator>
#include <list>
#include <atomic>
#include <exception>
#include <set>
#include <unordered_map>

namespace AssetPrefetch {
namespace {
#ifdef __vita__
extern "C" uint32_t vitaPixelBlockBytes(void);
// Keep decoded prefetch surfaces well under the 56 MB kernel pixel-block budget
// so live CPU bitmaps, readbacks, and image decodes do not spill onto the newlib
// C heap and fragment it.
constexpr size_t imageBudget = 12u << 20, soundBudget = 16u << 20;
constexpr size_t keepBudget = 8u << 20;
constexpr size_t keepImageMax = 2u << 20;
constexpr size_t requestBudget = 8u << 20;
constexpr size_t vitaBlockCeiling = 32u << 20;
inline bool blockBudgetHigh() { return vitaPixelBlockBytes() >= vitaBlockCeiling; }
// An urgent request is a file the game is about to decode itself, into the same
// pixel blocks, and the game takes the prepared surface as is (no copy): it adds
// nothing to the peak, so it may go further. Battles sit above vitaBlockCeiling
// (N.P.C. Dreams: 36 MB), where every animation sheet was otherwise decoded on
// the game thread (100-400 ms).
constexpr size_t vitaUrgentCeiling = 44u << 20;
inline bool urgentBlockHigh() { return vitaPixelBlockBytes() >= vitaUrgentCeiling; }
#else
constexpr size_t imageBudget = 24u << 20, soundBudget = 16u << 20;
constexpr size_t keepBudget = 24u << 20;
constexpr size_t keepImageMax = 24u << 20;
constexpr size_t requestBudget = 12u << 20;
inline bool blockBudgetHigh() { return false; }
inline bool urgentBlockHigh() { return false; }
#endif
// Decoded copies of expensive images the game already loaded: games (and
// their cache scripts) often dispose an image and load it again later.
// RPG Maker VX Ace's own Window_Base#draw_face disposes the face sheet after
// every draw, so status windows decode faces (about 20 ms each on the Vita)
// on every redraw; those must be kept too.
constexpr double keepMs = 8.0;
// Files the game asked for ahead of use (request()): at most this much decoded
// data waits, and what is not taken within requestLifeMs is let go.
constexpr Uint32 requestLifeMs = 20000;
constexpr size_t requestQueueMax = 64;
constexpr size_t historyMax = 400;
// Longest wait for a file the worker is preparing (see waitWhileBusy). An urgent
// one is needed now and the worker has started on it: what is left of its
// decode is shorter than the game thread reading and decoding it again
// (BLACK SOULS II's last phase: battlers of 65-110 ms, asked for 0.2 s ahead).
constexpr Uint32 busyWaitMs = 40;
constexpr Uint32 busyUrgentWaitMs = 150;

// What happened to requests (System.prefetch_stats; diagnostics only).
struct Counts {
  unsigned prepared = 0, preparedUrgent = 0, skipBudget = 0, skipBudgetUrgent = 0, skipCeiling = 0,
           skipCeilingUrgent = 0, expired = 0, taken = 0, takenKept = 0, busyWaits = 0, busyTimeouts = 0;
};
Counts counts;

struct Entry {
  char kind; // 'I' image, 'S' sound
  double ms;
  std::string name;
  bool urgent = false; // request(): needed within a moment
};

// SDL's mutex and condition: the ones the engine already relies on on the Vita.
struct Lock {
  SDL_mutex *m;
  explicit Lock(SDL_mutex *m) : m(m) { SDL_LockMutex(m); }
  ~Lock() { SDL_UnlockMutex(m); }
};

struct State {
  SDL_mutex *lock = SDL_CreateMutex();
  SDL_cond *changed = SDL_CreateCond();
  FileSystem *fs = nullptr;
  SDL_Thread *thread = nullptr;
  bool stopping = false;
  int workerMask = 0;
  std::string historyPath;
  std::vector<Entry> history;        // last saved, best first
  std::vector<Entry> session;        // this session, in first-use order
  std::set<std::string> seen;        // keys used or loaded this session
  bool dirty = false;
  std::string busy;                  // key the worker is decoding
  bool busyUrgent = false;           // ...for an urgent request (see waitWhileBusy)
  struct Prepared {
    SDL_Surface *surface;
    double ms;
    FileInfo file;
  };
  std::unordered_map<std::string, Prepared> images;
  std::unordered_map<std::string, Sound> sounds;
  size_t imageBytes = 0, soundBytes = 0;
  // Kept copies, most recently used first.
  struct Kept {
    std::string key;
    SDL_Surface *surface;
    double ms;
    FileInfo file;
  };
  std::list<Kept> kept;
  size_t keptBytes = 0;
  // Set by releaseMemory: nothing more is prepared or kept this session.
  bool released = false;
  // Asked for by request(), not yet started.
  std::deque<Entry> requests;
  // Prepared because of a request ("I" or "S" + key): when, and its size.
  struct Requested {
    Uint32 at;
    size_t bytes;
    bool urgent;
  };
  std::unordered_map<std::string, Requested> requested;
  size_t requestedBytes = 0;
};

size_t bytesOf(const SDL_Surface *s) { return size_t(s->h) * s->pitch; }

SDL_Surface *copyOf(SDL_Surface *src) {
  SDL_Surface *out = SDL_CreateRGBSurface(0, src->w, src->h, 32, src->format->Rmask, src->format->Gmask,
                                          src->format->Bmask, src->format->Amask);
  if (!out)
    return nullptr;
  for (int y = 0; y < src->h; ++y)
    std::memcpy(static_cast<uint8_t *>(out->pixels) + size_t(y) * out->pitch,
                static_cast<uint8_t *>(src->pixels) + size_t(y) * src->pitch, size_t(src->w) * 4);
  return out;
}

// Under the lock. Takes ownership of surface; drops the least recently used
// copies to stay within the budget.
// Under the lock. Takes ownership of surface. Over the budget, the copies
// that are cheapest to load again go first (oldest first among equals), so
// a 400 ms icon sheet outlives a stream of small pictures.
void keepLocked(State &s, const std::string &k, SDL_Surface *surface, double ms, const FileInfo &file) {
  for (auto it = s.kept.begin(); it != s.kept.end(); ++it)
    if (it->key == k) {
      s.keptBytes -= bytesOf(it->surface);
      SDL_FreeSurface(it->surface);
      s.kept.erase(it);
      break;
    }
  s.kept.push_front({k, surface, ms, file});
  s.keptBytes += bytesOf(surface);
  while (s.keptBytes > keepBudget && s.kept.size() > 1) {
    auto victim = std::prev(s.kept.end());
    for (auto it = std::prev(s.kept.end()); it != s.kept.begin(); --it)
      if (it->ms < victim->ms)
        victim = it;
    s.keptBytes -= bytesOf(victim->surface);
    SDL_FreeSurface(victim->surface);
    s.kept.erase(victim);
  }
}
State *state = nullptr;

// Under the lock: a prepared file was taken or dropped.
void unmarkRequested(State &s, char kind, const std::string &k) {
  auto it = s.requested.find(std::string(1, kind) + k);
  if (it == s.requested.end())
    return;
  s.requestedBytes -= it->second.bytes;
  s.requested.erase(it);
}

// "Graphics/System/IconSet.png" and "graphics\system\iconset" are one key.
std::string key(const std::string &name) {
  std::string k = name;
  for (auto &c : k)
    c = c == '\\' ? '/' : char(std::tolower((unsigned char)c));
  while (k.compare(0, 2, "./") == 0)
    k.erase(0, 2);
  auto slash = k.rfind('/'), dot = k.rfind('.');
  if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
    k.resize(dot);
  return k;
}

double now() { return double(SDL_GetPerformanceCounter()) * 1000.0 / double(SDL_GetPerformanceFrequency()); }

std::atomic<int> foregroundLoads{0};
// SDL_GetTicks when the game thread last finished loading a file.
std::atomic<Uint32> foregroundEnded{0};
// Scene changes load files in bursts; the worker stays off the card for
// this long after each load so the next one in the burst finds it idle.
constexpr Uint32 quietMs = 150;

std::atomic<int> workerHolds{0};
std::atomic<Uint32> workerReleased{0};

// Before each new file: wait while the game holds the worker (see holdWorker),
// and for quietMs after, so the next load_data of a burst still finds it idle.
void waitWhileHeld(State &s) {
  constexpr Uint32 longestWaitMs = 15000; // never starve the worker for good
  const Uint32 waitStart = SDL_GetTicks();
  while (!s.stopping && (workerHolds.load(std::memory_order_relaxed) > 0 ||
                         SDL_GetTicks() - workerReleased.load(std::memory_order_relaxed) < quietMs) &&
         SDL_GetTicks() - waitStart < longestWaitMs)
    SDL_Delay(2);
}

// Set by the worker while it prepares an urgent request (see readAll).
bool readingUrgent = false;

// Reads the whole file in 64 KB pieces, waiting before each while the game
// thread is loading a file (see ForegroundLoad), then closes ops. An urgent
// file does not wait: the game needs it within a moment, and while the game
// thread loads file after file (a battle event transforming seven enemies),
// the quiet the worker waits for never comes before the game asks for it.
bool readAll(SDL_RWops &ops, std::vector<uint8_t> &out) {
  constexpr size_t piece = 64 * 1024;
  constexpr Uint32 longestWaitMs = 2000; // never starve the worker for good
  const Sint64 length = SDL_RWsize(&ops);
  bool ok = length > 0 && length < (64 << 20) && SDL_RWseek(&ops, 0, RW_SEEK_SET) == 0;
  if (ok) {
    out.resize(size_t(length));
    for (size_t done = 0; ok && done < out.size();) {
      const Uint32 waitStart = SDL_GetTicks();
      while (!readingUrgent &&
             (foregroundLoads.load(std::memory_order_relaxed) > 0 ||
              SDL_GetTicks() - foregroundEnded.load(std::memory_order_relaxed) < quietMs) &&
             SDL_GetTicks() - waitStart < longestWaitMs)
        SDL_Delay(1);
      const size_t n = std::min(piece, out.size() - done);
      ok = SDL_RWread(&ops, out.data() + done, 1, n) == n;
      done += n;
    }
  }
  SDL_RWclose(&ops);
  if (!ok)
    out.clear();
  return ok;
}

struct ImageHandler : FileSystem::OpenHandler {
  SDL_Surface *surface = nullptr;
  FileInfo file;
  void opening(const char *physfsPath) override {
    file.path = physfsPath;
    PHYSFS_Stat st;
    if (PHYSFS_stat(physfsPath, &st)) {
      file.size = st.filesize;
      file.mtime = st.modtime;
    } else {
      file.size = file.mtime = -1;
    }
  }
  bool tryRead(SDL_RWops &ops, const char *ext) override {
    if (IMG_isGIF(&ops)) { // animated GIFs go through libnsgif on the game thread
      SDL_RWclose(&ops);
      return true;
    }
    std::vector<uint8_t> bytes;
    if (!readAll(ops, bytes))
      return false;
    surface = IMG_LoadTyped_RW(SDL_RWFromConstMem(bytes.data(), int(bytes.size())), 1, ext);
    return surface != nullptr;
  }
};

struct SoundHandler : FileSystem::OpenHandler {
  Sound *out;
  bool ok = false;
  explicit SoundHandler(Sound *out) : out(out) {}
  bool tryRead(SDL_RWops &ops, const char *ext) override {
    std::vector<uint8_t> file;
    if (!readAll(ops, file))
      return false;
    SDL_RWops *mem = SDL_RWFromConstMem(file.data(), int(file.size()));
    Sound_Sample *sample = mem ? Sound_NewSample(mem, ext, 0, 32768) : nullptr;
    if (!sample) {
      if (mem)
        SDL_RWclose(mem);
      return false;
    }
    uint32_t bytes = Sound_DecodeAll(sample);
    if (bytes && sample->buffer) {
      try {
        out->pcm.assign(static_cast<uint8_t *>(sample->buffer), static_cast<uint8_t *>(sample->buffer) + bytes);
      } catch (const std::bad_alloc &) {
        Sound_FreeSample(sample); // the heap is full: give the decoded sound back
        throw;
      }
      out->format = sample->actual.format;
      out->channels = sample->actual.channels;
      out->rate = sample->actual.rate;
      ok = true;
    }
    Sound_FreeSample(sample);
    return ok;
  }
};

void loadHistory(State &s) {
  FILE *f = std::fopen(s.historyPath.c_str(), "rb");
  if (!f)
    return;
  char line[600];
  while (std::fgets(line, sizeof line, f)) {
    char kind;
    double ms;
    int used = 0;
    if (std::sscanf(line, "%c\t%lf\t%n", &kind, &ms, &used) < 2 || !used || (kind != 'I' && kind != 'S'))
      continue;
    std::string name = line + used;
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r'))
      name.pop_back();
    if (!name.empty())
      s.history.push_back({kind, ms, name});
  }
  std::fclose(f);
}

// This session's loads first, in the order they were needed, then older
// ones this session has not reached.
void saveHistory(State &s) {
  std::vector<Entry> merged;
  std::set<std::string> have;
  {
    Lock hold(s.lock);
    if (!s.dirty)
      return;
    s.dirty = false;
    for (auto &e : s.session)
      if (have.insert(std::string(1, e.kind) + key(e.name)).second)
        merged.push_back(e);
    for (auto &e : s.history)
      if (merged.size() < historyMax && have.insert(std::string(1, e.kind) + key(e.name)).second)
        merged.push_back(e);
  }
  std::string temp = s.historyPath + ".part";
  FILE *f = std::fopen(temp.c_str(), "wb");
  if (!f)
    return;
  bool ok = true;
  for (auto &e : merged)
    ok = std::fprintf(f, "%c\t%.1f\t%s\n", e.kind, e.ms, e.name.c_str()) > 0 && ok;
  ok = std::fclose(f) == 0 && ok;
  std::remove(s.historyPath.c_str()); // the Vita will not rename over a file
  if (!ok || std::rename(temp.c_str(), s.historyPath.c_str()) != 0)
    std::remove(temp.c_str());
}

void listAssetFolders(FileSystem &fs) {
  for (const char *top : {"Graphics", "Audio"}) {
    if (!PHYSFS_isDirectory(top))
      continue;
    char **names = PHYSFS_enumerateFiles(top);
    for (char **n = names; n && *n; ++n) {
      std::string dir = std::string(top) + "/" + *n;
      if (PHYSFS_isDirectory(dir.c_str()))
        fs.warmListing(dir.c_str());
    }
    PHYSFS_freeList(names);
  }
}

int runPlan(State &s);

int run(void *) {
#ifdef __vita__
  // Off the game thread's core, below its priority (see start()).
  sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), state->workerMask);
  sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100 + 16);
  sceKernelDelayThread(1000);
#endif
  try {
    return runPlan(*state);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "Prefetch stopped: %s\n", e.what());
  } catch (...) {
    std::fprintf(stderr, "Prefetch stopped by an unknown error\n");
  }
  return 0;
}

// Decodes e (s.busy is already k) and stores it for the game to take.
void prepare(State &s, const Entry &e, const std::string &k, bool requested) {
  SDL_Surface *surface = nullptr;
  Sound sound;
  FileInfo file;
  bool ok = false;
  readingUrgent = requested && e.urgent;
  try {
    if (e.kind == 'I') {
      ImageHandler h;
      s.fs->openRead(h, e.name.c_str());
      surface = h.surface;
      file = h.file;
      if (surface && surface->format->format != SDL_PIXELFORMAT_ABGR8888) {
        SDL_Surface *converted = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ABGR8888, 0);
        SDL_FreeSurface(surface);
        surface = converted;
      }
      ok = surface != nullptr;
    } else {
      SoundHandler h(&sound);
      s.fs->openRead(h, e.name.c_str());
      ok = h.ok;
    }
  } catch (...) {
    ok = false; // a file that no longer exists: the game will report it itself
  }
  readingUrgent = false;
  Lock hold(s.lock);
  s.busy.clear();
  s.busyUrgent = false;
  // A planned file the game already loaded is not needed; a requested one is
  // (the game asked for it again).
  if (ok && !s.stopping && !s.released && (requested || !s.seen.count(k))) {
    size_t bytes;
    if (e.kind == 'I') {
      bytes = size_t(surface->w) * surface->h * 4;
      s.imageBytes += bytes;
      s.images[k] = {surface, e.ms, file};
      surface = nullptr;
    } else {
      bytes = sound.pcm.size();
      s.soundBytes += bytes;
      s.sounds[k] = std::move(sound);
    }
    if (requested) {
      s.requested[std::string(1, e.kind) + k] = {SDL_GetTicks(), bytes, e.urgent};
      s.requestedBytes += bytes;
    }
  }
  if (surface)
    SDL_FreeSurface(surface);
  SDL_CondBroadcast(s.changed);
}

// Under the lock: is k ready (prepared, kept or being prepared)?
bool readyLocked(State &s, char kind, const std::string &k) {
  if (s.busy == k)
    return true;
  if (kind == 'S')
    return s.sounds.count(k) != 0;
  if (s.images.count(k))
    return true;
  for (auto &i : s.kept)
    if (i.key == k)
      return true;
  return false;
}

// Under the lock: lets go of a requested file that was prepared and not taken.
std::unordered_map<std::string, State::Requested>::iterator
dropRequestedLocked(State &s, std::unordered_map<std::string, State::Requested>::iterator it) {
  const char kind = it->first[0];
  const std::string rk = it->first.substr(1);
  if (kind == 'I') {
    auto img = s.images.find(rk);
    if (img != s.images.end()) {
      s.imageBytes -= size_t(img->second.surface->w) * img->second.surface->h * 4;
      SDL_FreeSurface(img->second.surface);
      s.images.erase(img);
    }
  } else {
    auto snd = s.sounds.find(rk);
    if (snd != s.sounds.end()) {
      s.soundBytes -= snd->second.pcm.size();
      s.sounds.erase(snd);
    }
  }
  s.requestedBytes -= it->second.bytes;
  return s.requested.erase(it);
}

// Under the lock: makes room in the request budget for an urgent file by
// letting go of files asked for only in case (not urgent), oldest first.
// Battles ask for every animation a turn might show; the one an action is
// about to show must not wait behind them (N.P.C. Dreams: enemy skill sheets
// decoded on the game thread, 100-400 ms, while the budget held unused ones).
// Then urgent files that waited over urgentStaleMs: an action or event shows
// its files within a few seconds, so one not taken by then most likely was
// never needed (BLACK SOULS II: phase 8's seven battlers were turned away by
// a budget full of such files, and decoded on the game thread, 100 ms each).
constexpr Uint32 urgentStaleMs = 3000;

void roomForUrgentLocked(State &s) {
  const Uint32 now = SDL_GetTicks();
  while (s.requestedBytes >= requestBudget) {
    auto oldest = s.requested.end(), stale = s.requested.end();
    for (auto it = s.requested.begin(); it != s.requested.end(); ++it) {
      if (!it->second.urgent) {
        if (oldest == s.requested.end() || it->second.at < oldest->second.at)
          oldest = it;
      } else if (now - it->second.at >= urgentStaleMs &&
                 (stale == s.requested.end() || it->second.at < stale->second.at)) {
        stale = it;
      }
    }
    if (oldest == s.requested.end())
      oldest = stale;
    if (oldest == s.requested.end())
      return;
    dropRequestedLocked(s, oldest);
  }
}

// Prepares the files the game asked for, oldest request first; lets go of
// requested files the game never took.
void serveRequests(State &s) {
  for (;;) {
    Entry e;
    std::string k;
    {
      Lock hold(s.lock);
      const Uint32 t = SDL_GetTicks();
      for (auto it = s.requested.begin(); it != s.requested.end();) {
        if (t - it->second.at < requestLifeMs) {
          ++it;
          continue;
        }
        ++counts.expired;
        it = dropRequestedLocked(s, it);
      }
      if (s.stopping || s.released || s.requests.empty())
        return;
      e = s.requests.front();
      s.requests.pop_front();
      k = key(e.name);
      if (e.urgent && !readyLocked(s, e.kind, k))
        roomForUrgentLocked(s);
      if (readyLocked(s, e.kind, k))
        continue;
      if (s.requestedBytes >= requestBudget) {
        ++(e.urgent ? counts.skipBudgetUrgent : counts.skipBudget);
        continue;
      }
      if (e.kind == 'I' && (e.urgent ? urgentBlockHigh() : blockBudgetHigh())) {
        ++(e.urgent ? counts.skipCeilingUrgent : counts.skipCeiling);
        continue;
      }
      ++(e.urgent ? counts.preparedUrgent : counts.prepared);
      s.busy = k;
      s.busyUrgent = e.urgent;
    }
    prepare(s, e, k, true);
  }
}

int runPlan(State &s) {
  listAssetFolders(*s.fs);
  std::vector<Entry> plan;
  {
    Lock hold(s.lock);
    plan = s.history;
  }
  for (auto &e : plan) {
    if (e.ms < worthMs)
      continue;
    serveRequests(s);
    std::string k = key(e.name);
    waitWhileHeld(s);
    for (;;) {
      // Wait while too much prepared data is waiting to be taken, serving
      // the game's requests meanwhile.
      bool serve = false;
      {
        Lock hold(s.lock);
        if (s.stopping || s.released ||
            !(e.kind == 'I' ? (s.imageBytes >= imageBudget || blockBudgetHigh()) : s.soundBytes >= soundBudget))
          break;
        if (s.requests.empty())
          SDL_CondWaitTimeout(s.changed, s.lock, 1000);
        serve = true; // also lets go of requested files never taken
      }
      if (serve)
        serveRequests(s);
    }
    {
      Lock hold(s.lock);
      if (s.stopping || s.released)
        break;
      if (s.seen.count(k) || s.images.count(k) || s.sounds.count(k))
        continue; // the game got there first
      s.busy = k;
    }
    prepare(s, e, k, false);
  }
  // Serve requests and keep the history current while the game runs.
  Uint32 saved = SDL_GetTicks();
  for (;;) {
    {
      Lock hold(s.lock);
      if (!s.stopping && s.requests.empty())
        SDL_CondWaitTimeout(s.changed, s.lock, 1000);
      if (s.stopping)
        break;
    }
    serveRequests(s);
    if (SDL_GetTicks() - saved >= 3000) {
      saveHistory(s);
      saved = SDL_GetTicks();
    }
  }
  saveHistory(s);
  return 0;
}

// Every load marks the file as used (the worker then leaves it alone); only
// slow ones go into the history. A taken file keeps its saved cost (ms < 0).
void note(char kind, const std::string &name, double ms) {
  if (!state)
    return;
  std::string k = key(name);
  Lock hold(state->lock);
  if (!state->seen.insert(k).second)
    return;
  if (ms < 0)
    for (auto &e : state->history)
      if (e.kind == kind && key(e.name) == k) {
        ms = e.ms;
        break;
      }
  if (ms < worthMs)
    return;
  state->session.push_back({kind, ms, name});
  state->dirty = true;
}
} // namespace

static int otherCores = 0;
int otherCoresMask() { return otherCores; }

void start(FileSystem &fs, const std::string &gameKey, const std::string &historyDir) {
  if (state)
    return;
  state = new State;
  state->fs = &fs;
  char file[32];
  std::snprintf(file, sizeof file, "%08lx.txt", (unsigned long)crc32(0, (const Bytef *)gameKey.data(), gameKey.size()));
  state->historyPath = historyDir + file;
  loadHistory(*state);
#ifdef __vita__
  // The game thread lands on any of the three user cores (it differs from
  // boot to boot). Keep it on the one it is on, and give the worker the
  // other two, so preparing files never takes time from the game.
  {
    SceKernelThreadInfo info{};
    info.size = sizeof(info);
    int core = 0;
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0 && info.currentCpuId >= 0 && info.currentCpuId <= 2)
      core = info.currentCpuId;
    const int all = SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2;
    const int mine = SCE_KERNEL_CPU_MASK_USER_0 << core;
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mine);
    state->workerMask = all & ~mine;
    otherCores = all & ~mine;
  }
#endif
  // A pthread (SDL's locks need one); it moves itself to core 2 in run().
  state->thread = SDL_CreateThreadWithStackSize(run, "prefetch", 256 * 1024, nullptr);
  if (!state->thread) {
    std::fprintf(stderr, "Prefetch: no thread\n");
    delete state;
    state = nullptr;
  }
}

void stop() {
  if (!state)
    return;
  {
    Lock hold(state->lock);
    state->stopping = true;
  }
  SDL_CondBroadcast(state->changed);
  SDL_WaitThread(state->thread, nullptr);
  for (auto &i : state->images)
    SDL_FreeSurface(i.second.surface);
  for (auto &i : state->kept)
    SDL_FreeSurface(i.surface);
  delete state;
  state = nullptr;
}

// Under the lock: waits while the worker is preparing k, but not for long.
// The worker runs below the game's priority and can be held up by music
// starting on the other cores (a 30 ms image once took 250 ms that way); the
// game thread then loads the file itself and the worker's copy is dropped.
static bool waitWhileBusy(State &s, const std::string &k) {
  const Uint32 began = SDL_GetTicks();
  if (s.busy == k)
    ++counts.busyWaits;
  while (s.busy == k) {
    const Uint32 waited = SDL_GetTicks() - began;
    const Uint32 longest = s.busyUrgent ? busyUrgentWaitMs : busyWaitMs;
    if (waited >= longest) {
      ++counts.busyTimeouts;
      return false;
    }
    SDL_CondWaitTimeout(s.changed, s.lock, longest - waited);
  }
  return true;
}

SDL_Surface *takeImage(const std::string &name, FileInfo *file) {
  if (!state)
    return nullptr;
  std::string k = key(name);
  SDL_Surface *surface = nullptr;
  {
    Lock hold(state->lock);
    if (!waitWhileBusy(*state, k))
      return nullptr;
    auto found = state->images.find(k);
    if (found != state->images.end()) {
      surface = found->second.surface;
      const double ms = found->second.ms;
      if (file)
        *file = found->second.file;
      const FileInfo info = found->second.file;
      state->images.erase(found);
      state->imageBytes -= size_t(surface->w) * surface->h * 4;
      const bool requested = state->requested.count("I" + k) != 0;
      if (requested)
        ++counts.taken;
      unmarkRequested(*state, 'I', k);
      // Keep the original of an expensive one for the next load; the game
      // gets a copy. A requested one is not copied (that is a large memcpy
      // on the game thread): the engine keeps its texture when disposed.
      if (ms >= keepMs && !requested && !blockBudgetHigh() && bytesOf(surface) <= keepImageMax)
        if (SDL_Surface *copy = copyOf(surface)) {
          keepLocked(*state, k, surface, ms, info);
          surface = copy;
        }
    } else {
      for (auto it = state->kept.begin(); it != state->kept.end(); ++it)
        if (it->key == k) {
          ++counts.takenKept;
          state->kept.splice(state->kept.begin(), state->kept, it);
          surface = copyOf(it->surface);
          if (file)
            *file = it->file;
          break;
        }
    }
  }
  if (!surface)
    return nullptr;
  SDL_CondBroadcast(state->changed);
  note('I', name, -1);
  return surface;
}

bool takeSound(const std::string &name, Sound &out) {
  if (!state)
    return false;
  std::string k = key(name);
  {
    Lock hold(state->lock);
    if (!waitWhileBusy(*state, k))
      return false;
    auto found = state->sounds.find(k);
    if (found == state->sounds.end())
      return false;
    out = std::move(found->second);
    state->sounds.erase(found);
    state->soundBytes -= out.pcm.size();
    unmarkRequested(*state, 'S', k);
  }
  SDL_CondBroadcast(state->changed);
  note('S', name, -1);
  return true;
}

bool tryTakeSound(const std::string &name, Sound &out, bool &stillPending) {
  stillPending = false;
  if (!state)
    return false;
  std::string k = key(name);
  {
    Lock hold(state->lock);
    auto found = state->sounds.find(k);
    if (found == state->sounds.end()) {
      if (!state->stopping && !state->released) {
        if (state->busy == k) {
          stillPending = true;
        } else {
          for (const auto &req : state->requests)
            if (req.kind == 'S' && key(req.name) == k) {
              stillPending = true;
              break;
            }
        }
      }
      return false;
    }
    out = std::move(found->second);
    state->sounds.erase(found);
    state->soundBytes -= out.pcm.size();
    unmarkRequested(*state, 'S', k);
  }
  SDL_CondBroadcast(state->changed);
  note('S', name, -1);
  return true;
}

bool activeForSound() {
  if (!state)
    return false;
  Lock hold(state->lock);
  return !state->stopping && !state->released;
}

void keepImage(const std::string &name, SDL_Surface *surface, double ms, const FileInfo &file) {
  if (!state || ms < keepMs || !surface || surface->format->format != SDL_PIXELFORMAT_ABGR8888 ||
      blockBudgetHigh() || bytesOf(surface) > keepImageMax)
    return;
  {
    Lock hold(state->lock);
    if (state->released)
      return;
  }
  if (SDL_Surface *copy = copyOf(surface)) {
    Lock hold(state->lock);
    if (state->released || blockBudgetHigh())
      SDL_FreeSurface(copy);
    else
      keepLocked(*state, key(name), copy, ms, file);
  }
}

void trimImages() {
  if (!state)
    return;
  {
    Lock hold(state->lock);
    if (state->images.empty() && state->kept.empty())
      return;
    for (auto &i : state->images)
      SDL_FreeSurface(i.second.surface);
    state->images.clear();
    state->imageBytes = 0;
    for (auto &i : state->kept)
      SDL_FreeSurface(i.surface);
    state->kept.clear();
    state->keptBytes = 0;
    for (auto it = state->requested.begin(); it != state->requested.end();) {
      if (!it->first.empty() && it->first[0] == 'I') {
        state->requestedBytes -= it->second.bytes;
        it = state->requested.erase(it);
      } else {
        ++it;
      }
    }
  }
  SDL_CondBroadcast(state->changed);
}

// Under the lock.
static bool releaseLocked() {
  if (state->released)
    return false;
  state->released = true;
  for (auto &i : state->images)
    SDL_FreeSurface(i.second.surface);
  state->images.clear();
  state->imageBytes = 0;
  state->sounds.clear();
  state->soundBytes = 0;
  for (auto &i : state->kept)
    SDL_FreeSurface(i.surface);
  state->kept.clear();
  state->keptBytes = 0;
  state->requests.clear();
  state->requested.clear();
  state->requestedBytes = 0;
  return true;
}

bool releaseMemoryNoWait() {
  if (!state || SDL_TryLockMutex(state->lock) != 0)
    return false;
  bool freed = releaseLocked();
  SDL_UnlockMutex(state->lock);
  if (freed)
    SDL_CondBroadcast(state->changed);
  return freed;
}

void releaseMemory() {
  if (!state)
    return;
  {
    Lock hold(state->lock);
    if (!releaseLocked())
      return;
  }
  SDL_CondBroadcast(state->changed);
}

std::string statsText() {
  char text[512];
  if (!state)
    return "off";
  Lock hold(state->lock);
  const Counts &c = counts;
  snprintf(text, sizeof(text),
           "prepared=%u prepared_urgent=%u skip_budget=%u skip_budget_urgent=%u skip_ceiling=%u "
           "skip_ceiling_urgent=%u expired=%u taken=%u taken_kept=%u busy_waits=%u busy_timeouts=%u "
           "queue=%u requested_bytes=%u image_bytes=%u",
           c.prepared, c.preparedUrgent, c.skipBudget, c.skipBudgetUrgent, c.skipCeiling, c.skipCeilingUrgent,
           c.expired, c.taken, c.takenKept, c.busyWaits, c.busyTimeouts, unsigned(state->requests.size()),
           unsigned(state->requestedBytes), unsigned(state->imageBytes));
  return text;
}

void request(char kind, const std::string &name, bool urgent) {
  if (!state || name.empty() || (kind != 'I' && kind != 'S'))
    return;
  std::string k = key(name);
  {
    Lock hold(state->lock);
    if (state->released || state->stopping || readyLocked(*state, kind, k))
      return;
    for (auto it = state->requests.begin(); it != state->requests.end(); ++it)
      if (it->kind == kind && key(it->name) == k) {
        if (urgent) {
          Entry e = *it;
          e.urgent = true;
          state->requests.erase(it);
          state->requests.push_front(e);
        }
        return;
      }
    if (urgent)
      state->requests.push_front({kind, 0.0, name, true});
    else if (state->requests.size() < requestQueueMax)
      state->requests.push_back({kind, 0.0, name});
    else
      return;
  }
  SDL_CondBroadcast(state->changed);
}

void noteImage(const std::string &name, double ms) {
  note('I', name, ms);
}
void noteSound(const std::string &name, double ms) {
  note('S', name, ms);
}
void holdWorker() { workerHolds.fetch_add(1, std::memory_order_relaxed); }
void releaseWorker() {
  workerReleased.store(SDL_GetTicks(), std::memory_order_relaxed);
  workerHolds.fetch_sub(1, std::memory_order_relaxed);
}

ForegroundLoad::ForegroundLoad() { foregroundLoads.fetch_add(1, std::memory_order_relaxed); }
ForegroundLoad::~ForegroundLoad() {
  foregroundEnded.store(SDL_GetTicks(), std::memory_order_relaxed);
  foregroundLoads.fetch_sub(1, std::memory_order_relaxed);
}

} // namespace AssetPrefetch
