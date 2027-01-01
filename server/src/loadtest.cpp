#include "loadtest.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include "crypto.h"
#include "load_page.h"
#include "proc.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <ctime>
#endif

namespace gl::server {
using nlohmann::json;
namespace {
using Clock = std::chrono::steady_clock;
double secs(Clock::duration d) { return std::chrono::duration<double>(d).count(); }

double thread_cpu() {
#ifdef _WIN32
  FILETIME a, b, k, u;
  if (!GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u)) return 0;
  auto n = [](FILETIME f) { return static_cast<double>((static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e7; };
  return n(k) + n(u);
#else
  timespec t{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
#endif
}
// Time the host took for others, and all time, where the system is told (Linux guests).
std::pair<double, double> steal() {
#ifdef _WIN32
  return {0, 0};
#else
  std::ifstream f("/proc/stat");
  std::string cpu;
  double v = 0, all = 0, st = 0;
  f >> cpu;
  for (int i = 0; i < 8 && (f >> v); ++i) { all += v; if (i == 7) st = v; }
  return {st, all};
#endif
}
// A little of everything a processor does, in memory that fits its own cache.
uint64_t chunk(std::vector<uint64_t>& m, uint64_t x, int rounds) {
  for (int r = 0; r < rounds; ++r)
    for (auto& v : m) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; v = v * 0x9E3779B97F4A7C15ull + x; }
  return x;
}
double middle(std::vector<double> v, double at = 0.5) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[static_cast<size_t>(std::lround(at * static_cast<double>(v.size() - 1)))];
}
std::string span(double s) {
  if (s < 90) return std::format("{:.0f} seconds", s);
  if (s < 5400) return std::format("{:.0f} minutes", s / 60);
  return std::format("{:.1f} hours", s / 3600);
}
std::string pc(double f) { return std::format("{:.0f}%", f * 100); }
}  // namespace

// ---------------------------------------------------------------- what it means

std::vector<LoadFinding> judge_load(const std::vector<LoadSample>& s, int cores) {
  std::vector<LoadFinding> out;
  auto pick = [&](const std::string& phase, const std::string& what = {}) {
    std::vector<const LoadSample*> v;
    for (auto& x : s) if (x.phase == phase && (what.empty() || x.what == what)) v.push_back(&x);
    return v;
  };
  auto speeds = [](const std::vector<const LoadSample*>& v, size_t a, size_t b) { std::vector<double> o; for (size_t i = a; i < b && i < v.size(); ++i) o.push_back(v[i]->speed); return o; };
  const LoadSample *one = nullptr, *all = nullptr;
  for (auto* x : pick("cores")) { if (x->threads == 1) one = x; if (!all || x->threads >= all->threads) all = x; }

  // 1. Does it slow down when it has worked for a while?
  const auto hold = pick("hold");
  double kept = 0;  // what's left of the speed in the long run
  if (hold.size() >= 6) {
    const size_t n = hold.size(), head = std::max<size_t>(2, n / 20), tail = std::max<size_t>(3, n / 4);
    const double first = middle(speeds(hold, 0, head)), last = middle(speeds(hold, n - tail, n));
    kept = first > 0 ? last / first : 0;
    if (kept > 0 && kept < 0.88) {
      // The moment from which it stays nearer to the slow speed than to the first one.
      const double half = (first + last) / 2;
      size_t at = n - 1;
      for (size_t i = 0; i + 2 < n; ++i) if (middle(speeds(hold, i, i + 3)) < half) { at = i; break; }
      std::string t = std::format("Under full load it kept its speed for {}, and then fell to {} of it.", span(std::max(0.0, hold[at]->at_s - hold[0]->at_s)), pc(kept));
      const auto rest = pick("rest");
      const LoadSample* back = nullptr;
      for (auto* x : rest) if (all && x->speed >= all->speed * 0.93) { back = x; break; }
      if (back) t += std::format(" After {} of rest it was back to full speed.", span(back->at_s - hold.back()->at_s));
      else if (!rest.empty()) t += std::format(" It hadn't come back after {} of rest.", span(rest.back()->at_s - hold.back()->at_s));
      out.push_back({"burst", "It slows down after working hard", t + " That's a plan with a credit of fast time, or a host that holds back whoever works too long.", true});
    } else out.push_back({"burst", "It keeps its speed", std::format("After {} of full load it still ran at {} of its first speed.", span(hold.back()->at_s - hold[0]->at_s), pc(kept)), false});
  }

  // 2. Are the cores whole ones?
  if (one && all && all->threads > 1 && one->speed > 0) {
    const double worth = all->speed / one->speed;
    const bool bad = worth < 0.7 * all->threads;
    out.push_back({"cores", bad ? "Its cores aren't whole cores" : "Its cores are real",
                   std::format("All {} together do {:.1f} times the work of one.{}", cores, worth, bad ? " They share with each other or with other customers, so count on that many and not on what the plan says." : ""), bad});
  }

  // 3. Is the processor taken away in the middle of work?
  if (one && all) {
    const bool capped = all->paused > 0.1 && one->paused < 0.03, taken = one->paused >= 0.03;
    if (capped)
      out.push_back({"cap", "There's a fixed limit on all cores together", std::format("With one core busy it runs on without a break. With all of them it stands still {} of the time, up to {:.0f} ms at once: the host allows a total and stops the server when that's used up.", pc(all->paused), all->worst_ms), true});
    else if (taken)
      out.push_back({"pauses", "The host takes the processor away", std::format("Even with one core busy it stood still {} of the time, up to {:.0f} ms at once. Others on the same machine go first.", pc(one->paused), one->worst_ms), true});
    else out.push_back({"pauses", "It isn't stopped in the middle of work", std::format("It stood still {:.1f}% of the time with one core busy and {:.1f}% with all of them.", one->paused * 100, all->paused * 100), false});
    if (one->own < 0.9)
      out.push_back({"others", "Something else on this server was busy", std::format("Other programs on it took {} of the core the test was using. Look in Task Manager and run the test again without them.", pc(1 - one->own)), true});
    double st = 0;
    for (auto& x : s) st = std::max(st, x.stolen);
    if (st > 0.05) out.push_back({"stolen", "The system counts stolen time", std::format("At worst {} of the time went to other customers.", pc(st)), true});
  }

  // 4. Does it depend on the time of day?
  const std::string every = std::format("{} threads", cores);
  const auto watch = pick("watch", every);
  if (watch.size() >= 6) {
    std::map<int, std::vector<double>> hours;
    std::vector<double> v;
    for (auto* x : watch) { v.push_back(x->speed); hours[static_cast<int>((x->ms / 3600'000) % 24)].push_back(x->speed); }
    const double high = middle(v, 0.9), low = middle(v, 0.1);
    int worst = -1;
    double ws = 1e300;
    for (auto& [h, x] : hours) if (const double m = middle(x); m < ws) { ws = m; worst = h; }
    const bool bad = high > 0 && low / high < 0.8;
    out.push_back({"neighbours", bad ? "Its speed changes with the time" : "It's as fast at any time",
                   bad ? std::format("With the same short job it was between {} and 100% of its best, without doing anything else. Slowest around {:02}:00 UTC. That's other customers on the same machine.", pc(low / high), worst)
                       : std::format("The same short job, again and again over {}, stayed within {} of its best.", span(watch.back()->at_s - watch[0]->at_s), pc(high > 0 ? low / high : 0)), bad});
  }

  // 5. How much can it do all day without being held back?
  double steady = 0;
  for (double p : {0.25, 0.5, 0.75}) {
    const auto v = pick("part", pc(p));
    if (v.size() < 4) continue;
    const double a = middle(speeds(v, 0, std::max<size_t>(2, v.size() / 5))), b = middle(speeds(v, v.size() - std::max<size_t>(2, v.size() / 4), v.size()));
    if (a > 0 && b / a >= 0.92 && (!all || b >= all->speed * 0.85)) steady = std::max(steady, p);
  }
  if (kept >= 0.88) steady = 1;
  if (!pick("part").empty() || steady > 0)
    out.push_back({"steady", steady >= 1 ? "It can work all day" : steady > 0 ? "It can work at " + pc(steady) + " all day" : "Even light work slows it down",
                   steady >= 1 ? "Encoding can run as long as it likes." : steady > 0 ? "Up to there it kept its speed. Above it the host steps in, so more work at once gains nothing in the long run." : "It was held back even at a quarter of the work.", steady < 0.5});

  // 6. The drive.
  if (const auto d = pick("disk"); !d.empty())
    out.push_back({"disk", d[0]->speed < 40 ? "The drive is slow" : "The drive isn't what holds it back", std::format("It writes {:.0f} MB a second.{}", d[0]->speed, d[0]->speed < 40 ? " Uploads and encoding wait for it." : ""), d[0]->speed < 40});

  // 7. What that means for a night.
  if (const auto& h = hold; h.size() >= 6 && h[0]->what.find("thread") == std::string::npos) {
    const std::string called = h[0]->what == "av1" ? "AV1" : h[0]->what == "hevc" ? "H.265" : "H.264";
    const double x = middle(speeds(h, h.size() - std::max<size_t>(3, h.size() / 4), h.size()));
    out.push_back({"night", "What it gets done in a night", std::format("At the speed it keeps, {:.1f}x, six quiet hours make about {:.0f} hours of 720p games smaller in {}.", x, x * 6, called), false});
  }
  return out;
}

// ---------------------------------------------------------------- the work

LoadTest::LoadTest(fs::path dir, double hours, std::function<bool()> stop, std::function<void(const std::string&)> say)
    : dir_(std::move(dir)), total_(hours * 3600), stop_(std::move(stop)), say_(std::move(say)) {
  cores_ = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
}
double LoadTest::now() const { return static_cast<double>(steady_ms() - t0_) / 1000; }
bool LoadTest::over() const { return stop_() || now() >= total_; }

LoadTest::Work LoadTest::burn(int threads, double part, double seconds) {
  struct One { double work = 0, busy = 0, paused = 0, worst = 0, cpu = 0; };
  std::vector<One> res(static_cast<size_t>(threads));
  std::vector<std::thread> th;
  const auto st0 = steal();
  const auto start = Clock::now(), end = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
  for (int i = 0; i < threads; ++i)
    th.emplace_back([&, i] {
      One o;
      std::vector<uint64_t> m(2048, static_cast<uint64_t>(i) + 1);
      uint64_t x = 88172645463325252ull + static_cast<uint64_t>(i);
      const double cpu0 = thread_cpu();
      auto slice = start;
      for (auto t = Clock::now(); t < end && !stop_();) {
        const auto until = part >= 1 ? std::min(end, t + std::chrono::milliseconds(100)) : std::min(end, slice + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(0.1 * part)));
        while (t < until) {
          x = chunk(m, x, 20);  // well under a tenth of a millisecond
          const auto n = Clock::now();
          const double d = secs(n - t);
          o.work += 1;
          o.busy += d;
          if (d > 0.002) { o.paused += d; o.worst = std::max(o.worst, d * 1000); }
          t = n;
        }
        if (part < 1) {
          slice += std::chrono::milliseconds(100);
          if (slice < t) slice = t;
          std::this_thread::sleep_until(std::min(slice, end));
          t = Clock::now();
        }
      }
      o.cpu = thread_cpu() - cpu0;
      if (x == 0) o.work += 1;  // so the work can't be left out
      res[static_cast<size_t>(i)] = o;
    });
  for (auto& t : th) t.join();
  const auto st1 = steal();
  Work w;
  double busy = 0, cpu = 0, paused = 0;
  for (auto& o : res) {
    if (o.busy > 0) w.speed += o.work / o.busy / 1000;
    busy += o.busy; cpu += o.cpu; paused += o.paused;
    w.worst_ms = std::max(w.worst_ms, o.worst);
  }
  if (busy > 0) { w.paused = paused / busy; w.own = std::min(1.0, cpu / busy); }
  if (st1.second > st0.second) w.stolen = (st1.first - st0.first) / (st1.second - st0.second);
  return w;
}

LoadSample& LoadTest::add(const std::string& phase, const std::string& what, int threads, const Work& w) {
  LoadSample s;
  s.at_s = now();
  s.ms = unix_ms();
  s.phase = phase;
  s.what = what;
  s.threads = threads;
  s.speed = w.speed; s.paused = w.paused; s.worst_ms = w.worst_ms; s.own = w.own; s.stolen = w.stolen;
  samples_.push_back(s);
  if (steady_ms() - saved_ > 60'000) save();
  return samples_.back();
}

void LoadTest::rest(double seconds) {
  const double until = std::min(total_, now() + seconds);
  while (now() < until && !stop_()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

// The real thing: the same encoder and settings as at night, on a picture that's always equally hard.
void LoadTest::encode(const std::string& phase, const std::string& codec, double seconds, double every) {
  const std::string enc = tools_.ready() ? tools_.working(codec) : "";
  const fs::path raw = dir_ / "picture.yuv";
  std::error_code ec;
  if (enc.empty() || over() || (!fs::exists(raw, ec) && !write_test_picture(raw))) return;
  MediaInfo src;
  src.codec = "rawvideo"; src.width = 1280; src.height = 720; src.fps = 60; src.seconds = 1;
  EncodeTarget t;
  t.codec = codec;
  auto cmd = tools_.command(raw, "-", src, t, enc);
  cmd.insert(std::find(cmd.begin(), cmd.end(), std::string("-i")), {"-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", "1280x720", "-r", "60", "-stream_loop", "-1"});
  cmd.erase(std::find(cmd.begin(), cmd.end(), std::string("-movflags")), cmd.end());
  cmd.insert(cmd.end(), {"-f", "null", "-"});
  std::mutex mu;
  double made = 0;
  Clock::time_point at{};
  std::string err;
  auto p = Proc::start(cmd, [&](const std::string& l) {
    if (l.rfind("out_time_us=", 0) != 0) return;
    try { const double v = std::stod(l.substr(12)) / 1e6; std::lock_guard lk(mu); made = v; at = Clock::now(); } catch (...) {}
  }, &err);
  if (!p) return say_("the encoder didn't start: " + err);
  const double until = std::min(total_, now() + seconds);
  double was = 0;
  Clock::time_point since{};
  auto mark = [&] { std::lock_guard lk(mu); was = made; since = at; };
  for (int i = 0; i < 20 && !p->wait(100) && !stop_(); ++i) {}  // it needs a moment to get going
  mark();
  auto st0 = steal();
  for (double next = now() + every; now() < until && !stop_();) {
    if (p->wait(100)) return say_("the encoder stopped: " + p->errors());
    if (now() < next && now() + 0.2 < until) continue;
    next = now() + every;
    double v = 0;
    { std::lock_guard lk(mu); if (at > since && since != Clock::time_point{}) v = (made - was) / secs(at - since); }
    const auto st1 = steal();
    Work w;
    w.speed = v;
    if (st1.second > st0.second) w.stolen = (st1.first - st0.first) / (st1.second - st0.second);
    st0 = st1;
    mark();
    if (v > 0) add(phase, codec, cores_, w);
  }
  p->kill();
}

void LoadTest::disk() {
  const fs::path file = dir_ / "drive.tmp";
  std::error_code ec;
  const auto room = fs::space(dir_, ec);
  const size_t mb = std::min<size_t>(1024, static_cast<size_t>(std::max(32.0, total_ / 20)));
  if (ec || room.available < (mb + 2048) * 1024 * 1024) return say_("no room to measure the drive");
  const std::string block = crypto::random_bytes(1 << 20);  // nothing a drive could squeeze
  const auto t0 = Clock::now();
  bool ok = true;
#ifdef _WIN32
  // Straight to the drive: otherwise it's memory that's measured.
  HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_WRITE_THROUGH, nullptr);
  ok = h != INVALID_HANDLE_VALUE;
  size_t done = 0;
  for (; ok && done < mb && !stop_() && secs(Clock::now() - t0) < 120; ++done) { DWORD n = 0; ok = WriteFile(h, block.data(), static_cast<DWORD>(block.size()), &n, nullptr) != 0; }
  if (h != INVALID_HANDLE_VALUE) { FlushFileBuffers(h); CloseHandle(h); }
#else
  size_t done = 0;
  if (FILE* f = std::fopen(file.c_str(), "wb")) {
    for (; ok && done < mb && !stop_() && secs(Clock::now() - t0) < 120; ++done) ok = std::fwrite(block.data(), 1, block.size(), f) == block.size();
    std::fflush(f);
    fsync(fileno(f));
    std::fclose(f);
  } else ok = false;
#endif
  Work w;
  w.speed = static_cast<double>(done) / std::max(0.001, secs(Clock::now() - t0));
  fs::remove(file, ec);
  if (ok && done) add("disk", "write", 1, w);
}

bool LoadTest::run(std::string* err) {
  std::error_code ec;
  fs::create_directories(dir_, ec);
  if (!fs::is_directory(dir_, ec)) { if (err) *err = "couldn't make " + dir_.string(); return false; }
  t0_ = saved_ = steady_ms();
  const double T = total_;
  auto some = [&](double part, double least, double most) { return std::clamp(T * part, least, most); };
  const std::string every = std::format("{} threads", cores_);

  say_("1 of 5: how fast it is while fresh");
  for (int n = 1;; n = std::min(cores_, n * 2)) {
    if (over()) break;
    add("cores", std::format("{} thread{}", n, n == 1 ? "" : "s"), n, burn(n, 1, some(0.002, 1, 60)));
    if (n == cores_) break;
  }
  const double fresh = samples_.empty() ? 0 : samples_.back().speed;
  disk();
  if (!tools_.ready()) say_("ffmpeg isn't here, so it works on sums instead of video");
  for (const char* c : {"h264", "hevc", "av1"}) { const double len = some(0.002, 3, 60); encode("codec", c, len, len * 2); }

  say_(std::format("2 of 5: working as hard as it can, for {}", span(T * 0.28)));
  const double step = some(0.0008, 0.5, 60);
  std::string with;  // what this machine can make: H.264 needs a graphics card or Windows' own encoder, which Windows Server leaves out
  if (tools_.ready()) for (const char* c : {"h264", "av1", "hevc"}) if (with.empty() && !tools_.working(c).empty()) with = c;
  if (!with.empty()) encode("hold", with, T * 0.28, step);
  else for (const double until = now() + T * 0.28; now() < until && !over();) add("hold", every, cores_, burn(cores_, 1, step));
  if (!over()) add("after", every, cores_, burn(cores_, 1, some(0.0005, 0.5, 20)));

  say_("3 of 5: resting, and looking how fast it comes back");
  for (const double until = now() + T * 0.08; now() < until && !over();) {
    rest(step);
    if (over()) break;
    if (add("rest", every, cores_, burn(cores_, 1, some(0.0001, 0.3, 5))).speed >= fresh * 0.97 && now() > until - T * 0.06) break;
  }

  say_("4 of 5: working a quarter, half and three quarters of the time");
  for (double p : {0.25, 0.5, 0.75}) {
    for (const double until = now() + T * 0.08; now() < until && !over();) add("part", pc(p), cores_, burn(cores_, p, step));
    rest(T * 0.02);
  }

  say_("5 of 5: a short job every few minutes, to see whether the time of day matters");
  while (!over()) {
    add("watch", every, cores_, burn(cores_, 1, some(0.0002, 0.3, 10)));
    rest(some(0.007, 0.5, 600));
  }
  fs::remove(dir_ / "picture.yuv", ec);
  save();
  return !samples_.empty();
}

void LoadTest::save() {
  saved_ = steady_ms();
  json rows = json::array(), found = json::array();
  std::string csv = "seconds,utc,phase,what,threads,speed,paused,longest_pause_ms,own,stolen\n";
  for (auto& s : samples_) {
    csv += std::format("{:.0f},{},{},{},{},{:.4f},{:.4f},{:.1f},{:.3f},{:.3f}\n", s.at_s, utc_iso(s.ms), s.phase, s.what, s.threads, s.speed, s.paused, s.worst_ms, s.own, s.stolen);
    rows.push_back({std::round(s.at_s * 10) / 10, s.ms, s.phase, s.what, s.threads, std::round(s.speed * 10000) / 10000, std::round(s.paused * 10000) / 10000, std::round(s.worst_ms * 10) / 10});
  }
  for (auto& f : judge_load(samples_, cores_)) found.push_back({{"id", f.id}, {"title", f.title}, {"text", f.text}, {"bad", f.bad}});
  atomic_write(dir_ / "samples.csv", csv);
  std::string page(kLoadPage);
  const std::string data = json{{"rows", rows}, {"found", found}, {"cores", cores_}, {"ran_s", now()}, {"planned_s", total_}}.dump();
  if (const auto at = page.find("/*DATA*/null"); at != std::string::npos) page.replace(at, 12, data);
  atomic_write(report(), page);
}

}  // namespace gl::server
