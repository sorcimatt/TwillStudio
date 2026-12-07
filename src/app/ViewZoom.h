// Zooming the arrangement and the piano roll on a computer (Ctrl + wheel, Ctrl + plus / minus,
// Alt + wheel, Ctrl + Up / Down): how wide a bar or a grid cell is drawn, and how tall a track or a
// note row. Step 0 is the handheld's layout, which has no way to change it; each step is a quarter
// of an octave (about 19%), so four steps double the size.
#pragma once
#include <algorithm>
#include <cmath>

namespace twill {

enum class Zoom : int { ArrangeWide, ArrangeTall, RollWide, RollTall, kCount };

constexpr int kZoomWideMin = -4, kZoomWideMax = 8;  // half to four times as wide
constexpr int kZoomTallMin = -2, kZoomTallMax = 6;  // rows a little shorter, or nearly three times as tall

inline bool zoom_is_tall(Zoom z) { return z == Zoom::ArrangeTall || z == Zoom::RollTall; }

inline int zoom_clamp(Zoom z, int step) {
  return zoom_is_tall(z) ? std::max(kZoomTallMin, std::min(kZoomTallMax, step))
                         : std::max(kZoomWideMin, std::min(kZoomWideMax, step));
}

inline float zoom_factor(int step) { return step == 0 ? 1.0f : std::pow(2.0f, float(step) / 4.0f); }

// A size in pixels at a zoom step: never less than `least`.
inline int zoomed(float base, int step, int least = 1) { return std::max(least, int(base * zoom_factor(step))); }

// Where a view starts, in its own units (grid cells, bars, rows), after zooming about a point `off`
// pixels into it, so what was under the point stays there: from where it started and a unit's width
// before and after. Rounded to a whole unit (the views scroll by whole cells and rows); never below 0.
inline int zoom_anchor(int start, int off, int old_w, int new_w) {
  if (old_w <= 0 || new_w <= 0) return start;
  const double at = double(start) + double(off) / old_w;  // the unit under the point
  return std::max(0, int(std::lround(at - double(off) / new_w)));
}

// The zoom step that makes a size `base` (at step 0) nearest to `want` pixels: dragging an edge.
inline int zoom_step_for(float base, float want) {
  if (base <= 0 || want <= 0) return 0;
  return int(std::lround(4.0 * std::log2(double(want) / base)));
}

}  // namespace twill
