#include "sync/Sync.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "sync/Json.h"

namespace twill {

namespace {

std::string unescape_xml(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&') {
      static const struct { const char* name; char c; } ents[] = {
          {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
      bool done = false;
      for (const auto& e : ents)
        if (s.compare(i, std::char_traits<char>::length(e.name), e.name) == 0) {
          out += e.c;
          i += std::char_traits<char>::length(e.name) - 1;
          done = true;
          break;
        }
      if (done) continue;
    }
    out += s[i];
  }
  return out;
}

// The value of attribute `name` in the start tag `tag` ("<folder id=... >"), "" if absent.
std::string attribute(const std::string& tag, const char* name) {
  const std::string key = std::string(" ") + name + "=\"";
  const size_t p = tag.find(key);
  if (p == std::string::npos) return "";
  const size_t a = p + key.size(), b = tag.find('"', a);
  return b == std::string::npos ? "" : unescape_xml(tag.substr(a, b - a));
}

// The text of the first <name>...</name> inside [from, to).
std::string element_text(const std::string& xml, const char* name, size_t from, size_t to) {
  const std::string open = std::string("<") + name + ">", close = std::string("</") + name + ">";
  const size_t a = xml.find(open, from);
  if (a == std::string::npos || a >= to) return "";
  const size_t b = xml.find(close, a);
  if (b == std::string::npos || b > to) return "";
  return unescape_xml(xml.substr(a + open.size(), b - a - open.size()));
}

std::string trim_slash(std::string p) {
  while (p.size() > 1 && p.back() == '/') p.pop_back();
  return p;
}

bool ends_with(const std::string& s, const std::string& end) {
  return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

std::string url_encode(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
        c == '.' || c == '~')
      out += char(c);
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

}  // namespace

bool parse_syncthing_config(const std::string& xml, SyncthingConfig& out) {
  out = SyncthingConfig();
  if (xml.find("<configuration") == std::string::npos) return false;
  const size_t g = xml.find("<gui");
  if (g != std::string::npos) {
    const size_t tag_end = xml.find('>', g);
    const size_t g_end = xml.find("</gui>", g);
    if (tag_end != std::string::npos && g_end != std::string::npos) {
      const std::string tag = xml.substr(g, tag_end - g);
      out.tls = attribute(tag, "tls") == "true";
      const std::string addr = element_text(xml, "address", tag_end, g_end);
      const size_t colon = addr.rfind(':');
      if (colon != std::string::npos) out.port = std::atoi(addr.c_str() + colon + 1);
      if (out.port <= 0 || out.port > 65535) out.port = 0;
      out.api_key = element_text(xml, "apikey", tag_end, g_end);
    }
  }
  for (size_t p = xml.find("<folder "); p != std::string::npos; p = xml.find("<folder ", p + 1)) {
    const size_t e = xml.find('>', p);
    if (e == std::string::npos) break;
    const std::string tag = xml.substr(p, e - p);
    SyncthingConfig::Folder f{attribute(tag, "id"), attribute(tag, "label"), attribute(tag, "path"), {}};
    // Its <device id="..."> elements, up to </folder>.
    const size_t end = xml.find("</folder>", e);
    for (size_t d = xml.find("<device ", e); d != std::string::npos && d < end; d = xml.find("<device ", d + 1)) {
      const size_t de = xml.find('>', d);
      if (de == std::string::npos) break;
      const std::string id = attribute(xml.substr(d, de - d), "id");
      if (!id.empty()) f.devices.push_back(id);
    }
    if (!f.id.empty() && !f.path.empty()) out.folders.push_back(f);
  }
  return true;
}

int find_songs_folder(const SyncthingConfig& cfg, const std::string& songs_path, const std::string& suffix) {
  const std::string want = trim_slash(songs_path);
  for (size_t i = 0; i < cfg.folders.size(); ++i)
    if (trim_slash(cfg.folders[i].path) == want) return int(i);
  // The same folder under another mount point: both paths end the same way.
  if (suffix.empty() || !ends_with(want, suffix)) return -1;
  for (size_t i = 0; i < cfg.folders.size(); ++i)
    if (ends_with(trim_slash(cfg.folders[i].path), suffix)) return int(i);
  return -1;
}

bool parse_connected(const std::string& json, bool& connected, std::vector<std::string>* ids) {
  connected = false;
  if (ids) ids->clear();
  Json j;
  std::string err;
  if (!Json::parse(json, j, err) || !j.is_object()) return false;
  const Json& c = j["connections"];
  if (!c.is_object()) return false;
  for (const auto& kv : c.members())
    if (kv.second["connected"].boolean()) {
      connected = true;
      if (ids) ids->push_back(kv.first);
    }
  return true;
}

bool parse_completion(const std::string& json, RemoteNeed& out) {
  out = RemoteNeed();
  Json j;
  std::string err;
  if (!Json::parse(json, j, err) || !j.is_object() || !j["completion"].is_number()) return false;
  out.need_items = (long long)(j["needItems"].number(0) + j["needDeletes"].number(0));
  out.need_bytes = (long long)j["needBytes"].number(0);
  return true;
}

bool parse_folder_status(const std::string& json, FolderStatus& out) {
  out = FolderStatus();
  Json j;
  std::string err;
  if (!Json::parse(json, j, err) || !j.is_object() || !j["state"].is_string()) return false;
  out.state = j["state"].string();
  // everything still to do: needTotalItems where Syncthing gives it (v1.x and 2.x do: files,
  // folders, links, deletions), else files and deletions
  out.need_files = j["needTotalItems"].is_number() ? (long long)j["needTotalItems"].number(0)
                                                  : (long long)(j["needFiles"].number(0) + j["needDeletes"].number(0));
  out.need_bytes = (long long)j["needBytes"].number(0);
  return true;
}

SyncJob::~SyncJob() {
  cancel();
  join();
}

void SyncJob::start_thread() {
  thread_ = std::thread([this] {
    while (!finished()) {
      step(clock());
      // about a second between steps; a cancel is seen within a tenth
      for (int i = 0; i < 10 && !finished() && !(cancel_.load() && s_.phase != Phase::Stopping); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  });
}

void SyncJob::join() {
  if (thread_.joinable()) thread_.join();
}

bool SyncJob::finished() const {
  std::lock_guard<std::mutex> g(mutex_);
  return status_.phase == Phase::Finished;
}

SyncJob::Status SyncJob::status() const {
  std::lock_guard<std::mutex> g(mutex_);
  return status_;
}

double SyncJob::clock() const {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
}

void SyncJob::note_change_at(double now_s) {
  std::lock_guard<std::mutex> g(mutex_);
  changed_at_ = now_s;
}

void SyncJob::set(const Status& s) {
  std::lock_guard<std::mutex> g(mutex_);
  status_ = s;
}

void SyncJob::finish_via_stop(Outcome o, const std::string& detail, double now_s) {
  s_.phase = Phase::Stopping;
  pending_ = o;
  if (!detail.empty()) s_.detail = detail;
  stop_at_ = now_s;
  host_.stop();
}

void SyncJob::step(double now) {
  if (s_.phase == Phase::Finished) return;
  if (cancel_.load()) {
    if (s_.phase == Phase::Checking) {  // nothing started yet
      s_.phase = Phase::Finished;
      s_.outcome = Outcome::Cancelled;
      set(s_);
      return;
    }
    if (s_.phase != Phase::Stopping) finish_via_stop(Outcome::Cancelled, "", now);
  }
  auto finish = [&](Outcome o, const std::string& detail) {
    s_.phase = Phase::Finished;
    s_.outcome = o;
    s_.detail = detail;
  };
  switch (s_.phase) {
    case Phase::Checking: {
      if (!host_.pak_present()) {
        finish(Outcome::NoPak, "no Syncthing pak");
        break;
      }
      if (!host_.wifi_up()) {
        const std::string seen = host_.network_note();
        finish(Outcome::NoWifi, "no Wi-Fi address" + (seen.empty() ? std::string() : " (networks with an address: " + seen + ")"));
        break;
      }
      std::string xml;
      if (!host_.read_config(xml) || !parse_syncthing_config(xml, cfg_)) {
        finish(Outcome::NotSetUp, "Syncthing has no settings yet");
        break;
      }
      const int fi = find_songs_folder(cfg_, songs_path_, suffix_);
      if (fi < 0) {
        finish(Outcome::NotSetUp, "Syncthing has no folder for " + songs_path_);
        break;
      }
      folder_id_ = cfg_.folders[fi].id;
      folder_devices_ = cfg_.folders[fi].devices;
      if (host_.pc_scan_wait() >= 0) pc_scan_wait_ = host_.pc_scan_wait();
      s_.api = cfg_.port > 0 && !cfg_.api_key.empty() && !cfg_.tls;
      if (!s_.api) s_.detail = cfg_.tls ? "Syncthing's API wants https" : "no API key";
      s_.was_running = host_.running();
      if (!s_.was_running && !host_.start()) {
        finish(Outcome::Failed, "the Syncthing pak's start script didn't run");
        break;
      }
      started_at_ = now;
      s_.phase = Phase::Starting;
      break;
    }
    case Phase::Starting: {
      s_.waited_s = now - started_at_;
      bool up = host_.running();
      if (up && s_.api) {
        std::string body;
        up = host_.http_get(cfg_.port, "/rest/system/connections", cfg_.api_key, body);
        if (up) parse_connected(body, s_.connected);
      }
      if (up) s_.phase = Phase::WaitingForPC;
      else if (now - started_at_ > kStartWait) finish_via_stop(Outcome::Failed, "Syncthing didn't start", now);
      break;
    }
    case Phase::WaitingForPC:
    case Phase::Fetching: {
      s_.waited_s = now - started_at_;
      if (!s_.api) {  // only the songs folder to go by
        double changed;
        {
          std::lock_guard<std::mutex> g(mutex_);
          changed = changed_at_;
        }
        if (changed >= 0) {
          s_.phase = Phase::Fetching;
          if (now - changed > kQuietNoApi) finish_via_stop(Outcome::Done, "", now);
        } else if (now - started_at_ > kPCWait) {
          finish_via_stop(Outcome::NoPC, "nothing arrived (Syncthing couldn't be asked)", now);
        }
        break;
      }
      std::string body;
      bool c = false;
      std::vector<std::string> peers;
      if (host_.http_get(cfg_.port, "/rest/system/connections", cfg_.api_key, body) && parse_connected(body, c, &peers)) {
        s_.connected = c;
      } else if (!host_.running()) {
        finish_via_stop(Outcome::Failed, "Syncthing stopped by itself", now);
        break;
      } else {
        c = s_.connected;  // no answer this time: as before
      }
      if (c) {
        if (connected_at_ < 0) {
          connected_at_ = now;
          s_.connect_s = now - started_at_;
        }
        if (link_at_ < 0) link_at_ = now;
        lost_at_ = -1;
        s_.phase = Phase::Fetching;
      } else {
        if (connected_at_ >= 0 && lost_at_ < 0) lost_at_ = now;
        link_at_ = -1;  // a new connection waits kSettle again for the PC's list
        complete_since_ = -1;
        s_.pc_wait_left_s = 0;
        if (connected_at_ < 0 && now - started_at_ > kPCWait) {
          finish_via_stop(Outcome::NoPC, "no connection in 2 minutes", now);
          break;
        }
        if (lost_at_ >= 0 && now - lost_at_ > kPCWait) {
          finish_via_stop(Outcome::NoPC, "the PC went away and didn't come back", now);
          break;
        }
        break;
      }
      FolderStatus f;
      std::string fb;
      if (host_.http_get(cfg_.port, "/rest/db/status?folder=" + url_encode(folder_id_), cfg_.api_key, fb) &&
          parse_folder_status(fb, f))
        s_.folder = f;
      if (s_.first_need_s < 0 && (s_.folder.need_files > 0 || s_.folder.need_bytes > 0)) s_.first_need_s = now - started_at_;
      // Both ways: what each connected device the folder is shared with still needs of this one's.
      // A device that can't be asked (an older Syncthing) doesn't hold it up.
      s_.pc = RemoteNeed();
      for (const std::string& d : peers) {
        bool shares = false;
        for (const std::string& f : folder_devices_) shares |= f == d;
        RemoteNeed r;
        std::string cb;
        if (!shares || !host_.http_get(cfg_.port, "/rest/db/completion?folder=" + url_encode(folder_id_) + "&device=" + url_encode(d),
                                       cfg_.api_key, cb) ||
            !parse_completion(cb, r))
          continue;
        s_.pc.need_items += r.need_items;
        s_.pc.need_bytes += r.need_bytes;
      }
      const bool complete = s_.folder.state == "idle" && s_.folder.need_files == 0 && s_.folder.need_bytes == 0 &&
                            s_.pc.need_items == 0 && s_.pc.need_bytes == 0;
      // complete counts once this connection has had time for the PC's list (kSettle) and the PC
      // has had time to scan a song saved just before (kPCScanWait, 0.5.1)
      const double counts_from = std::max(link_at_ + kSettle, started_at_ + pc_scan_wait_);
      if (complete && now >= counts_from) {
        if (complete_since_ < 0) complete_since_ = now;
      } else {
        complete_since_ = -1;
      }
      s_.pc_wait_left_s = complete ? int(std::max(0.0, counts_from + kQuiet - now) + 0.5) : 0;
      if (complete_since_ >= 0 && now - complete_since_ >= kQuiet) finish_via_stop(Outcome::Done, "", now);
      else if (now - connected_at_ > kMaxFetch) finish_via_stop(Outcome::Stuck, "not complete after 30 minutes", now);
      break;
    }
    case Phase::Stopping:
      if (!host_.running()) {
        s_.phase = Phase::Finished;
        s_.outcome = pending_;
      } else if (now - stop_at_ > kStopWait) {
        s_.phase = Phase::Finished;
        s_.outcome = pending_;
        s_.detail += s_.detail.empty() ? "Syncthing is still running" : "; Syncthing is still running";
      }
      break;
    case Phase::Finished:
      break;
  }
  set(s_);
}

const char* sync_outcome_text(SyncJob::Outcome o) {
  switch (o) {
    case SyncJob::Outcome::NoWifi: return "Wi-Fi is off: turn it on in NextUI, then Get new songs again";
    case SyncJob::Outcome::NoPak: return "Get new songs needs the Syncthing pak (Tools)";
    case SyncJob::Outcome::NotSetUp: return "Syncthing isn't set up for the TwillStudio folder";
    case SyncJob::Outcome::NoPC: return "The PC didn't answer: is it on, with Syncthing running?";
    case SyncJob::Outcome::Cancelled: return "Stopped: anything half-copied finishes next time";
    case SyncJob::Outcome::Stuck: return "Still not complete after 30 minutes: stopped";
    case SyncJob::Outcome::Failed: return "Syncthing didn't start";
    default: return "";
  }
}

}  // namespace twill
