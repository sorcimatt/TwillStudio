// "Get new songs" on a handheld: Syncthing started for as long as the songs take to go both ways
// between the Brick and the PC, then stopped, so its memory (about 190 MB) and its work don't take
// from the music. From WoodshedBrick (same author, GPL-3.0), whose plan of 3 Dec 2026 this follows:
// - Syncthing is started and stopped with the Syncthing pak's own scripts (bin/service-on,
//   bin/service-off), as Tools -> Syncthing does;
// - Syncthing on the Brick is asked (its REST API on 127.0.0.1, the key read from its config.xml at
//   run time and never kept) whether the PC is connected, the Brick has all of the shared folder
//   (Twill's data folder) and, the folder going both ways here, the PC has all of the Brick's;
// - with Wi-Fi off it only says so; no PC within 2 minutes: it gives up and stops Syncthing.
//
// SyncJob holds the steps; a SyncHost does the device's part (Wi-Fi, scripts, processes, HTTP),
// so the steps can be tested with a pretend one.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace twill {

// What is needed from Syncthing's config.xml.
struct SyncthingConfig {
  std::string api_key;
  int port = 0;       // the GUI/API's port (8384), 0 if not found
  bool tls = false;   // the GUI wants https: the app can't ask it then
  struct Folder {
    std::string id, label, path;
    std::vector<std::string> devices;  // the devices it's shared with (and this one)
  };
  std::vector<Folder> folders;
};
// False if the text isn't a Syncthing config.
bool parse_syncthing_config(const std::string& xml, SyncthingConfig& out);
// The folder whose path is `songs_path` (both resolved, no trailing '/'); failing that, one whose
// path ends with `suffix` ("/TwillStudio"). -1 if none.
int find_songs_folder(const SyncthingConfig& cfg, const std::string& songs_path, const std::string& suffix);

// The answers of Syncthing's REST API, from their JSON.
// /rest/system/connections: is any device connected (and which: `ids`, if given)?
bool parse_connected(const std::string& json, bool& connected, std::vector<std::string>* ids = nullptr);
// /rest/db/status?folder=...
struct FolderStatus {
  std::string state;  // "idle", "scanning", "syncing", "sync-preparing", "error"...
  long long need_files = 0, need_bytes = 0;
};
bool parse_folder_status(const std::string& json, FolderStatus& out);
// /rest/db/completion?folder=...&device=...: what another device still needs of the folder.
struct RemoteNeed {
  long long need_items = 0, need_bytes = 0;
};
bool parse_completion(const std::string& json, RemoteNeed& out);

class SyncHost {
 public:
  virtual ~SyncHost() = default;
  virtual bool wifi_up() = 0;      // an IPv4 address on a Wi-Fi interface
  virtual bool pak_present() = 0;  // the Syncthing pak's start and stop scripts are there
  virtual bool read_config(std::string& xml) = 0;  // Syncthing's config.xml
  virtual bool running() = 0;      // a syncthing process is running
  virtual bool start() = 0;        // runs the pak's start script; false if it couldn't run
  virtual bool stop() = 0;         // runs the pak's stop script
  // GET http://127.0.0.1:<port><path> with the API key; false unless it answers 200.
  virtual bool http_get(int port, const std::string& path, const std::string& key, std::string& body) = 0;
  virtual std::string resolve(const std::string& path) = 0;  // a path resolved (as realpath), or as given
  // After wifi_up() said no: the networks it saw, for the log ("lo, eth0"); "" if nothing to say.
  virtual std::string network_note() { return ""; }
  // For tests only: another SyncJob::kPCScanWait, in seconds; negative: the usual one.
  virtual double pc_scan_wait() { return -1; }
};

