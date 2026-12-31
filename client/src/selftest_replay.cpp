// The instant replay in the self-test.
#include "selftest_replay.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <thread>
#include "audio_encoder.h"
#include "gl/log.h"
#include "gl/replay_layout.h"
#include "guard.h"
#include "muxer.h"
#include "replay_film.h"
#include "replay_ring.h"
#include "replay_sound.h"
#include "ui/look.h"
#include "ui/replay_deck.h"
#include "video_encoder.h"

namespace gl {
bool save_png(HBITMAP bmp, int w, int h, const fs::path& file);  // screenshots.cpp

namespace {

// Everything in one picture of the game is known from its number: also how light its left upper corner is.
int light_of(int64_t frame) { return 60 + (int)(frame % 12) * 14; }

struct Scene {
  int w, h;
  std::vector<uint8_t> px;
  Scene(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_ * 4) {}
  void draw(int64_t frame, int fps) {
    const float t = (float)frame / (float)fps;
    const float s = (float)h / 720;
    struct Ball { float x, y, r; uint8_t c[3]; };
    Ball b[7];
    for (int i = 0; i < 7; ++i) {
      const float a = t * (0.5f + 0.13f * (float)i) + (float)i * 1.7f;
      b[i] = {(float)w * (0.5f + 0.38f * std::cos(a)), (float)h * (0.6f + 0.24f * std::sin(a * 1.4f)), (26 + 9 * (float)(i % 4)) * s,
              {(uint8_t)(70 + i * 24), (uint8_t)(90 + (i * 67) % 150), (uint8_t)(240 - i * 22)}};
    }
    for (int y = 0; y < h; ++y) {
      const float v = (float)y / (float)h;
      uint8_t* q = &px[(size_t)y * w * 4];
      const bool sky = v < 0.42f;
      const uint8_t base[3] = {(uint8_t)(sky ? 150 - 60 * v : 70 + 30 * v), (uint8_t)(sky ? 120 + 90 * v : 120 - 30 * v), (uint8_t)(sky ? 200 + 60 * v : 175 - 50 * v)};
      for (int x = 0; x < w; ++x, q += 4) q[0] = base[0], q[1] = base[1], q[2] = base[2], q[3] = 255;
      for (auto& o : b) {
        const float dy = (float)y - o.y;
        if (std::fabs(dy) >= o.r) continue;
        const float half = std::sqrt(o.r * o.r - dy * dy);
        for (int x = std::max(0, (int)(o.x - half)); x < std::min(w, (int)(o.x + half)); ++x) {
          uint8_t* p = &px[((size_t)y * w + x) * 4];
          p[0] = o.c[0], p[1] = o.c[1], p[2] = o.c[2];
        }
      }
    }
    const uint8_t l = (uint8_t)light_of(frame);
    for (int y = 0; y < h / 8; ++y)
      for (int x = 0; x < w / 8; ++x) for (int c = 0; c < 3; ++c) px[((size_t)y * w + x) * 4 + c] = l;
  }
};

// A game that is being recorded: into a file, and into the replay's memory beside it.
class Game {
 public:
  GpuDevice gpu;
  VideoEncoder video;
  AudioTrackEncoder sound;
  Muxer file;
  std::shared_ptr<ReplayRing> ring = std::make_shared<ReplayRing>(replay::kLength);
  Scene scene;
  std::string err;
  int64_t frames = 0;
  std::atomic<double> longest_ms{0};   // the slowest single picture while it was recorded live
  static constexpr int kFps = 30;

