// Where a computer's window was, so it opens there again: its normal (not maximised) position and
// size in window points, and whether it was maximised. Kept by the app as one line of settings.txt
// ("ui.window"), written "<os>:x,y,w,h,max" so the Windows and the Linux (WSL) version, which share
// that file, each only take their own.
#pragma once
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace twill {

struct WindowPlacement {
  int x = 0, y = 0, w = 0, h = 0;
  bool maximised = false;
};

struct ScreenRect {
  int x, y, w, h;
};

inline std::string format_window_placement(const char* os, const WindowPlacement& p) {
  char b[96];
  std::snprintf(b, sizeof b, "%s:%d,%d,%d,%d,%d", os, p.x, p.y, p.w, p.h, p.maximised ? 1 : 0);
  return b;
}

// False for another system's line, a broken one, or a size too small to use.
inline bool parse_window_placement(const std::string& s, const char* os, WindowPlacement& out) {
  const std::string tag = std::string(os) + ":";
  if (s.compare(0, tag.size(), tag) != 0) return false;
  WindowPlacement p;
  int max = 0;
  if (std::sscanf(s.c_str() + tag.size(), "%d,%d,%d,%d,%d", &p.x, &p.y, &p.w, &p.h, &max) != 5) return false;
  if (p.w < 320 || p.h < 240 || p.w > 32768 || p.h > 32768) return false;
  p.maximised = max != 0;
  out = p;
  return true;
}

// The placement made to fit the screens there are now: no bigger than the screen it is most on, and
// moved so all of it is on that screen (a screen unplugged since: onto the first). False if there's
// no screen at all.
inline bool fit_window_placement(WindowPlacement& p, const std::vector<ScreenRect>& screens) {
  if (screens.empty()) return false;
  size_t best = 0;
  long best_area = -1;
  for (size_t i = 0; i < screens.size(); ++i) {
    const ScreenRect& s = screens[i];
    const long w = std::max(0, std::min(p.x + p.w, s.x + s.w) - std::max(p.x, s.x));
    const long h = std::max(0, std::min(p.y + p.h, s.y + s.h) - std::max(p.y, s.y));
    if (w * h > best_area) best_area = w * h, best = i;
  }
  const ScreenRect& s = screens[best];
  p.w = std::min(p.w, s.w);
  p.h = std::min(p.h, s.h);
  p.x = std::max(s.x, std::min(p.x, s.x + s.w - p.w));
  p.y = std::max(s.y, std::min(p.y, s.y + s.h - p.h));
  return true;
}

}  // namespace twill