class SyncJob {
 public:
  enum class Phase { Checking, Starting, WaitingForPC, Fetching, Stopping, Finished };
  enum class Outcome {
    None,       // not finished
    Done,       // connected, and the folder is complete here and on the PC
    NoWifi,
    NoPak,      // the Syncthing pak isn't on the card
    NotSetUp,   // Syncthing has no config yet, or no folder for the songs
    NoPC,       // no connection within the time allowed
    Cancelled,  // B
    Stuck,      // connected, but not complete after a long time
    Failed,     // Syncthing didn't start
  };
  struct Status {
    Phase phase = Phase::Checking;
    Outcome outcome = Outcome::None;
    bool connected = false;
    bool api = true;             // Syncthing answers; false: only the songs folder is watched
    bool was_running = false;    // Syncthing was on before (Start on boot, or Tools)
    FolderStatus folder;
    RemoteNeed pc;               // what the PC still needs of the Brick's (two-way folders)
    double waited_s = 0;         // since Syncthing was started (for "waiting for the PC")
    // For the log: seconds from the start until the PC connected, and until something was first
    // to fetch (-1: never); to tell whether the 10 s wait after connecting is long enough.
    double connect_s = -1, first_need_s = -1;
    // Connected with nothing to fetch, but the PC may still be about to offer a song just saved
    // (kPCScanWait): the seconds left before "complete" can count; 0 otherwise (0.5.1).
    int pc_wait_left_s = 0;
    std::string detail;          // why, for messages and the log
  };

  // Times, in seconds (Matteo's plan: 2 minutes for the PC).
  static constexpr double kStartWait = 30;     // for Syncthing to start and answer
  static constexpr double kPCWait = 120;       // for the PC to connect (and again if it drops)
  static constexpr double kSettle = 10;        // connected this long before "complete" counts
  // WoodshedBrick 0.5.1: and not before this long after the start. The PC's Syncthing offers a song only once
  // it has scanned it, and its file watcher holds back deletions, as in a re-saved song (the old
  // folder is removed), for 6 times its delay, then acts on its next tick. With the default 10 s
  // delay that is 60 s plus a tick: on 4 Dec Calling You was offered 68 s after Woodshed saved it,
  // and 0.5.0 had already stopped at 15 s (0.5.1 waited 80 s). 0.5.2: the PC's songs folder now
  // has a 1 s delay (set on 4 Dec), so 6 s plus a 1 s tick, about 8 s; 20 s leaves a margin, and a
  // song offered up to kQuiet later is still caught. With the PC back on a 10 s delay, a song saved
  // just before Get new songs may come only the next time.
  static constexpr double kPCScanWait = 20;
  static constexpr double kQuiet = 5;          // complete for this long: done
  static constexpr double kMaxFetch = 30 * 60; // connected but never complete: give up
  static constexpr double kStopWait = 10;      // for Syncthing to end
  // Without the API (https, or no key): done when the songs folder has been quiet this long after
  // a change; nothing at all within kPCWait: "no PC".
  static constexpr double kQuietNoApi = 30;

  // `songs_path`: the songs folder, absolute and resolved (SyncHost::resolve).
  // `suffix`: how the folder's path ends, if it isn't `songs_path` itself (another card's mount).
  SyncJob(SyncHost& host, std::string songs_path, std::string suffix = "/TwillStudio")
      : host_(host), songs_path_(std::move(songs_path)), suffix_(std::move(suffix)), t0_(std::chrono::steady_clock::now()) {}
  ~SyncJob();

  // On a thread: step() once a second until finished.
  void start_thread();
  void cancel() { cancel_.store(true); }
  bool finished() const;
  Status status() const;
  // The songs folder changed (the app rescans it): for the "no API" way of telling it's done.
  void note_change() { note_change_at(clock()); }
  void note_change_at(double now_s);
  double clock() const;  // the steps' time: seconds since the job was made
  void join();

  // One step at time `now_s` (seconds, any origin). The thread calls it; tests call it directly.
  void step(double now_s);

 private:
  void finish_via_stop(Outcome o, const std::string& detail, double now_s);
  void set(const Status& s);

  SyncHost& host_;
  std::string songs_path_, suffix_;
  std::vector<std::string> folder_devices_;
  std::chrono::steady_clock::time_point t0_;
  mutable std::mutex mutex_;
  Status status_;      // what the screen shows (under mutex_)
  Status s_;           // the steps' own copy
  SyncthingConfig cfg_;
  std::string folder_id_;
  double started_at_ = -1, connected_at_ = -1, lost_at_ = -1, complete_since_ = -1, stop_at_ = -1;
  double link_at_ = -1;     // when this connection began (connected_at_: the first one)
  double pc_scan_wait_ = kPCScanWait;
  double changed_at_ = -1;  // under mutex_
  Outcome pending_ = Outcome::None;
  std::atomic<bool> cancel_{false};
  std::thread thread_;
};

// A message for the end of a job, for the screen ("Done: ...", "Wi-Fi is off..."); "" if none.
const char* sync_outcome_text(SyncJob::Outcome o);

}  // namespace twill