  Game(int w, int h) : scene(w, h) {}
  ~Game() { stop(); }
  bool open(const fs::path& mp4) {
    if (!gpu.create()) { err = "no Direct3D"; return false; }
    VideoSettings vs;
    vs.width = scene.w, vs.height = scene.h, vs.fps = kFps, vs.kbps = 4000;
    if (!video.open(&gpu, vs, &err)) return false;
    if (!sound.open(160, [this](AVPacket* p) { file.write(1, p, {1, kAudioRate}); ring->sound(p); })) { err = "no AAC"; return false; }
    if (!file.open(mp4, {{video.ctx(), "Video"}, {sound.ctx(), "Full mix"}}, &err)) return false;
    ring->begin(video.ctx(), sound.ctx());
    ring->on(true);
    return true;
  }
  void frame() {
    scene.draw(frames, kFps);
    {
      std::lock_guard lk(gpu.lock);
      gpu.context->UpdateSubresource(video.canvas(), 0, nullptr, scene.px.data(), (UINT)scene.w * 4, 0);
    }
    video.encode(frames, [this](AVPacket* p) { file.write(0, p, video.ctx()->time_base); ring->picture(p); });
    std::vector<float> s((size_t)kAudioRate / kFps * 2);  // a beep at the start of every second
    const int64_t at = frames * kAudioRate / kFps;
    for (size_t i = 0; i < s.size() / 2; ++i)
      if (const int64_t k = (at + (int64_t)i) % kAudioRate; k < kAudioRate / 10) s[i * 2] = s[i * 2 + 1] = 0.4f * std::sin(6.2831853f * 880 * (float)k / kAudioRate);
    sound.write(s.data(), (int64_t)s.size() / 2, at);
    ++frames;
  }
  void go_on() {
    th = std::thread([this] {
      guarded("the made-up game", [this] {
        int64_t next = steady_ms();
        while (!done) {
          const int64_t t0 = steady_ms();
          frame();
          longest_ms = std::max(longest_ms.load(), (double)(steady_ms() - t0));
          next += 1000 / kFps;
          if (const int64_t left = next - steady_ms(); left > 0) Sleep((DWORD)left);
        }
      });
    });
  }
  void stop() {
    done = true;
    if (th.joinable()) th.join();
  }
  void finish() {
    stop();
    video.flush([this](AVPacket* p) { file.write(0, p, video.ctx()->time_base); });
    sound.flush();
    file.close();
  }

