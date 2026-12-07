// The handheld's part of "Get new songs" (sync/Sync.h), from WoodshedBrick: Wi-Fi, the Syncthing
// pak's scripts, the syncthing process and its REST API on 127.0.0.1. Linux only.
//
// Where things are, as NextUI tells every pak (its environment), with the Brick's defaults:
//   SDCARD_PATH   /mnt/SDCARD
//   PLATFORM      tg5040
//   USERDATA_PATH $SDCARD_PATH/.userdata/$PLATFORM   (Syncthing's settings: Syncthing/config/)
//   LOGS_PATH     $USERDATA_PATH/logs
// The pak: $SDCARD_PATH/Tools/$PLATFORM/Syncthing.pak (TWILL_SYNCTHING_PAK overrides it, for tests).
// Wi-Fi: an IPv4 address on an interface named wlan* (TWILL_WIFI_IF overrides the prefix, for tests
// on a PC). TWILL_SYNC_PC_WAIT (seconds) replaces SyncJob::kPCScanWait.
#pragma once
#include <string>

#include "sync/Sync.h"

namespace twill {

class SyncHostPosix : public SyncHost {
 public:
  // The scripts' own output goes to $LOGS_PATH/twill-syncthing.txt: not into Twill's data folder,
  // which is the one being synced.
  SyncHostPosix();
  bool wifi_up() override;
  bool pak_present() override;
  bool read_config(std::string& xml) override;
  bool running() override;
  bool start() override;
  bool stop() override;
  bool http_get(int port, const std::string& path, const std::string& key, std::string& body) override;
  std::string resolve(const std::string& path) override;
  std::string network_note() override { return seen_; }
  double pc_scan_wait() override { return pc_wait_; }

 private:
  bool run_script(const char* name);
  std::string sdcard_, platform_, userdata_, logs_, pak_, log_path_;
  double pc_wait_ = -1;
  std::string seen_;  // the interfaces with an IPv4 address at the last wifi_up(), for the log
};

}  // namespace twill
