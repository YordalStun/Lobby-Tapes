#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "d3d.h"
#include "replay_ring.h"

struct AVFrame;

namespace gl {

// The pictures of a replay, decoded from memory just before they're due, on a thread of its own. It can jump anywhere.
class ReplayFilm {
 public:
  using Frame = std::shared_ptr<AVFrame>;
  ReplayFilm(std::shared_ptr<GpuDevice> gpu, std::shared_ptr<const ReplayTake> take);
  ~ReplayFilm();
  ReplayFilm(const ReplayFilm&) = delete;
  ReplayFilm& operator=(const ReplayFilm&) = delete;

  void go(int64_t ms);                 // on the recording's clock. The nearest whole picture comes first, then the right one
  Frame at(int64_t ms, int64_t* which = nullptr);  // the newest that's due (its time in `which`); null until there is one
  bool there() const;                  // the picture of the last go() has come
  bool failed() const { return failed_; }
  bool on_card() const { return on_card_; }

 private:
  void run();
  struct Item { Frame f; int64_t ms; };
  std::shared_ptr<GpuDevice> gpu_;
  std::shared_ptr<const ReplayTake> take_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Item> next_;
  Item now_{nullptr, -1};
  int64_t want_ = 0;
  int jumps_ = 0, arrived_ = 0;        // which go() it has been told about, and which one is on the screen
  bool stop_ = false;
  std::atomic<bool> failed_{false}, on_card_{false};
  std::thread th_;
};

// Its sound, whole: 48 kHz stereo from from_ms on.
std::vector<float> replay_sound(const ReplayTake& t);

}  // namespace gl
