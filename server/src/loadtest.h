#pragma once
#include <functional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "encoder.h"
#include "gl/util.h"

namespace gl::server {

// How a rented server holds its processor back. Its "cores" are often shared with other customers, and what it does in the first
// minutes says little: many slow down after a while of hard work, or at the hours everybody else is busy. This works the machine
// in different ways for a day and says which of those happens, when, and how much work it can keep up.

struct LoadSample {
  double at_s = 0;        // since the start
  int64_t ms = 0;         // the clock
  std::string phase;      // cores | hold | after | rest | part | watch | disk | codec
  std::string what;       // "4 threads", "h264", "50%"
  int threads = 0;
  double speed = 0;       // work a second while working: our own unit, or seconds of video a second for an encoder, MB/s for the drive
  double paused = 0;      // part of the time the processor stood still in the middle of work (0..1)
  double worst_ms = 0;    // the longest of those
  double own = 1;         // part of the time this system gave to the test (the rest went to other programs on it)
  double stolen = 0;      // part taken by the host, where the system can tell (Linux)
};

struct LoadFinding { std::string id, title, text; bool bad = false; };
// From the samples alone, so it can be tested without a slow server at hand.
std::vector<LoadFinding> judge_load(const std::vector<LoadSample>& s, int cores);

class LoadTest {
 public:
  LoadTest(fs::path dir, double hours, std::function<bool()> stop, std::function<void(const std::string&)> say);
  // Runs it all. Stopped early, it still writes what it knows.
  bool run(std::string* err);
  fs::path report() const { return dir_ / "report.html"; }
  const std::vector<LoadSample>& samples() const { return samples_; }

 private:
  struct Work { double speed = 0, paused = 0, worst_ms = 0, own = 1, stolen = 0; };
  Work burn(int threads, double part, double seconds);  // part: of every tenth of a second, how much is work
  LoadSample& add(const std::string& phase, const std::string& what, int threads, const Work& w);
  void encode(const std::string& phase, const std::string& codec, double seconds, double every);
  void disk();
  void rest(double seconds);
  void save();
  double now() const;
  bool over() const;

  fs::path dir_;
  double total_;
  std::function<bool()> stop_;
  std::function<void(const std::string&)> say_;
  Tools tools_;
  int cores_ = 1;
  int64_t t0_ = 0, saved_ = 0;
  std::vector<LoadSample> samples_;
};

}  // namespace gl::server
