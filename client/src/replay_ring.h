#pragma once
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "ffmpeg.h"
#include "gl/util.h"

namespace gl {

// Some seconds of a recording as the encoder made them: to watch, or to keep as a clip.
struct ReplayTake {
  using Packet = std::shared_ptr<const AVPacket>;
  std::shared_ptr<const AVCodecParameters> video, sound;
  AVRational video_tb{1, 60}, sound_tb{1, 48000};
  std::vector<Packet> pictures, sounds;  // the first picture is a whole one
  int64_t from_ms = 0, to_ms = 0;        // on the recording's clock. What's before from_ms is only there to decode from
  int64_t ms(const Packet& p, bool picture) const { return av_rescale_q(p->pts, picture ? video_tb : sound_tb, {1, 1000}); }
};

// Remembers the last seconds of what's being recorded, in memory. It gets the same packets that go into the file, after
// the file has them, and only holds on to them: nothing is copied or encoded again, and the recording never waits for it.
class ReplayRing {
 public:
  explicit ReplayRing(int64_t keep_ms) : keep_ms_(keep_ms) {}
  void on(bool yes);          // off: forgets everything and keeps nothing
  void begin(const AVCodecContext* video, const AVCodecContext* sound);  // also when the game changes its size
  void picture(const AVPacket* p);
  void sound(const AVPacket* p);
  std::optional<ReplayTake> take() const;  // nothing yet: nullopt
  size_t bytes() const;

 private:
  void trim();
  const int64_t keep_ms_;
  mutable std::mutex mu_;
  bool on_ = false;
  std::shared_ptr<const AVCodecParameters> video_, sound_;
  AVRational video_tb_{1, 60}, sound_tb_{1, 48000};
  int64_t frame_ = 1;          // how long one picture lasts, in video_tb_
  std::deque<ReplayTake::Packet> pictures_, sounds_;
  size_t bytes_ = 0;
  int64_t newest_ = 0;         // the newest picture's time
};

// Writes them into an MP4, nothing encoded again.
bool save_replay(const ReplayTake& t, const fs::path& mp4, std::string* err);

}  // namespace gl
