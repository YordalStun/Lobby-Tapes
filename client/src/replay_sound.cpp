#include "replay_sound.h"
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdlib>
#include "clock.h"
#include "gl/log.h"
#include "guard.h"

namespace gl {
using Microsoft::WRL::ComPtr;

void ReplaySound::open(std::shared_ptr<const std::vector<float>> pcm) {
  close();
  if (!pcm || pcm->empty()) return;
  pcm_ = std::move(pcm);
  at_ = -1;
  gain_ = 0;
  stop_ = quiet_ = false;
  wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  th_ = std::thread([this] { guarded("the replay's sound", [this] { run(); }); });
}

void ReplaySound::quiet() {
  quiet_ = true;
  std::lock_guard lk(client_mu_);
  if (client_) {
    client_->Stop();   // the speakers stop here
    client_->Reset();  // and what was waiting for them is thrown away
  }
}

void ReplaySound::close() {
  quiet();
  stop_ = true;
  if (wake_) SetEvent(wake_);
  if (th_.joinable()) th_.join();
  if (wake_) CloseHandle(wake_);
  wake_ = nullptr;
  playing_ = false;
  pcm_.reset();
}

void ReplaySound::run_from(int64_t ms, bool playing) {
  std::lock_guard lk(mu_);
  from_ms_ = ms;
  since_ = qpc_100ns();
  playing_ = playing;
}

void ReplaySound::mix(float* out, size_t frames, int64_t late) {
  std::fill(out, out + frames * 2, 0.f);
  if (quiet_ || !pcm_) return;
  int64_t should;
  bool on;
  {
    std::lock_guard lk(mu_);
    on = playing_;
    should = from_ms_ * 48 + (on ? (qpc_100ns() - since_) * 48 / 10'000 : 0) + late;
  }
  on = on && loud_;
  // A jump, or out of step with the pictures: go there, and come in softly so that it doesn't click.
  if (on && (at_ < 0 || std::llabs(at_ - should) > 48 * 45)) {
    at_ = should;
    gain_ = 0;
  }
  const int64_t n = (int64_t)pcm_->size() / 2;
  for (size_t i = 0; i < frames; ++i) {
    gain_ = on ? std::min(1.f, gain_ + 1 / 240.f) : std::max(0.f, gain_ - 1 / 240.f);
    if (gain_ <= 0 || at_ < 0) { if (!on) at_ = -1; continue; }
    if (at_ < n) {
      out[i * 2] = (*pcm_)[(size_t)at_ * 2] * gain_;
      out[i * 2 + 1] = (*pcm_)[(size_t)at_ * 2 + 1] * gain_;
    }
    ++at_;
  }
}

bool ReplaySound::stream() {
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDevice> dev;
  ComPtr<IAudioClient> client;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
      FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
      FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))))
    return false;  // no speakers: the pictures play without
  WAVEFORMATEX f{};
  f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
  f.nChannels = 2;
  f.nSamplesPerSec = 48000;
  f.wBitsPerSample = 32;
  f.nBlockAlign = 8;
  f.nAvgBytesPerSec = f.nSamplesPerSec * 8;
  constexpr DWORD kConvert = 0x80000000 | 0x08000000;  // AUTOCONVERTPCM, SRC_DEFAULT_QUALITY
  HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | kConvert, 400'000, 0, &f, nullptr);
  UINT32 size = 0;
  ComPtr<IAudioRenderClient> out;
  if (SUCCEEDED(hr)) hr = client->SetEventHandle(wake_);
  if (SUCCEEDED(hr)) hr = client->GetBufferSize(&size);
  if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&out));
  if (FAILED(hr)) {
    log_warn("replay: no speakers to use (0x{:08X})", (unsigned)hr);
    return false;
  }
  {
    std::lock_guard lk(client_mu_);
    if (quiet_) return true;
    if (FAILED(client->Start())) return false;
    client_ = client.Get();
  }
  DWORD task = 0;
  HANDLE pro = AvSetMmThreadCharacteristicsW(L"Audio", &task);
  bool gone = false;
  while (!stop_ && !gone) {
    WaitForSingleObject(wake_, 200);
    UINT32 used = 0;
    if (stop_ || quiet_) break;
    if (FAILED(client->GetCurrentPadding(&used))) { gone = true; break; }
    if (const UINT32 room = size - used; room > 0) {
      BYTE* data = nullptr;
      if (FAILED(out->GetBuffer(room, &data))) { gone = true; break; }
      mix(reinterpret_cast<float*>(data), room, used);
      out->ReleaseBuffer(room, 0);
    }
  }
  {
    std::lock_guard lk(client_mu_);
    client_ = nullptr;
  }
  client->Stop();
  if (pro) AvRevertMmThreadCharacteristics(pro);
  return !gone;
}

void ReplaySound::run() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  while (!stop_ && !quiet_) {
    at_ = -1;
    if (stream()) break;
    for (int i = 0; i < 20 && !stop_ && !quiet_; ++i) Sleep(50);  // other speakers: carry on with those
  }
  CoUninitialize();
}

}  // namespace gl
