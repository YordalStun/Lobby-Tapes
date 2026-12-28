#include "replay_ring.h"
#include <algorithm>
#include "gl/log.h"

namespace gl {
namespace {
constexpr size_t kMost = 420u << 20;  // more than 20 seconds at 150 Mb/s

std::shared_ptr<const AVCodecParameters> params(const AVCodecContext* c) {
  AVCodecParameters* p = avcodec_parameters_alloc();
  if (p && c) avcodec_parameters_from_context(p, c);
  return {p, [](const AVCodecParameters* x) { auto* y = const_cast<AVCodecParameters*>(x); avcodec_parameters_free(&y); }};
}

ReplayTake::Packet keep(const AVPacket* p) {
  AVPacket* c = av_packet_clone(p);
  if (!c) return nullptr;
  if (c->pts == AV_NOPTS_VALUE) c->pts = c->dts;
  if (c->pts == AV_NOPTS_VALUE) { av_packet_free(&c); return nullptr; }
  return {c, [](const AVPacket* x) { auto* y = const_cast<AVPacket*>(x); av_packet_free(&y); }};
}
}  // namespace

void ReplayRing::on(bool yes) {
  std::lock_guard lk(mu_);
  on_ = yes;
  if (yes) return;
  pictures_.clear();
  sounds_.clear();
  bytes_ = 0;
}

void ReplayRing::begin(const AVCodecContext* video, const AVCodecContext* sound) {
  auto v = params(video), s = params(sound);
  std::lock_guard lk(mu_);
  video_ = std::move(v);
  sound_ = std::move(s);
  video_tb_ = video->time_base;
  sound_tb_ = {1, sound->sample_rate};
  frame_ = video->framerate.num > 0 ? std::max<int64_t>(1, av_rescale_q(1, av_inv_q(video->framerate), video_tb_)) : 1;
  pictures_.clear();  // other pictures, another decoder: they can't follow each other
  sounds_.clear();
  bytes_ = 0;
  newest_ = 0;
}

void ReplayRing::picture(const AVPacket* p) {
  std::lock_guard lk(mu_);
  if (!on_ || !video_) return;
  if (pictures_.empty() && !(p->flags & AV_PKT_FLAG_KEY)) return;  // it can only begin with a whole picture
  auto k = keep(p);
  if (!k) return;
  newest_ = pictures_.empty() ? k->pts : std::max(newest_, k->pts);
  bytes_ += (size_t)k->size;
  const bool whole = k->flags & AV_PKT_FLAG_KEY;
  pictures_.push_back(std::move(k));
  if (whole || bytes_ > kMost) trim();
}

void ReplayRing::sound(const AVPacket* p) {
  std::lock_guard lk(mu_);
  if (!on_ || !video_) return;
  if (auto k = keep(p)) sounds_.push_back(std::move(k));
}

// Lets go of the oldest pictures up to a whole one, as long as enough stays.
void ReplayRing::trim() {
  const int64_t need = newest_ + frame_ - av_rescale_q(keep_ms_, {1, 1000}, video_tb_);
  for (;;) {
    const auto next = std::find_if(pictures_.begin() + (pictures_.empty() ? 0 : 1), pictures_.end(), [](auto& p) { return p->flags & AV_PKT_FLAG_KEY; });
    if (next == pictures_.end() || ((*next)->pts > need && bytes_ <= kMost)) break;
    for (auto i = pictures_.begin(); i != next; ++i) bytes_ -= (size_t)(*i)->size;
    pictures_.erase(pictures_.begin(), next);
  }
  if (pictures_.empty()) return;
  const int64_t from = av_rescale_q(pictures_.front()->pts, video_tb_, sound_tb_);
  while (!sounds_.empty() && sounds_.front()->pts + sounds_.front()->duration < from) sounds_.pop_front();
}

std::optional<ReplayTake> ReplayRing::take() const {
  std::lock_guard lk(mu_);
  if (!on_ || !video_ || pictures_.size() < 2) return std::nullopt;
  ReplayTake t;
  t.video = video_;
  t.sound = sound_;
  t.video_tb = video_tb_;
  t.sound_tb = sound_tb_;
  t.pictures.assign(pictures_.begin(), pictures_.end());
  t.sounds.assign(sounds_.begin(), sounds_.end());
  t.to_ms = av_rescale_q(newest_ + frame_, video_tb_, {1, 1000});
  t.from_ms = std::max(t.ms(t.pictures.front(), true), t.to_ms - keep_ms_);
  return t;
}

size_t ReplayRing::bytes() const {
  std::lock_guard lk(mu_);
  return bytes_;
}

bool save_replay(const ReplayTake& t, const fs::path& mp4, std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
  const fs::path part = fs::path(mp4.wstring() + L".part");
  const auto s = part.u8string();
  const std::string name(reinterpret_cast<const char*>(s.c_str()), s.size());
  AVFormatContext* out = nullptr;
  if (avformat_alloc_output_context2(&out, nullptr, "mp4", name.c_str()) < 0 || !out) return fail("mp4");
  AVStream* v = avformat_new_stream(out, nullptr);
  AVStream* a = t.sounds.empty() ? nullptr : avformat_new_stream(out, nullptr);
  avcodec_parameters_copy(v->codecpar, t.video.get());
  v->codecpar->codec_tag = 0;
  v->time_base = t.video_tb;
  if (a) {
    avcodec_parameters_copy(a->codecpar, t.sound.get());
    a->codecpar->codec_tag = 0;
    a->time_base = t.sound_tb;
    av_dict_set(&a->metadata, "handler_name", "Full mix", 0);
  }
  av_dict_set(&out->metadata, "encoder", "Lobby Tapes", 0);
  int r = avio_open(&out->pb, name.c_str(), AVIO_FLAG_WRITE);
  AVDictionary* o = nullptr;
  av_dict_set(&o, "movflags", "+faststart", 0);
  if (r >= 0) r = avformat_write_header(out, &o);
  const bool begun = r >= 0;
  av_dict_free(&o);
  // Both from the same moment: the first whole picture.
  const int64_t v0 = t.pictures.front()->pts, a0 = av_rescale_q(v0, t.video_tb, t.sound_tb);
  auto put = [&](const ReplayTake::Packet& p, AVStream* st, AVRational tb, int64_t from) {
    AVPacket* c = av_packet_clone(p.get());
    if (!c) return AVERROR(ENOMEM);
    c->pts -= from;
    c->dts = c->dts == AV_NOPTS_VALUE ? c->pts : c->dts - from;
    c->stream_index = st->index;
    av_packet_rescale_ts(c, tb, st->time_base);
    const int e = av_interleaved_write_frame(out, c);
    av_packet_free(&c);
    return e;
  };
  size_t n = 0;
  while (n < t.sounds.size() && t.sounds[n]->pts < a0) ++n;
  for (size_t i = 0; r >= 0 && i < t.pictures.size(); ++i) {
    const auto& p = t.pictures[i];
    for (; a && r >= 0 && n < t.sounds.size() && av_compare_ts(t.sounds[n]->pts, t.sound_tb, p->pts, t.video_tb) <= 0; ++n) r = put(t.sounds[n], a, t.sound_tb, a0);
    if (r >= 0) r = put(p, v, t.video_tb, v0);
  }
  for (; a && r >= 0 && n < t.sounds.size(); ++n) r = put(t.sounds[n], a, t.sound_tb, a0);
  if (begun) { const int e = av_write_trailer(out); if (r >= 0) r = e; }
  if (out->pb) avio_closep(&out->pb);
  avformat_free_context(out);
  std::error_code ec;
  if (r >= 0) fs::rename(part, mp4, ec);
  if (r < 0 || ec) {
    const std::string why = r < 0 ? av_err(r) : ec.message();
    fs::remove(part, ec);
    return fail(why);
  }
  return true;
}

}  // namespace gl
