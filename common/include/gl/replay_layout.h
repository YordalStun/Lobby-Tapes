#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

// Where everything of the instant replay's deck goes, on any screen: from a 1280x720 laptop to a 32:9 one, and on its side.
namespace gl::replay {

inline constexpr int64_t kLength = 20'000;  // ms you can look back

struct Box {
  float x = 0, y = 0, w = 0, h = 0;
  float right() const { return x + w; }
  float bottom() const { return y + h; }
  bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Deck {
  Box at;            // on the screen, whole pixels
  float u = 1;       // one unit of the drawing in pixels: type is 13 units
  bool small = false;  // no room for the reels' full size and the keys under the line
  // In pixels, from the deck's corner:
  Box sound, sizes[3], close;  // the buttons at the top
  Box video;
  Box strip;         // the cassette under it
  Box reel_l, reel_r;
  Box line;          // the timeline, as it's drawn
  Box grab;          // and where the mouse takes hold of it
};

// What's chosen is kept as one letter in the settings.
inline int size_from(const std::string& s) { return s == "s" ? 0 : s == "l" ? 2 : 1; }
inline const char* size_name(int i) { return i <= 0 ? "s" : i == 1 ? "m" : "l"; }

// `area`: the game's picture on the screen. `aspect`: of the recording. px, py: where the player put it, 0..1 of the room there is.
inline Deck lay_out(const Box& area, float aspect, int size, float px, float py) {
  Deck d;
  size = std::clamp(size, 0, 2);
  aspect = std::isfinite(aspect) && aspect > 0 ? std::clamp(aspect, 0.4f, 4.f) : 16 / 9.f;
  const float edge = std::round(std::min(area.w, area.h) * 0.02f);
  // As high as a part of the screen, unless that makes it too wide (a screen on its side, 4:3, a very wide game).
  float vh = area.h * std::array{0.24f, 0.36f, 0.56f}[(size_t)size];
  float vw = vh * aspect;
  if (const float most = area.w * std::array{0.30f, 0.43f, 0.66f}[(size_t)size]; vw > most) vw = most, vh = vw / aspect;
  // Small, medium or large is only the video. What's around it, reels, buttons and words, is always the same size on a
  // screen: as large as it takes to read it there.
  d.u = std::max(std::min(area.w, area.h) / 1080, 0.88f);
  d.small = area.w < 560 * d.u || area.h < 400 * d.u;
  const float least = (d.small ? 262 : 400) * d.u;                // what the reels and the line need
  if (vw < least && least / aspect <= area.h * 0.36f) vw = least, vh = vw / aspect;
  float shell = std::max(vw, least);                              // the video stands in the middle of a wider shell if it has to
  const float u = d.u, pad = 9 * u, top = 34 * u, under = (d.small ? 50 : 78) * u;
  if (const float room = area.w - 2 * edge - 2 * pad; shell > room) shell = room;  // a tiny window
  if (vw > shell) vw = shell, vh = vw / aspect;
  if (const float room = area.h - 2 * edge - top - under; vh > room) vh = std::max(1.f, room), vw = vh * aspect;
  d.at.w = std::round(shell + 2 * pad);
  d.at.h = std::round(top + vh + under);
  px = std::isfinite(px) ? std::clamp(px, 0.f, 1.f) : 1;
  py = std::isfinite(py) ? std::clamp(py, 0.f, 1.f) : 0;
  d.at.x = std::round(area.x + edge + px * std::max(0.f, area.w - 2 * edge - d.at.w));
  d.at.y = std::round(area.y + edge + py * std::max(0.f, area.h - 2 * edge - d.at.h));
  d.video = {std::round((d.at.w - vw) / 2), std::round(top), std::round(vw), std::round(vh)};
  const float b = 25 * u, by = (top - b) / 2 + 1 * u;
  float bx = d.at.w - pad - b;
  d.close = {bx, by, b, b};
  bx -= 8 * u;
  for (int i = 2; i >= 0; --i) d.sizes[i] = {bx -= b + 1 * u, by, b, b};
  bx -= 8 * u;
  d.sound = {bx - b, by, b, b};
  d.strip = {0, d.video.bottom(), d.at.w, d.at.h - d.video.bottom()};
  const float reel = (d.small ? 38 : 58) * u, ry = d.strip.y + (d.strip.h - reel) / 2;
  d.reel_l = {pad + 2 * u, ry, reel, reel};
  d.reel_r = {d.at.w - pad - 2 * u - reel, ry, reel, reel};
  const float lx = d.reel_l.right() + 12 * u, lw = d.reel_r.x - 12 * u - lx;
  d.line = {lx, d.strip.y + (d.small ? 33 : 38) * u, lw, 6 * u};
  d.grab = {lx - 6 * u, d.line.y - 9 * u, lw + 12 * u, 23 * u};
  return d;
}

// The other way round: dragged so that its corner is at x, y.
inline void place_of(const Box& area, const Deck& d, float x, float y, float* px, float* py) {
  const float edge = std::round(std::min(area.w, area.h) * 0.02f);
  const float rx = area.w - 2 * edge - d.at.w, ry = area.h - 2 * edge - d.at.h;
  *px = rx > 1 ? std::clamp((x - area.x - edge) / rx, 0.f, 1.f) : 0;
  *py = ry > 1 ? std::clamp((y - area.y - edge) / ry, 0.f, 1.f) : 0;
}

// 0..1 of the timeline under the mouse, also past its ends.
inline float along(const Deck& d, float x) { return d.line.w > 0 ? std::clamp((x - d.line.x) / d.line.w, 0.f, 1.f) : 0; }

}  // namespace gl::replay
