#include "replay_film.h"
#include <algorithm>
#include "ffmpeg.h"
#include "gl/log.h"
#include "gpu_decode.h"
#include "guard.h"
extern "C" {
#include <libswresample/swresample.h>
}

namespace gl {
namespace {
constexpr size_t kAhead = 4;

struct Decoder {
  AVCodecContext* c = nullptr;
  AVBufferRef* hw = nullptr;
  AVFrame* f = av_frame_alloc();
  ~Decoder() {
    av_frame_free(&f);
    avcodec_free_context(&c);
    av_buffer_unref(&hw);
  }
  bool open(const AVCodecParameters* p, AVRational tb, const GpuDevice* gpu) {
    const AVCodec* codec = avcodec_find_decoder(p->codec_id);
    if (!codec || !(c = avcodec_alloc_context3(codec))) return false;
    avcodec_parameters_to_context(c, p);
    c->pkt_timebase = tb;
    if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
      if (card_decodes(gpu, p)) hw = share_device(gpu);
      if (hw) {
        c->hw_device_ctx = av_buffer_ref(hw);
        c->get_format = on_the_card;
        c->extra_hw_frames = (int)kAhead + 4;
      } else {
        c->thread_count = 0;
        c->thread_type = FF_THREAD_SLICE;  // by whole pictures it would hold several back, and jumps would take longer
      }
    }
    return avcodec_open2(c, codec, nullptr) >= 0;
  }
};
}  // namespace

ReplayFilm::ReplayFilm(std::shared_ptr<GpuDevice> gpu, std::shared_ptr<const ReplayTake> take) : gpu_(std::move(gpu)), take_(std::move(take)) {
  want_ = take_->from_ms;
  jumps_ = 1;
  th_ = std::thread([this] {
    bool fine = false;
    guarded("the replay's pictures", [&] { run(); fine = true; });
    if (!fine) failed_ = true;
  });
}

