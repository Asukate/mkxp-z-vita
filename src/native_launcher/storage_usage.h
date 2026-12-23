#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace hardrpg {
// What a game takes on the card, in bytes; below 0 when not measured yet.
struct GameSize {
  int64_t files = -1;   // its folder, or its ZIP
  int64_t unpacked = 0; // the unpacked copy of a ZIP game, in cache/
  bool known() const { return files >= 0; }
  int64_t total() const { return known() ? files + unpacked : -1; }
};
struct StorageDevice {
  std::string root; // "ux0:/"
  int64_t capacity = -1, free = -1;
};
// "850 KB", "312 MB", "1.4 GB"; "-" when unknown.
std::string sizeText(int64_t bytes);
// Sizes kept between starts (game-sizes.txt), by the game's key.
std::map<std::string, GameSize> readGameSizes(const std::string &file);

// Measures games on its own thread at the lowest priority: a folder's size is
// the sum of its files, which on a memory card can take seconds for a big MV
// game. Each size is reported as soon as it is known, and all of them are
// written to the sizes file at the end.
class StorageUsage {
public:
  struct Job {
    std::string key, path;
    std::string zip; // a ZIP game's ZIP as its unpacked copy names it, else ""
  };
  struct Request {
    std::vector<Job> jobs;
    std::map<std::string, GameSize> known; // written back with the new sizes
    std::string root;                      // HardRPG's folder
    std::string file;                      // where the sizes are kept
    std::vector<std::string> devices;
    // The whole library's games, measured now or not: their ZIPs (named as in
    // Job::zip) and folders. HardRPG's own files leave them out.
    std::set<std::string> zips, folders;
  };
  struct Progress {
    int done = 0, total = 0;
    std::map<std::string, GameSize> updated; // since the last poll
    std::vector<StorageDevice> devices;      // empty until read
    int64_t data = -1; // HardRPG's own files: not games/ nor a game's unpacked copy
    bool changed = false;
  };
  ~StorageUsage();
  void start(Request);
  bool running() const;
  Progress poll();
  // Ends the measuring and waits for the thread to let go of its folder: a
  // folder that is open cannot be deleted.
  void stop();

private:
  struct State;
  std::shared_ptr<State> state;
};
} // namespace hardrpg