 private:
  std::thread th;
  std::atomic<bool> done{false};
};

// The screen it's played on: a window without a border, with a picture of the game.
struct Screen {
  HWND hwnd = nullptr;
  Scene* scene = nullptr;
  static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<Screen*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (m == WM_PAINT && self && self->scene) {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      RECT r;
      GetClientRect(h, &r);
      BITMAPINFO bi{};
      bi.bmiHeader = {sizeof(BITMAPINFOHEADER), self->scene->w, -self->scene->h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
      SetStretchBltMode(dc, HALFTONE);
      StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, self->scene->w, self->scene->h, self->scene->px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
      EndPaint(h, &ps);
      return 0;
    }
    return DefWindowProcW(h, m, w, l);
  }
  void open(Scene* s, int x, int y, int w, int h) {
    static const bool reg = [] {
      WNDCLASSW wc{};
      wc.lpfnWndProc = proc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"LobbyTapesTestGame";
      return RegisterClassW(&wc) != 0;
    }();
    (void)reg;
    scene = s;
    hwnd = CreateWindowExW(0, L"LobbyTapesTestGame", L"A made-up game", WS_POPUP, x, y, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(hwnd, SW_SHOW);
    const DWORD front = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), me = GetCurrentThreadId();
    AttachThreadInput(me, front, TRUE);
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    AttachThreadInput(me, front, FALSE);
    UpdateWindow(hwnd);
  }
  bool in_front() const { return GetForegroundWindow() == hwnd; }
  ~Screen() { if (hwnd) DestroyWindow(hwnd); }
};

void pump() {
  MSG m;
  while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}
bool wait(int ms, const std::function<bool()>& done) {
  const int64_t end = steady_ms() + ms;
  while (!done()) {
    if (steady_ms() >= end) return false;
    pump();
    Sleep(4);
  }
  return true;
}

// How light the corner of a decoded picture is.
double corner(const AVFrame* f) {
  AVFrame* sw = nullptr;
  if (f->format == AV_PIX_FMT_D3D11) {
    sw = av_frame_alloc();
    if (av_hwframe_transfer_data(sw, f, 0) < 0) { av_frame_free(&sw); return -1; }
    f = sw;
  }
  double sum = 0;
  int n = 0;
  for (int y = f->height / 40; y < f->height / 10; ++y)
    for (int x = f->width / 40; x < f->width / 10; ++x, ++n) sum += f->data[0][y * f->linesize[0] + x];
  if (sw) av_frame_free(&sw);
  return n ? (sum / n - 16) * 255 / 219 : -1;
}

LPARAM at_point(float x, float y) { return MAKELPARAM((int)std::lround(x), (int)std::lround(y)); }

void screen_shot(const RECT& r, const fs::path& file) {
  const int w = r.right - r.left, h = r.bottom - r.top;
  HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
  HBITMAP b = CreateCompatibleBitmap(screen, w, h);
  HGDIOBJ old = SelectObject(dc, b);
  BitBlt(dc, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
  SelectObject(dc, old);
  save_png(b, w, h, file);
  DeleteObject(b);
  DeleteDC(dc);
  ReleaseDC(nullptr, screen);
}

}  // namespace

void check_replay(const fs::path& where, const std::function<void(bool, const std::string&, bool)>& check) {
  std::error_code ec;
  fs::remove_all(where, ec);
  fs::create_directories(where, ec);
  Game g(640, 360);
  if (!g.open(where / L"game.mp4")) { check(false, "instant replay: the made-up game can't be recorded here: " + g.err, false); return; }
  for (int i = 0; i < 27 * Game::kFps; ++i) g.frame();  // 27 seconds, faster than they'd take
  auto take = g.ring->take();
  if (!take) { check(false, "instant replay: remembers the last seconds", true); return; }
  check(take->to_ms - take->from_ms == replay::kLength && take->pictures.front()->flags & AV_PKT_FLAG_KEY && take->pictures.size() < 27 * Game::kFps,
        std::format("instant replay: remembers exactly the last 20 seconds ({} ms, {} pictures, {} KB)", take->to_ms - take->from_ms, take->pictures.size(), g.ring->bytes() / 1024), true);

  // The right picture for every moment, wherever it jumps to.
  {
    auto gpu = std::make_shared<GpuDevice>();
    gpu->create();
    ReplayFilm film(gpu, std::make_shared<const ReplayTake>(*take));
    int right = 0, tried = 0;
    std::string wrong;
    for (int64_t ms : {0, 19'900, 3'000, 3'100, 2'900, 12'345, 500, 17'777, 17'800, 9'000}) {
      const int64_t want = take->from_ms + ms;
      film.go(want);
      int64_t which = -1;
      ReplayFilm::Frame f;
      const bool came = wait(4000, [&] { f = film.at(want, &which); return film.there(); });
      f = film.at(want, &which);
      const int64_t frame = std::llround((double)which * Game::kFps / 1000);
      const double l = f ? corner(f.get()) : -1;
      ++tried;
      if (came && which <= want && want - which < 1000 / Game::kFps + 2 && std::fabs(l - light_of(frame)) < 6) ++right;
      else wrong += std::format(" [{} -> {}, light {:.0f} for {}]", want, which, l, light_of(frame));
    }
    check(right == tried, std::format("instant replay: jumps to the right picture, {} of {}{}", right, tried, wrong), true);
    // And playing on from there, none is left out.
    film.go(take->from_ms + 5000);
    wait(4000, [&] { film.at(take->from_ms + 5000); return film.there(); });
    int64_t last = -1;
    int seen = 0, gaps = 0;
    for (int64_t ms = take->from_ms + 5000; ms < take->from_ms + 8000; ms += 1000 / Game::kFps) {
      int64_t which = -1;
      wait(1000, [&] { film.at(ms, &which); return which >= ms - 1000 / Game::kFps; });
      if (last >= 0 && which - last > 1000 / Game::kFps + 2) ++gaps;
      seen += which != last;
      last = which;
    }
    check(gaps == 0 && seen > 80, std::format("instant replay: plays every picture ({} in 3 seconds, {} gaps)", seen, gaps), true);
  }
  // Its sound is where it belongs: the beeps start on whole seconds of the recording.
  const auto pcm = replay_sound(*take);
  {
    int beeps = 0, off = 0;
    int64_t quiet = 9999;
    for (size_t i = 0; i < pcm.size() / 2; ++i) {
      if (std::fabs(pcm[i * 2]) < 0.12f) { ++quiet; continue; }
      if (quiet > 48 * 300 && i > 48 * 50) {
        const int64_t ms = (take->from_ms + (int64_t)i / 48) % 1000;
        ++beeps;
        off = std::max(off, (int)std::min(ms, 1000 - ms));
      }
      quiet = 0;
    }
    check(pcm.size() == (size_t)replay::kLength * 96 && beeps >= 19 && off <= 25, std::format("instant replay: sound and picture belong together ({} beeps, at most {} ms off)", beeps, off), true);
    ReplaySound s;
    s.open(std::make_shared<const std::vector<float>>(std::vector<float>(48000 * 2 * 20, 0.5f)));
    s.run_from(1000, true);
    std::vector<float> some(960 * 2);
    auto loud = [&] { float m = 0; s.mix(some.data(), 960, 0); for (float v : some) m = std::max(m, std::fabs(v)); return m; };
    loud();
    const float before = loud();
    s.quiet();
    const float after = loud();
    check(before > 0.4f && after == 0, "instant replay: from the moment it's hidden there isn't one more sound", true);
  }
  // As a clip.
  {
    std::string err;
    const bool ok = save_replay(*take, where / L"clip.mp4", &err);
    const auto i = ok ? probe(where / L"clip.mp4") : std::nullopt;
    check(ok && i && i->width == 640 && i->audio_streams == 1 && i->duration_ms >= 19'900 && i->duration_ms < 24'500, std::format("instant replay: saves a clip ({} ms){}", i ? i->duration_ms : 0, err.empty() ? "" : ": " + err), true);
  }

  // Now the deck itself, over a game that goes on being recorded.
  Screen screen;
  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
  Scene still(640, 360);
  still.draw(100, 30);
  screen.open(&still, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top);
  wait(400, [] { return false; });
  const HWND game = screen.in_front() ? screen.hwnd : nullptr;
  if (!game) check(false, "instant replay: this PC didn't let the made-up game come to the front", false);
  g.go_on();
  ui::ReplayDeck deck;
  deck.start(GetModuleHandleW(nullptr), nullptr, 0);
  ui::ReplayDeck::Setup set{"Ctrl+Alt+F11", "Ctrl+Alt+F10", "Ctrl+Alt+F9", "Ctrl+Alt+F8", "m", 1, 0.2f, true};
  deck.setup(set);
  deck.recording(g.ring, game, "test", L"A made-up game", where);
  deck.run_on([] {});
  const HWND win = deck.state().window;
  auto key = [&](int id) { SendMessageW(win, WM_HOTKEY, (WPARAM)id, 0); };
  auto is_up = [&] { return IsWindowVisible(win) != 0; };

  key(1);
  const int64_t t0 = steady_ms();
  const bool ready = wait(6000, [&] { return deck.state().ready; });
  const auto s0 = deck.state();
  check(ready && is_up(), std::format("instant replay: opens, its first picture is there after {} ms ({})", steady_ms() - t0, s0.on_card ? "graphics card" : "processor"), true);
  if (!ready) { deck.stop(); g.finish(); return; }
  if (game) check(GetForegroundWindow() == game, "instant replay: the game keeps the keyboard", true);
  const RECT r = s0.place;
  check(r.left >= mi.rcMonitor.left && r.top >= mi.rcMonitor.top && r.right <= mi.rcMonitor.right && r.bottom <= mi.rcMonitor.bottom && r.right - r.left > 200, std::format("instant replay: it's on the screen ({}x{} on {}x{})", r.right - r.left, r.bottom - r.top, mi.rcMonitor.right, mi.rcMonitor.bottom), true);
  const auto p0 = deck.state();
  wait(1500, [] { return false; });
  const auto p1 = deck.state();
  const int64_t ran = p1.at_ms - p0.at_ms;
  check(p1.playing && ran > 1200 && ran < 1900 && std::llabs(p1.shown_ms - p1.from_ms - p1.at_ms) < 250, std::format("instant replay: it plays ({} ms in 1500, the picture is {} ms behind)", ran, p1.at_ms - (p1.shown_ms - p1.from_ms)), true);

  // The timeline: take hold of it, drag back and forth, let go.
  const auto area = replay::Box{(float)mi.rcMonitor.left, (float)mi.rcMonitor.top, (float)(mi.rcMonitor.right - mi.rcMonitor.left), (float)(mi.rcMonitor.bottom - mi.rcMonitor.top)};
  auto d = replay::lay_out(area, 640 / 360.f, 1, 1, 0.2f);
  const float ly = d.line.y + d.line.h / 2;
  auto along = [&](float share) { return at_point(d.line.x + d.line.w * share, ly); };
  SendMessageW(win, WM_LBUTTONDOWN, MK_LBUTTON, along(0.75f));
  int right = 0;
  for (float share : {0.75f, 0.5f, 0.1f, 0.9f, 0.3f}) {
    SendMessageW(win, WM_MOUSEMOVE, MK_LBUTTON, along(share));
    const int64_t want = (int64_t)(share * replay::kLength);
    right += wait(3000, [&] { const auto s = deck.state(); return std::llabs(s.at_ms - want) < 150 && std::llabs(s.shown_ms - s.from_ms - want) < 200; });
  }
  const auto held = deck.state();
  wait(300, [] { return false; });
  check(right == 5 && !held.playing && deck.state().at_ms == held.at_ms, std::format("instant replay: dragging along the timeline shows the picture under the mouse, {} of 5, and it waits there", right), true);
  SendMessageW(win, WM_LBUTTONUP, 0, along(0.3f));
  check(wait(2000, [&] { const auto s = deck.state(); return s.playing && s.at_ms > 6200 && s.at_ms < 9000; }), "instant replay: let go of, it plays on from there", true);
  key(2);
  check(wait(1000, [&] { return deck.state().at_ms < 4000; }), "instant replay: a key goes back 5 seconds", true);
  key(3);
  deck.run_on([] {});
  const auto h0 = deck.state();
  wait(1500, [] { return false; });
  const auto h1 = deck.state();
  check(h1.slow && !h1.heard && h1.at_ms - h0.at_ms > 500 && h1.at_ms - h0.at_ms < 1000, std::format("instant replay: half speed ({} ms in 1500), without sound", h1.at_ms - h0.at_ms), true);

  // The three sizes, and that the choice is there the next time.
  std::string sizes;
  bool grows = true;
  int last = 0;
  for (int i : {0, 1, 2}) {
    const auto now = deck.state().place;
    // the buttons are where the deck is now
    const auto here = replay::lay_out(area, 640 / 360.f, i == 0 ? 1 : i - 1, 1, 0.2f);
    (void)now;
    const auto p = at_point(here.sizes[i].x + here.sizes[i].w / 2, here.sizes[i].y + here.sizes[i].h / 2);
    SendMessageW(win, WM_LBUTTONDOWN, MK_LBUTTON, p);
    SendMessageW(win, WM_LBUTTONUP, 0, p);
    wait(300, [] { return false; });
    const RECT q = deck.state().place;
    sizes += std::format(" {}x{}", q.right - q.left, q.bottom - q.top);
    grows &= q.right - q.left > last && q.bottom <= mi.rcMonitor.bottom;
    last = q.right - q.left;
  }
  key(1);
  check(!is_up() && !deck.state().open, "instant replay: the same key hides it", true);
  key(1);
  wait(3000, [&] { return deck.state().ready; });
  const RECT again = deck.state().place;
  check(grows && again.right - again.left == last, "instant replay: the buttons make it small, medium and large, and it's as large the next time:" + sizes, true);
  key(1);

  // "Lobby Tapes is active": there without the keyboard, and gone by itself.
  deck.hello(game, L"Lobby Tapes is active", L"Recording a made-up game");
  const HWND tag = deck.state().tag;
  const bool said = wait(3000, [&] { return IsWindowVisible(tag) != 0; });
  const bool kept = !game || GetForegroundWindow() == game;
  check(said && kept && wait(8000, [&] { return !IsWindowVisible(tag); }), "overlay: says it's active when a game starts, and goes away again", true);

  // Really pressed: however many ways it comes in, one press is one press.
  if (game) {
    auto press = [&] {
      const WORD keys[] = {VK_CONTROL, VK_MENU, VK_F11};
      for (const bool up : {false, true}) {
        INPUT in[3]{};
        for (int i = 0; i < 3; ++i) in[i].type = INPUT_KEYBOARD, in[i].ki.wVk = keys[up ? 2 - i : i], in[i].ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        SendInput(3, in, sizeof(INPUT));
        wait(60, [] { return false; });
      }
      wait(500, [] { return false; });
    };
    // And without Windows telling it, as in a game that keeps such keys to itself.
    for (const bool told : {true, false}) {
      if (!told) deck.run_on([&] { UnregisterHotKey(win, 1); });
      int right = 0;
      std::string what;
      constexpr int kPresses = 20;
      for (int i = 0; i < kPresses; ++i) {
        const int n = deck.state().opened;
        const bool was = is_up();
        press();
        const bool ok = is_up() != was && deck.state().opened == n + (was ? 0 : 1);
        right += ok;
        what += ok ? "." : is_up() == was && deck.state().opened == n ? "-" : "+";  // missed, or counted twice
      }
      if (is_up()) key(1);
      check(right == kPresses, std::format("{} ({} of {}, {})", told ? "instant replay: one real press opens it, one hides it" : "instant replay: also in a game that keeps the keys from Windows", right, kPresses, what), true);
    }
  }

  // Hiding, whatever it's doing: right after the key, while it opens, while it's dragged, slow, while it saves.
  double worst = 0;
  int bad = 0;
  const int before = deck.state().opened;
  constexpr int kTimes = 40;
  for (int i = 0; i < kTimes; ++i) {
    key(1);
    Sleep((DWORD)((i * 37) % 260));
    if (i % 5 == 1) SendMessageW(win, WM_LBUTTONDOWN, MK_LBUTTON, along(0.4f));
    if (i % 5 == 2) key(3);
    if (i % 5 == 3) key(2);
    if (i % 20 == 4) key(4);
    const int64_t a = steady_ms();
    key(1);
    const auto s = deck.state();
    if (is_up() || IsWindowVisible(s.over) || s.open || s.heard) ++bad;
    worst = std::max({worst, s.hid_in_ms, (double)(steady_ms() - a)});
    pump();
  }
  check(bad == 0 && deck.state().opened - before == kTimes && worst < 150, std::format("instant replay: opened {} times and hidden at once every time, also halfway (at most {:.0f} ms, {} wrong)", kTimes, worst, bad), true);
  check(wait(5000, [&] { int n = 0; for (auto& e : fs::directory_iterator(where, ec)) n += e.path().filename().wstring().find(L"replay") != std::wstring::npos && e.path().extension() == L".mp4"; return n >= 2; }), "instant replay: clips saved while it was hidden are there", true);
  deck.recording_over();
  deck.run_on([] {});
  key(1);
  check(!is_up(), "instant replay: without a game there's nothing to show", true);
  deck.stop();

  // And the recording never noticed.
  g.finish();
  AVFormatContext* in = nullptr;
  int64_t pictures = 0, holes = 0, was = AV_NOPTS_VALUE, sounds = 0, sound_holes = 0, sound_was = AV_NOPTS_VALUE;
  if (avformat_open_input(&in, narrow((where / L"game.mp4").wstring()).c_str(), nullptr, nullptr) >= 0 && avformat_find_stream_info(in, nullptr) >= 0) {
    AVPacket* p = av_packet_alloc();
    while (av_read_frame(in, p) >= 0) {
      const auto tb = in->streams[p->stream_index]->time_base;
      if (p->stream_index == 0) {
        ++pictures;
        const int64_t n = av_rescale_q(p->pts, tb, {1, Game::kFps});
        if (was != AV_NOPTS_VALUE && n != was + 1) ++holes;
        was = n;
      } else {
        ++sounds;
        const int64_t n = av_rescale_q(p->pts, tb, {1, kAudioRate});
        if (sound_was != AV_NOPTS_VALUE && std::llabs(n - sound_was - 1024) > 2) ++sound_holes;
        sound_was = n;
      }
      av_packet_unref(p);
    }
    av_packet_free(&p);
  }
  avformat_close_input(&in);
  check(pictures == g.frames && holes == 0 && sound_holes == 0 && sounds > 1000,
        std::format("instant replay: the recording went on without a gap ({} of {} pictures, {} holes, {} holes in the sound; the slowest picture took {:.0f} ms)", pictures, g.frames, holes, sound_holes, g.longest_ms.load()), true);
  fs::remove_all(where, ec);
}

bool replay_pictures(const fs::path& out, const std::string& name) {
  const fs::path where = fs::temp_directory_path() / L"LobbyTapesReplayShots";
  std::error_code ec;
  fs::remove_all(where, ec);
  fs::create_directories(where, ec);
  Game g(1280, 720);
  if (!g.open(where / L"game.mp4")) { log_warn("replay pictures: {}", g.err); return false; }
  for (int i = 0; i < 22 * Game::kFps; ++i) g.frame();
  DEVMODEW was{};
  was.dmSize = sizeof(was);
  EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &was);
  bool any = false;
  const auto& w = ui::worn();
  for (auto [sw, sh] : {std::pair{1920, 1080}, {1280, 720}, {2560, 1440}, {1024, 768}}) {
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    m.dmPelsWidth = (DWORD)sw, m.dmPelsHeight = (DWORD)sh;
    m.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    if (ChangeDisplaySettingsW(&m, CDS_FULLSCREEN) != DISP_CHANGE_SUCCESSFUL) { log_info("replay pictures: no {}x{} here", sw, sh); continue; }
    wait(700, [] { return false; });
    Screen screen;
    screen.open(&g.scene, 0, 0, sw, sh);
    wait(300, [] { return false; });
    ui::ReplayDeck deck;
    deck.start(GetModuleHandleW(nullptr), nullptr, 0);
    ui::ReplayDeck::Setup set{"Ctrl+Alt+X", "Ctrl+Alt+B", "Ctrl+Alt+S", "Ctrl+Alt+C", "m", 1, 0.2f, true};
    const HWND in_front = screen.in_front() ? screen.hwnd : nullptr;
    deck.look({w.c, w.folder, w.replay, w.id != "low"});
    deck.recording(g.ring, screen.in_front() ? screen.hwnd : nullptr, "shots", L"A game", where);
    if (sw == 1920) {  // "Lobby Tapes is active", as it comes in and when it's there
      deck.hello(in_front, L"Lobby Tapes is active", L"Ctrl+Alt+X shows the last 20 seconds");
      wait(3000, [&] { return IsWindowVisible(deck.state().tag) != 0; });
      const RECT top{sw / 2 - 420, 0, sw / 2 + 420, 240};
      int64_t t = 0;
      for (const int64_t ms : {250, 450, 2500}) {
        wait((int)(ms - t), [] { return false; });
        t = ms;
        screen_shot(top, out / widen(std::format("active-{}-{}.png", name, ms)));
      }
      wait(6000, [&] { return !IsWindowVisible(deck.state().tag); });
    }
    for (const char* size : {"m", "s", "l"}) {
      if (sw != 1920 && std::string(size) != "m" && sw != 1280) continue;
      set.size = size;
      deck.setup(set);
      deck.toggle();
      deck.run_on([] {});
      wait(5000, [&] { return deck.state().ready; });
      const RECT all{0, 0, sw, sh};
      auto shot = [&](const std::string& n) { screen_shot(all, out / widen(std::format("replay-{}-{}x{}-{}.png", name, sw, sh, n))); any = true; };
      if (sw == 1920 && *size == 'm') {
        wait(130, [] { return false; });
        shot("opening-1");
        wait(120, [] { return false; });
        shot("opening-2");
      }
      wait(1500, [] { return false; });
      if (sw == 1920 && *size == 'l') {  // the timeline in the hand
        const auto d = replay::lay_out({0, 0, (float)sw, (float)sh}, 16 / 9.f, 2, 1, 0.2f);
        const auto p = at_point(d.line.x + d.line.w * 0.62f, d.line.y + 2);
        SendMessageW(deck.state().window, WM_LBUTTONDOWN, MK_LBUTTON, p);
        wait(500, [] { return false; });
      }
      shot(size);
      deck.toggle();
      deck.run_on([] {});
      wait(100, [] { return false; });
      if (sw == 1920 && *size == 'm') shot("hidden");
    }
    deck.stop();
  }
  ChangeDisplaySettingsW(nullptr, 0);
  wait(500, [] { return false; });
  g.finish();
  fs::remove_all(where, ec);
  return any;
}

}  // namespace gl
