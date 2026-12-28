#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct IAudioClient;

namespace gl {

// Plays a replay's sound along with its pictures. quiet() is for when you press the key to hide it: from then on nothing
// is heard any more, not even what was already on its way to the speakers.
class ReplaySound {
 public:
  ~ReplaySound() { close(); }
  void open(std::shared_ptr<const std::vector<float>> pcm);  // 48 kHz stereo
  void close();
  void run_from(int64_t ms, bool playing);   // where it is now, and whether it goes on from there
  void loud(bool on) { loud_ = on; }
  void quiet();
  bool heard() const { return !quiet_ && loud_ && playing_; }
  void mix(float* out, size_t frames, int64_t late);  // `late`: frames still waiting in front of these. Public for the tests

 private:
  void run();
  bool stream();
  std::shared_ptr<const std::vector<float>> pcm_;
  std::mutex mu_;                    // the clock
  int64_t from_ms_ = 0, since_ = 0;  // it was there then (qpc_100ns)
  std::atomic<bool> playing_{false}, loud_{true}, quiet_{true}, stop_{false};
  int64_t at_ = -1;                  // the next frame to hand out
  float gain_ = 0;
  std::mutex client_mu_;
  IAudioClient* client_ = nullptr;   // while the speakers are open
  HANDLE wake_ = nullptr;
  std::thread th_;
};

}  // namespace gl
