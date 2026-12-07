// The battery on Linux, from the kernel's power supply folder (/sys/class/power_supply). SDL's own
// power query comes back "unknown" on many handhelds, so this is asked first; it's a header so a
// test can point it at a folder of its own.
//
// KNULLI replaces the gauge's figure with its own: its batteryplus daemon learns a voltage-to-percent
// calibration (the gauge reads well off on some handhelds: 51% where the home screen said 60%) and
// writes the result to /tmp/battery.percent, which EmulationStation, its battery HUD and its low
// battery check all read. So that file, where there is one, is what the user means by "the battery".
#pragma once
#include <dirent.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "platform/Platform.h"

namespace twill {

namespace power_detail {

// The first line of a small text file, without its line break; false if it can't be read.
inline bool read_line(const std::string& path, std::string& out) {
  FILE* f = std::fopen(path.c_str(), "r");
  if (!f) return false;
  char buf[64];
  const bool ok = std::fgets(buf, sizeof buf, f) != nullptr;
  std::fclose(f);
  if (!ok) return false;
  out = buf;
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
  return true;
}

// A percentage from a one-line file ("60"): 0 to 100, or -1 if the file is missing or says otherwise.
inline int read_percent_file(const std::string& path) {
  std::string text;
  if (path.empty() || !power_detail::read_line(path, text)) return -1;
  char* end = nullptr;
  const long percent = std::strtol(text.c_str(), &end, 10);
  return end != text.c_str() && *end == '\0' && percent >= 0 && percent <= 100 ? int(percent) : -1;
}

}  // namespace power_detail

// The battery among the supplies in `dir`: the first, by name, whose type is "Battery" (the USB and
// mains supplies beside it are not). Its charge is `calibrated`'s, a file a system keeps with a
// better figure than the gauge's (see above), if that holds one; otherwise the supply's own
// capacity, and with neither, it's passed over. Charging is the supply's, either way: "Charging",
// or "Not charging" (plugged in, but a charge limit or the heat keeps it from taking any). Not
// present if there is no such battery.
inline PowerInfo read_power_supply(const std::string& dir, const std::string& calibrated = std::string()) {
  std::vector<std::string> names;
  if (DIR* d = opendir(dir.c_str())) {
    while (const dirent* e = readdir(d))
      if (e->d_name[0] != '.') names.push_back(e->d_name);
    closedir(d);
  }
  std::sort(names.begin(), names.end());
  for (const std::string& name : names) {
    const std::string base = dir + "/" + name + "/";
    std::string type;
    if (!power_detail::read_line(base + "type", type) || type != "Battery") continue;
    int percent = power_detail::read_percent_file(calibrated);
    if (percent < 0) percent = power_detail::read_percent_file(base + "capacity");
    if (percent < 0) continue;
    PowerInfo info;
    info.present = true;
    info.percent = percent;
    std::string status;
    info.charging = power_detail::read_line(base + "status", status) &&
                    (status == "Charging" || status == "Not charging");
    return info;
  }
  return {};
}

// TWILL_BATTERY, for trying the readout on a machine with no battery (and for screenshots):
// "56" is 56% on battery, "56,charging" is charging, "none" is no battery. Null or anything else
// isn't a setting; `set` says whether it was one.
inline PowerInfo parse_battery_hook(const char* text, bool& set) {
  set = false;
  if (!text || !*text) return {};
  if (std::strcmp(text, "none") == 0) {
    set = true;
    return {};
  }
  char* end = nullptr;
  const long percent = std::strtol(text, &end, 10);
  if (end == text || percent < 0 || percent > 100) return {};
  if (*end != '\0' && std::strcmp(end, ",charging") != 0) return {};
  set = true;
  PowerInfo info;
  info.present = true;
  info.percent = int(percent);
  info.charging = *end != '\0';
  return info;
}

}  // namespace twill
