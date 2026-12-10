#pragma once
#include "image.h"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hardrpg {
// Downloads cover, background and logo art, screenshots and details for
// games, on its own thread.
//
// Sources, asked in turn for whatever is still missing:
//   SteamGridDB  covers, backgrounds, logos for most games; needs a key in
//                steamgriddb-key.txt in the data folder
//   Steam        library art, screenshots and descriptions for games sold
//                on Steam; no key
//   IGDB         details, covers, backgrounds and screenshots; needs a
//                Twitch app's client ID and secret in igdb-client-id.txt and
//                igdb-client-secret.txt. Prefers games made with RPG Maker.
//   DLsite       Japanese doujin games; cover, samples, year; no key. When
//                the game's name or folder holds a DLsite product code
//                (RJ196116, VJ011536, BJ01048226) it is asked first, by
//                that code, and in a library run no other source is asked
//   RAWG         release year, genres, developer, a background; needs a key
//                in rawg-key.txt
//   VNDB         Japanese and doujin games (many RPG Maker ones); no key
//   itch.io      free indie games; exact names only, asked last; no key
// When none of them knows the game, the game's own title screen is used.
//
// Art is written to art/<folder>/cover|hero|logo.<png|jpg|webp>, screenshots
// to art/<folder>/shot1..4, facts to art/<folder>/info.json. In a library
// run, pictures a game already has are never replaced.
// One HTTPS GET (or a POST with a body) with the downloader's settings: a
// 20 second limit, 8 MiB at most, certificates checked, stopped when cancel
// turns true. curl is a CURL handle owned by the calling thread. Uses the
// transport set by ArtFetch::setTransport when there is one. False on any
// failure or a status other than 200.
bool httpsRequest(void *curl, const std::atomic<bool> &cancel, const std::string &url, std::string &out,
                  const std::string &bearer = "", const std::string &post = "",
                  const char *contentType = "application/json", const std::string &header = "");
// A name reduced for matching search results: lower case letters and digits.
std::string plainTitle(const std::string &);
// The DLsite product code in a name ("RJ196116 - Princess of Zeven" gives
// "RJ196116"): RJ, RE, VJ or BJ and 6 or 8 digits, standing apart from other
// letters and digits. Upper case; empty when there is none.
std::string dlsiteCode(const std::string &);

class ArtFetch {
public:
  struct Job {
    std::string key;     // the game's activity key, reported back when done
    std::string name;    // what to search for
    std::string folder;  // where to write, under the art root
    std::vector<std::string> existing; // folders that may already hold art
    std::string gameDir; // the game's files on disk, for its title screen; empty if unknown
    std::string folderName; // the game's folder or ZIP name, for a DLsite code; may be empty
  };
  struct Progress {
    int done = 0, total = 0, found = 0;
    std::string current, note;
    std::vector<std::string> updated; // keys whose art changed since last poll
    bool finished = false;
    bool choosing = false; // waiting for choose(); takeChoices() has the options
  };
  // A single-game lookup offers each source's pictures beside the current
  // ones and waits for the player to pick.
  struct Candidate {
    std::string source; // "Current", a source's name, or "Title screen"
    Image thumb;
    bool current = false;
    bool adult = false; // shown blurred while adult artwork is blurred
  };
  struct Choices {
    std::string key, name;
    std::vector<Candidate> options[3]; // cover, background, logo
  };
  ~ArtFetch();
  // strict: a whole-library run. Only exact name matches are taken, sources
  // are blended without asking, and only missing pictures are filled in.
  // dataRoot ends in '/' and holds the key files. language is the
  // launcher's language code: "ja" takes Japanese titles and names where a
  // source has both.
  void start(std::vector<Job> jobs, const std::string &artRoot, const std::string &dataRoot, bool strict,
             const std::string &triedPath = "", const std::string &language = "en");
  bool running() const;
  // Copies the progress and hands over the updated keys.
  Progress poll();
  void cancel();
  bool takeChoices(Choices &out);
  // pick[k] indexes options[k]; -1 keeps what the game has.
  void choose(const int pick[3]);
  // For tests: answers every request instead of the network. Arguments: the
  // URL, the JSON body of a POST (empty for a GET), and the reply to fill.
  using Transport = std::function<bool(const std::string &, const std::string &, std::string &)>;
  static void setTransport(Transport transport);

private:
  struct State;
  std::shared_ptr<State> state;
};
} // namespace hardrpg