ReplayFilm::~ReplayFilm() {
  {
    std::lock_guard lk(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  if (th_.joinable()) th_.join();
}

void ReplayFilm::go(int64_t ms) {
  {
    std::lock_guard lk(mu_);
    want_ = std::clamp(ms, take_->from_ms, std::max(take_->from_ms, take_->to_ms - 1));
    ++jumps_;
    next_.clear();
  }
  cv_.notify_all();
}

bool ReplayFilm::there() const {
  std::lock_guard lk(mu_);
  return arrived_ == jumps_;
}

ReplayFilm::Frame ReplayFilm::at(int64_t ms, int64_t* which) {
  std::unique_lock lk(mu_);
  bool moved = false;
  while (arrived_ == jumps_ && !next_.empty() && next_.front().ms <= ms) {
    now_ = std::move(next_.front());
    next_.pop_front();
    moved = true;
  }
  if (which) *which = now_.ms;
  Frame f = now_.f;
  lk.unlock();
  if (moved) cv_.notify_all();
  return f;
}

void ReplayFilm::run() {
  const auto& pics = take_->pictures;
  Decoder d;
  if (!d.open(take_->video.get(), take_->video_tb, gpu_.get())) {
    log_warn("replay: no decoder for {}", avcodec_get_name(take_->video->codec_id));
    failed_ = true;
    return;
  }
  const int64_t frame = std::max<int64_t>(1, take_->ms(pics[1], true) - take_->ms(pics[0], true));
  size_t at = 0;                 // the packet that goes in next
  int64_t out = -1;              // the last picture that came out since the decoder was emptied, ms
  int jump = 0, bad = 0;
  int64_t want = 0;
  bool looked = false, ended = false, said = false;  // looked: a first picture was shown for this jump
  for (;;) {
    {
      std::unique_lock lk(mu_);
      cv_.wait(lk, [&] { return stop_ || jumps_ != jump || (!ended && next_.size() < kAhead); });
      if (stop_) return;
      if (jumps_ != jump) {
        jump = jumps_;
        want = want_;
        looked = false;
        size_t key = 0;
        for (size_t i = 0; i < pics.size() && take_->ms(pics[i], true) <= want; ++i)
          if (pics[i]->flags & AV_PKT_FLAG_KEY) key = i;
        // Already on the way there: carry on instead of starting over.
        if (ended || out < 0 || out >= want || at <= key) {
          avcodec_flush_buffers(d.c);
          at = key;
          out = -1;
          ended = false;
        }
      }
    }
    int r = at < pics.size() ? avcodec_send_packet(d.c, pics[at].get()) : avcodec_send_packet(d.c, nullptr);
    if (r != AVERROR(EAGAIN)) ++at;
    if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_EOF && ++bad > 60) {
      log_warn("replay: can't decode it: {}", av_err(r));
      failed_ = true;
      return;
    }
    for (;;) {
      r = avcodec_receive_frame(d.c, d.f);
      if (r == AVERROR_EOF) { ended = true; break; }
      if (r < 0) break;
      bad = 0;
      const int64_t pts = d.f->best_effort_timestamp != AV_NOPTS_VALUE ? d.f->best_effort_timestamp : d.f->pts;
      const int64_t ms = av_rescale_q(pts, take_->video_tb, {1, 1000});
      if (!said) {
        said = true;
        on_card_ = d.f->format == AV_PIX_FMT_D3D11;
        log_info("replay: {}x{} {}, decoded by the {}", d.f->width, d.f->height, avcodec_get_name(d.c->codec_id), on_card_ ? "graphics card" : "processor");
      }
      out = ms;
      const bool due = ms + frame > want;  // before it: only there to get to the right one
      std::unique_lock lk(mu_);
      if (stop_) return;
      if (jumps_ != jump) { av_frame_unref(d.f); break; }
      if (!due && looked) { av_frame_unref(d.f); continue; }
      AVFrame* f = av_frame_alloc();
      av_frame_move_ref(f, d.f);
      Item one{Frame(f, [](AVFrame* p) { av_frame_free(&p); }), ms};
      if (!due || arrived_ != jump) now_ = std::move(one);  // shown at once
      else next_.push_back(std::move(one));
      looked = true;
      if (due) arrived_ = jump;
    }
    if (ended) {  // a jump to the very end can find nothing newer: what's there is the last picture
      std::lock_guard lk(mu_);
      if (jumps_ == jump) arrived_ = jump;
    }
  }
}

std::vector<float> replay_sound(const ReplayTake& t) {
  std::vector<float> pcm;
  const size_t want = (size_t)std::max<int64_t>(0, t.to_ms - t.from_ms) * 48 * 2;
  Decoder d;
  if (t.sounds.empty() || !t.sound || !d.open(t.sound.get(), t.sound_tb, nullptr)) return pcm;
  pcm.assign(want, 0.f);
  SwrContext* swr = nullptr;
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  std::vector<float> some;
  for (const auto& p : t.sounds) {
    if (avcodec_send_packet(d.c, p.get()) < 0) continue;
    while (avcodec_receive_frame(d.c, d.f) >= 0) {
      if (!swr && (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_FLT, 48000, &d.f->ch_layout, (AVSampleFormat)d.f->format, d.f->sample_rate, 0, nullptr) < 0 || swr_init(swr) < 0)) {
        swr_free(&swr);
        return {};
      }
      some.resize((size_t)swr_get_out_samples(swr, d.f->nb_samples) * 2 + 2);
      auto* o = reinterpret_cast<uint8_t*>(some.data());
      const int n = swr_convert(swr, &o, (int)some.size() / 2, const_cast<const uint8_t**>(d.f->extended_data), d.f->nb_samples);
      // Each piece where its own time says: a gap stays a gap.
      const int64_t pts = d.f->best_effort_timestamp != AV_NOPTS_VALUE ? d.f->best_effort_timestamp : d.f->pts;
      const int64_t to = (av_rescale_q(pts, t.sound_tb, {1, 48000}) - t.from_ms * 48) * 2;
      for (int64_t i = 0; i < (int64_t)n * 2; ++i)
        if (to + i >= 0 && to + i < (int64_t)want) pcm[(size_t)(to + i)] = some[(size_t)i];
      av_frame_unref(d.f);
    }
  }
  swr_free(&swr);
  return pcm;
}

}  // namespace gl
