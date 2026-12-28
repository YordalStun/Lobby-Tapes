#include "gpu_decode.h"
#include <d3d11_4.h>

namespace gl {

static void lock_context(void* c) { static_cast<ID3D11Multithread*>(c)->Enter(); }
static void unlock_context(void* c) { static_cast<ID3D11Multithread*>(c)->Leave(); }

// Can this graphics card decode it? Asked first: the processor needs a decoder set up differently.
bool card_decodes(const GpuDevice* gpu, const AVCodecParameters* p) {
  if (!gpu || !gpu->device) return false;
  ComPtr<ID3D11VideoDevice> v;
  if (FAILED(gpu->device.As(&v))) return false;
  const bool ten = p->format == AV_PIX_FMT_YUV420P10;
  static const GUID kHevcMain = {0x5b11d51b, 0x2f4c, 0x4452, {0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0}};
  static const GUID kHevcMain10 = {0x107af0e0, 0xef1a, 0x4d19, {0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13}};
  static const GUID kAv1 = {0xb8be4ccb, 0xcf53, 0x46ba, {0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a}};  // profile 0
  static const GUID kH264 = {0x1b81be68, 0xa0c7, 0x11d3, {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}};
  const GUID* want = p->codec_id == AV_CODEC_ID_HEVC ? (ten ? &kHevcMain10 : &kHevcMain) : p->codec_id == AV_CODEC_ID_H264 && !ten ? &kH264 : p->codec_id == AV_CODEC_ID_AV1 ? &kAv1 : nullptr;
  if (!want) return false;
  D3D11_VIDEO_DECODER_DESC d{*want, (UINT)p->width, (UINT)p->height, ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12};
  BOOL ok = FALSE;
  UINT n = 0;
  return SUCCEEDED(v->CheckVideoDecoderFormat(want, d.OutputFormat, &ok)) && ok &&
         SUCCEEDED(v->GetVideoDecoderConfigCount(&d, &n)) && n > 0;
}

AVBufferRef* share_device(const GpuDevice* gpu) {
  ComPtr<ID3D11Multithread> mt;
  if (FAILED(gpu->context.As(&mt))) return nullptr;
  AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
  if (!ref) return nullptr;
  auto* hw = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(ref->data)->hwctx);
  hw->device = gpu->device.Get();
  hw->device->AddRef();  // it lets go of it itself
  hw->lock = lock_context;
  hw->unlock = unlock_context;
  hw->lock_ctx = mt.Get();  // a decoder never outlives its device
  if (av_hwdevice_ctx_init(ref) < 0) av_buffer_unref(&ref);
  return ref;
}

AVPixelFormat on_the_card(AVCodecContext*, const AVPixelFormat* f) {
  for (auto* p = f; *p != AV_PIX_FMT_NONE; ++p)
    if (*p == AV_PIX_FMT_D3D11) return *p;
  return f[0];  // FFmpeg asks again without it when the card refuses after all
}

}  // namespace gl
