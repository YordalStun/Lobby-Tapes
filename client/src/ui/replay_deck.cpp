#include "ui/replay_deck.h"
#include <d2d1_1.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <shellapi.h>
#include <wincodec.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include "../clock.h"
#include "../guard.h"
#include "../hotkeys.h"
#include "../replay_film.h"
#include "../replay_sound.h"
#include "gl/background.h"
#include "gl/log.h"
#include "gl/replay_layout.h"
#include "gl/util.h"
#include "ui/gfx.h"
#include "ui/mark.h"

namespace gl::ui {
namespace {

using replay::Box;
using replay::kLength;

constexpr UINT WM_DO = WM_APP + 1;      // lParam: std::function<void()>*, wParam 1: somebody waits (sent, not posted)
constexpr UINT WM_SEEN_KEY = WM_APP + 3;  // wParam: which, as with WM_HOTKEY
constexpr UINT WM_WATCH = WM_APP + 4;     // to the window that hears the keys: there are others to look for
constexpr UINT WM_LET_GO = WM_APP + 2;  // the rest of closing, after it's gone from the screen
enum { HK_SHOW = 1, HK_BACK, HK_SLOW, HK_SAVE };
enum class On { None, Video, Line, Sound, Size0, Size1, Size2, Close, Shell };

// ---------------------------------------------------------------- a window that is drawn with see-through edges

// Everything that's drawn with, on the graphics card the game's screen is on.
struct Card {
  std::shared_ptr<GpuDevice> gpu;
  HMONITOR on = nullptr;
  ComPtr<ID2D1Device> d2;
  ComPtr<IDXGIFactory2> factory;
  ComPtr<IDXGIDevice1> dxgi;
  ComPtr<IDCompositionDevice> comp;

  bool make(HMONITOR mon) {
    *this = {};
    gpu = std::make_shared<GpuDevice>();
    if (!gpu->create(mon)) return false;
    ComPtr<IDXGIAdapter> a;
    ComPtr<ID2D1Factory1> f;
    if (FAILED(gpu->device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&a)) || FAILED(a->GetParent(IID_PPV_ARGS(&factory)))) return false;
    dxgi->SetMaximumFrameLatency(1);
    if (!d2d() || FAILED(d2d()->QueryInterface(IID_PPV_ARGS(&f))) || FAILED(f->CreateDevice(dxgi.Get(), &d2))) return false;
    if (FAILED(DCompositionCreateDevice(dxgi.Get(), __uuidof(IDCompositionDevice), reinterpret_cast<void**>(comp.GetAddressOf())))) return false;
    on = mon;
    return true;
  }
  bool lost() const { return !gpu || !gpu->device || FAILED(gpu->device->GetDeviceRemovedReason()); }
};

struct Pane {
  HWND hwnd = nullptr;
  int w = 0, h = 0;
  ComPtr<IDXGISwapChain1> chain;
  ComPtr<ID2D1DeviceContext> dc;
  ComPtr<IDCompositionTarget> target;
  ComPtr<IDCompositionVisual> visual;

  void let_go() {
    if (dc) dc->SetTarget(nullptr);
    dc.Reset();
    target.Reset();
    visual.Reset();
    chain.Reset();
    w = h = 0;
  }
  bool fit(Card& c, int nw, int nh) {
    nw = std::max(nw, 8), nh = std::max(nh, 8);
    if (chain && nw == w && nh == h) return true;
    HRESULT hr = S_OK;
    if (dc) dc->SetTarget(nullptr);
    if (!chain) {
      DXGI_SWAP_CHAIN_DESC1 d{};
      d.Width = (UINT)nw;
      d.Height = (UINT)nh;
      d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d.SampleDesc.Count = 1;
      d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      d.BufferCount = 2;
      d.Scaling = DXGI_SCALING_STRETCH;
      d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
      d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
      hr = c.factory->CreateSwapChainForComposition(c.gpu->device.Get(), &d, nullptr, &chain);
      if (SUCCEEDED(hr)) hr = c.comp->CreateTargetForHwnd(hwnd, TRUE, &target);
      if (SUCCEEDED(hr)) hr = c.comp->CreateVisual(&visual);
      if (SUCCEEDED(hr)) hr = visual->SetContent(chain.Get());
      if (SUCCEEDED(hr)) hr = target->SetRoot(visual.Get());
      if (SUCCEEDED(hr)) hr = c.comp->Commit();
      if (SUCCEEDED(hr)) hr = c.d2->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc);
    } else {
      hr = chain->ResizeBuffers(0, (UINT)nw, (UINT)nh, DXGI_FORMAT_UNKNOWN, 0);
    }
    if (FAILED(hr)) {
      log_warn("replay: no window to draw on (0x{:08X})", (unsigned)hr);
      let_go();
      return false;
    }
    w = nw, h = nh;
    return true;
  }
  bool draw(const std::function<void(ID2D1DeviceContext*)>& f, UINT wait) {
    if (!chain) return false;
    ComPtr<IDXGISurface> s;
    ComPtr<ID2D1Bitmap1> b;
    const auto p = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&s))) || FAILED(dc->CreateBitmapFromDxgiSurface(s.Get(), &p, &b))) return false;
    dc->SetTarget(b.Get());
    dc->SetDpi(96, 96);
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);  // the other kind needs to know what's behind it
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    f(dc.Get());
    const HRESULT hr = dc->EndDraw();
    dc->SetTarget(nullptr);
    return SUCCEEDED(hr) && SUCCEEDED(chain->Present(wait, 0));
  }
};

// ---------------------------------------------------------------- a decoded picture, on the graphics card in the size it's shown

const char kShader[] = R"(
Texture2D luma : register(t0);
Texture2D chroma : register(t1);
SamplerState smp : register(s0);
cbuffer C : register(b0) { float4 k; float2 part; float2 step; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs_main(uint id : SV_VertexID) {
  V v;
  v.uv = float2((id << 1) & 2, id & 2);
  v.pos = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return v;
}
float4 ps_main(V v) : SV_Target {
  float2 uv = v.uv * part;
  // Four looks for each point: a 1440p picture made small has no jagged lines then.
  float y = 0;
  float2 c = 0;
  for (int i = 0; i < 4; ++i) {
    float2 o = float2((i & 1) - 0.5, (i >> 1) - 0.5) * 0.5 * step;
    float2 at = min(uv + o, part);
    y += luma.Sample(smp, at).r;
    c += chroma.Sample(smp, at).rg;
  }
  y = (y / 4 - 16.0 / 255) * 255.0 / 219;
  c = (c / 4 - 128.0 / 255) * 255.0 / 224;
  return float4(saturate(float3(y + k.x * c.y, y - k.y * c.x - k.z * c.y, y + k.w * c.x)), 1);
}
)";

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
  using Fn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
  static Fn fn = [] {
    HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
    return m ? reinterpret_cast<Fn>(GetProcAddress(m, "D3DCompile")) : nullptr;
  }();
  ComPtr<ID3DBlob> code, errs;
  if (!fn || FAILED(fn(kShader, sizeof kShader - 1, "replay", nullptr, nullptr, entry, target, 0, 0, &code, &errs))) {
    if (errs) log_warn("replay: {}", std::string((const char*)errs->GetBufferPointer(), errs->GetBufferSize()));
    return nullptr;
  }
  return code;
}

class Picture {
 public:
  void let_go() { *this = {}; }
  // Puts `f` on it. False: it couldn't.
  bool put(Card& c, const AVFrame* f, int w, int h) {
    auto* gpu = c.gpu.get();
    if (!ps_ && !init(gpu)) return false;
    ComPtr<ID3D11Multithread> mt;  // the decoder uses the same card from its own thread
    gpu->context.As(&mt);
    struct Hold { ID3D11Multithread* m; explicit Hold(ID3D11Multithread* x) : m(x) { if (m) m->Enter(); } ~Hold() { if (m) m->Leave(); } } hold(mt.Get());
    if (!out_ || w != w_ || h != h_) {
      D3D11_TEXTURE2D_DESC d{};
      d.Width = (UINT)w, d.Height = (UINT)h, d.MipLevels = d.ArraySize = 1, d.SampleDesc.Count = 1;
      d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      out_.Reset(), rtv_.Reset();
      if (FAILED(gpu->device->CreateTexture2D(&d, nullptr, &out_)) || FAILED(gpu->device->CreateRenderTargetView(out_.Get(), nullptr, &rtv_))) { out_.Reset(); return false; }
      w_ = w, h_ = h;
    }
    float part_x = 1, part_y = 1;
    if (!(f->format == AV_PIX_FMT_D3D11 ? from_card(gpu, f, &part_x, &part_y) : from_memory(gpu, f))) return false;
    const bool old = f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height < 720);
    const float v[8] = {old ? 1.402f : 1.5748f, old ? 0.34414f : 0.18732f, old ? 0.71414f : 0.46812f, old ? 1.772f : 1.8556f,
                        part_x, part_y, part_x / (float)w, part_y / (float)h};
    auto* x = gpu->context.Get();
    x->UpdateSubresource(cb_.Get(), 0, nullptr, v, 0, 0);
    ID3D11RenderTargetView* rt = rtv_.Get();
    x->OMSetRenderTargets(1, &rt, nullptr);
    x->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    const D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    x->RSSetViewports(1, &vp);
    x->RSSetState(nullptr);
    x->IASetInputLayout(nullptr);
    x->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    x->VSSetShader(vs_.Get(), nullptr, 0);
    x->GSSetShader(nullptr, nullptr, 0);
    x->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11Buffer* b = cb_.Get();
    x->PSSetConstantBuffers(0, 1, &b);
    ID3D11ShaderResourceView* in[2] = {luma_.Get(), chroma_.Get()};
    x->PSSetShaderResources(0, 2, in);
    ID3D11SamplerState* s = smp_.Get();
    x->PSSetSamplers(0, 1, &s);
    x->Draw(3, 0);
    ID3D11ShaderResourceView* none[2] = {};
    x->PSSetShaderResources(0, 2, none);
    ID3D11RenderTargetView* no = nullptr;
    x->OMSetRenderTargets(1, &no, nullptr);
    return true;
  }
  ComPtr<ID2D1Bitmap1> bitmap(ID2D1DeviceContext* dc) {
    ComPtr<IDXGISurface> s;
    ComPtr<ID2D1Bitmap1> b;
    const auto p = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    if (!out_ || FAILED(out_.As(&s)) || FAILED(dc->CreateBitmapFromDxgiSurface(s.Get(), &p, &b))) return nullptr;
    return b;
  }

 private:
  bool init(GpuDevice* gpu) {
    auto v = compile("vs_main", "vs_4_0"), p = compile("ps_main", "ps_4_0");
    if (!v || !p) return false;
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = 32;
    b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    return SUCCEEDED(gpu->device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs_)) &&
           SUCCEEDED(gpu->device->CreateBuffer(&b, nullptr, &cb_)) && SUCCEEDED(gpu->device->CreateSamplerState(&s, &smp_)) &&
           SUCCEEDED(gpu->device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps_));
  }
  bool plane(GpuDevice* gpu, int w, int h, DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>* t, ComPtr<ID3D11ShaderResourceView>* v) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = (UINT)w, d.Height = (UINT)h, d.MipLevels = d.ArraySize = 1, d.SampleDesc.Count = 1;
    d.Format = fmt;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    t->Reset(), v->Reset();
    return SUCCEEDED(gpu->device->CreateTexture2D(&d, nullptr, t->GetAddressOf())) && SUCCEEDED(gpu->device->CreateShaderResourceView(t->Get(), nullptr, v->GetAddressOf()));
  }
  bool from_card(GpuDevice* gpu, const AVFrame* f, float* px, float* py) {
    auto* src = reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    if (!nv_ || nv_w_ != d.Width || nv_h_ != d.Height || nv_fmt_ != d.Format) {
      nv_w_ = d.Width, nv_h_ = d.Height, nv_fmt_ = d.Format;
      const bool ten = d.Format == DXGI_FORMAT_P010;
      d.ArraySize = d.MipLevels = 1;
      d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      d.MiscFlags = d.CPUAccessFlags = 0;
      d.Usage = D3D11_USAGE_DEFAULT;
      nv_.Reset(), luma_.Reset(), chroma_.Reset(), y_.Reset(), uv_.Reset(), mem_w_ = 0;
      D3D11_SHADER_RESOURCE_VIEW_DESC v{};
      v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      v.Texture2D.MipLevels = 1;
      v.Format = ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
      if (FAILED(gpu->device->CreateTexture2D(&d, nullptr, &nv_)) || FAILED(gpu->device->CreateShaderResourceView(nv_.Get(), &v, &luma_))) { nv_.Reset(); return false; }
      v.Format = ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
      if (FAILED(gpu->device->CreateShaderResourceView(nv_.Get(), &v, &chroma_))) { nv_.Reset(); return false; }
    }
    gpu->context->CopySubresourceRegion(nv_.Get(), 0, 0, 0, 0, src, (UINT)(intptr_t)f->data[1], nullptr);
    *px = (float)f->width / (float)nv_w_;  // the decoder's are a little larger
    *py = (float)f->height / (float)nv_h_;
    return true;
  }
  bool from_memory(GpuDevice* gpu, const AVFrame* f) {
    const bool semi = f->format == AV_PIX_FMT_NV12;
    if (!semi && f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) return false;
    const int cw = (f->width + 1) / 2, ch = (f->height + 1) / 2;
    if (!y_ || mem_w_ != f->width || mem_h_ != f->height) {
      nv_.Reset(), nv_w_ = 0;
      if (!plane(gpu, f->width, f->height, DXGI_FORMAT_R8_UNORM, &y_, &luma_) || !plane(gpu, cw, ch, DXGI_FORMAT_R8G8_UNORM, &uv_, &chroma_)) { y_.Reset(); return false; }
      mem_w_ = f->width, mem_h_ = f->height;
    }
    gpu->context->UpdateSubresource(y_.Get(), 0, nullptr, f->data[0], (UINT)f->linesize[0], 0);
    if (semi) {
      gpu->context->UpdateSubresource(uv_.Get(), 0, nullptr, f->data[1], (UINT)f->linesize[1], 0);
    } else {
      both_.resize((size_t)cw * ch * 2);
      for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
          both_[((size_t)y * cw + x) * 2] = f->data[1][y * f->linesize[1] + x];
          both_[((size_t)y * cw + x) * 2 + 1] = f->data[2][y * f->linesize[2] + x];
        }
      gpu->context->UpdateSubresource(uv_.Get(), 0, nullptr, both_.data(), (UINT)cw * 2, 0);
    }
    return true;
  }
  ComPtr<ID3D11VertexShader> vs_;
  ComPtr<ID3D11PixelShader> ps_;
  ComPtr<ID3D11Buffer> cb_;
  ComPtr<ID3D11SamplerState> smp_;
  ComPtr<ID3D11Texture2D> out_, y_, uv_, nv_;
  ComPtr<ID3D11RenderTargetView> rtv_;
  ComPtr<ID3D11ShaderResourceView> luma_, chroma_;
  std::vector<uint8_t> both_;
  int w_ = 0, h_ = 0, mem_w_ = 0, mem_h_ = 0;
  UINT nv_w_ = 0, nv_h_ = 0;
  DXGI_FORMAT nv_fmt_ = DXGI_FORMAT_UNKNOWN;
};

float ease(float t) { t = std::clamp(t, 0.f, 1.f); return 1 - (1 - t) * (1 - t) * (1 - t); }
D2D1_RECT_F box(const Box& b) { return {b.x, b.y, b.right(), b.bottom()}; }

// "Ctrl+Alt+S" is long under a small deck: the last one is enough beside the others.
std::wstring keys_text(const std::string& s) {
  std::wstring w = widen(s);
  for (auto& c : w) if (c == L'+') c = L' ';
  return w;
}

fs::path free_name(const fs::path& dir, const std::wstring& name) {
  std::error_code ec;
  fs::path p = dir / (name + L".mp4");
  for (int n = 2; fs::exists(p, ec); ++n) p = dir / (name + L" (" + std::to_wstring(n) + L").mp4");
  return p;
}

}  // namespace

struct ReplayDeck::Impl {
  HINSTANCE inst = nullptr;
  HWND notify = nullptr;
  UINT msg = 0;
  std::thread th;
  std::atomic<bool> up{false};
  HWND tag = nullptr;                    // "Lobby Tapes is active", when a game starts
  HWND hwnd = nullptr, over = nullptr;   // the deck, and what flies across it (the mouse goes through that)

  // Only on its thread from here on.
  Setup set;
  Look wear;
  int looks = 0;                         // counts them, for the picture with the pieces
  struct { std::shared_ptr<ReplayRing> ring; HWND game = nullptr; std::string id; std::wstring name; fs::path clips; } rec;
  Card card;
  Pane pane, sky, tag_pane;
  struct { HWND game = nullptr; std::wstring title, text; int64_t asked_t = 0, shown_t = 0; bool still = false, looked = false; float u = 1; ComPtr<ID2D1Bitmap1> back; } hi;
  static constexpr float kTagW = 360, kTagH = 64, kTagSide = 90, kTagTop = 28, kTagUnder = 60;  // around it: room for what flies by
  Picture pic;
  std::shared_ptr<const ReplayTake> take;
  std::unique_ptr<ReplayFilm> film;
  ReplaySound sound;
  std::shared_ptr<std::vector<float>> pcm;
  std::atomic<int> turn{0};              // counts openings: work for an earlier one is thrown away
  bool open = false, playing = false, slow = false, ready = false, dirty = true;
  bool holding = false, held_playing = false, moving = false, moved = false, in = false;
  POINT hold_at{}, hold_from{};
  On hot = On::None, down = On::None;
  Box area;                              // the game's picture on the screen
  replay::Deck d;
  int64_t base_ms = 0, base_t = 0;       // it was at base_ms (0..kLength) then
  int64_t opened_t = 0, ready_t = 0, checked_t = 0, note_t = 0, drew_ms = -2;
  float wheel = 0;                       // how far the reels have turned
  int64_t wheel_t = 0;
  std::wstring note;                     // instead of "Last 20 seconds" for a moment
  UINT wait = 1;                         // screen refreshes for each picture: never more than 60 or so a second
  ComPtr<ID2D1Bitmap1> pieces;
  int pieces_of = -1;
  std::map<std::pair<int, int>, ComPtr<IDWriteTextFormat>> fonts;
  ComPtr<ID2D1SolidColorBrush> ink;
  std::vector<int> taken;                // the keys that are ours now
  // Some games tell Windows to keep such keys from other apps while they're in front, so they are also heard straight from the keyboard.
  // One press can come both ways: what the other way brought just before doesn't count again.
  enum Way { Told, Seen };
  struct Came { DWORD at[2] = {}; bool there[2] = {}; };
  std::map<int, Came> came;
  std::mutex watch_mu;                   // for these two
  std::map<int, Hotkey> watched;
  HWND watch_game = nullptr;
  std::atomic<HWND> watch_win{nullptr};
  std::atomic<bool> watch_up{false};     // it exists, or never will
  bool listening = false;                // only on its thread
  std::thread watcher;
  bool said_whole_screen = false;        // once for each recording
  mutable std::mutex st_mu;
  State st;

  // ---- telling

  void tell(ReplayNews n) {
    n.size = set.size, n.x = set.x, n.y = set.y, n.sound = set.sound;
    if (n.recording.empty()) n.recording = rec.id;
    auto* p = new ReplayNews(std::move(n));
    if (!notify || !PostMessageW(notify, msg, 0, reinterpret_cast<LPARAM>(p))) delete p;
  }
  void say(const std::wstring& t) { note = t, note_t = qpc_100ns(), dirty = true; }
  void remember() {
    std::lock_guard lk(st_mu);
    st.open = open;
    st.ready = ready;
    st.playing = playing && !holding;
    st.slow = slow;
    st.heard = sound.heard();
    st.at_ms = at();
    st.from_ms = take ? take->from_ms : 0;
    st.to_ms = take ? take->to_ms : 0;
    st.window = hwnd, st.over = over, st.tag = tag;
    st.place = {(LONG)d.at.x, (LONG)d.at.y, (LONG)d.at.right(), (LONG)d.at.bottom()};
    if (!open) st.shown_ms = -1;
  }

  // ---- the clock

  int64_t length() const { return take ? take->to_ms - take->from_ms : kLength; }
  bool runs() const { return open && ready && playing && !holding; }
  int64_t at() const {
    int64_t ms = base_ms;
    if (runs()) ms += (qpc_100ns() - base_t) / (slow ? 20'000 : 10'000);
    return std::clamp<int64_t>(ms, 0, length());
  }
  void clock_at(int64_t ms) {  // it's there now; the sound comes along. Half speed is silent: slowed down, voices are only a growl
    base_ms = std::clamp<int64_t>(ms, 0, length());
    base_t = qpc_100ns();
    sound.loud(set.sound && !slow);
    sound.run_from(base_ms, runs());
    dirty = true;
  }
  void jump(int64_t ms) {
    clock_at(ms);
    if (film && take) film->go(take->from_ms + base_ms);
  }

  // ---- keys

  void take_key(int id, const std::string& key) {
    if (key.empty()) return;
    if (register_hotkey(hwnd, id, key)) {
      taken.push_back(id);
      if (const auto k = parse_hotkey(key)) {
        std::lock_guard lk(watch_mu);
        watched[id] = *k;
        watch_game = rec.game;
        if (watch_win) PostMessageW(watch_win, WM_WATCH, 0, 0);
      }
    } else if (id == HK_SHOW) tell({.what = ReplayNews::KeyTaken, .text = key});
  }
  void drop_keys(bool all) {
    std::erase_if(taken, [&](int id) { return (all || id != HK_SHOW) && UnregisterHotKey(hwnd, id); });
    std::lock_guard lk(watch_mu);
    std::erase_if(watched, [&](auto& w) { return all || w.first != HK_SHOW; });
    if (watch_win) PostMessageW(watch_win, WM_WATCH, 0, 0);
  }
  bool in_front() const { return in_front(rec.game); }
  static bool in_front(HWND game) {
    const HWND front = GetForegroundWindow();
    if (!game || !front || front == game || GetAncestor(front, GA_ROOTOWNER) == GetAncestor(game, GA_ROOTOWNER)) return true;
    DWORD a = 0, b = 0;
    GetWindowThreadProcessId(front, &a);
    GetWindowThreadProcessId(game, &b);
    return a && a == b;  // another window of the game
  }
  static bool is_down(int vk) { return GetAsyncKeyState(vk) < 0; }
  // Windows hands every key to this thread, in order, however busy the PC is, and it does nothing else. Only while a game
  // is recorded that has the replay on: otherwise it isn't told anything.
  struct Keys {
    std::map<UINT, DWORD> down;  // since when (or when it last repeated), by key
    UINT mods() const { return (has(VK_CONTROL) ? MOD_CONTROL : 0) | (has(VK_MENU) ? MOD_ALT : 0) | (has(VK_SHIFT) ? MOD_SHIFT : 0) | (has(VK_LWIN) || has(VK_RWIN) ? MOD_WIN : 0); }
    bool has(UINT vk) const { return down.contains(vk); }
  } keys;                        // only on that thread
  void key_event(UINT vk, bool up) {
    const DWORD t = GetTickCount();
    // On the screen for Ctrl+Alt+Del nobody hears a key being let go.
    std::erase_if(keys.down, [&](auto& k) { return k.first != vk && t - k.second > 1000 && !is_down((int)k.first); });
    if (up) { keys.down.erase(vk); return; }
    const auto was = keys.down.find(vk);
    const bool again = was != keys.down.end() && t - was->second < 1200;  // held down, it repeats
    keys.down[vk] = t;
    if (again) return;
    std::lock_guard lk(watch_mu);
    for (auto& [id, k] : watched)
      if (k.vk == vk && keys.mods() == (k.mods & ~(UINT)MOD_NOREPEAT) && in_front(watch_game)) PostMessageW(hwnd, WM_SEEN_KEY, (WPARAM)id, 0);
  }
  static LRESULT CALLBACK watch_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self && m == WM_INPUT) {
      RAWINPUT in{};
      UINT n = sizeof in;
      if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &in, &n, sizeof(RAWINPUTHEADER)) != (UINT)-1 && in.header.dwType == RIM_TYPEKEYBOARD && in.data.keyboard.VKey < 255)
        self->key_event(in.data.keyboard.VKey, in.data.keyboard.Flags & RI_KEY_BREAK);
    } else if (self && m == WM_WATCH) {
      self->listen(h);
      return 0;
    }
    return DefWindowProcW(h, m, w, l);
  }
  void listen(HWND h) {
    bool want;
    {
      std::lock_guard lk(watch_mu);
      want = !watched.empty();
    }
    if (want == listening) return;
    RAWINPUTDEVICE d{0x01, 0x06, want ? (DWORD)RIDEV_INPUTSINK : (DWORD)RIDEV_REMOVE, want ? h : nullptr};  // the keyboard
    if (!RegisterRawInputDevices(&d, 1, sizeof d)) return log_warn("replay: can't listen to the keyboard ({})", GetLastError());
    listening = want;
    keys = {};
  }
  void watch_keys() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = watch_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"LobbyTapesReplayKeys";
    RegisterClassW(&wc);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    watch_win = CreateWindowExW(0, L"LobbyTapesReplayKeys", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, this);
    watch_up = true;
    if (!watch_win) return;
    PostMessageW(watch_win, WM_WATCH, 0, 0);
    for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) DispatchMessageW(&m);
    {
      std::lock_guard lk(watch_mu);
      watched.clear();
    }
    listen(watch_win);
    DestroyWindow(watch_win.exchange(nullptr));
  }
  void pressed(int id, Way way) {
    // When it was pressed, not when there was time for it. A message that's sent instead of posted has no time of its own.
    const DWORD t = InSendMessage() ? GetTickCount() : (DWORD)GetMessageTime();
    auto& c = came[id];
    if (c.there[1 - way] && std::abs((int)(t - c.at[1 - way])) < 250) return;
    c.at[way] = t, c.there[way] = true;
    if (id == HK_SHOW) {
      log_info("replay: key pressed{}, it's {}", way == Seen ? " (seen before Windows told)" : "", open ? "open: hiding it" : "hidden: opening it");
      toggle_now();
    } else if (!open) return;
    else if (id == HK_BACK) back();
    else if (id == HK_SLOW) slower();
    else if (id == HK_SAVE) save();
  }

  // ---- opening and hiding

  static Box place_of_game(HWND game, HMONITOR* mon) {
    *mon = MonitorFromWindow(game && IsWindow(game) ? game : GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(*mon, &mi);
    RECT m = mi.rcMonitor, r{};
    if (game && GetClientRect(game, &r) && !IsIconic(game)) {
      MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&r), 2);
      RECT both{};
      if (IntersectRect(&both, &r, &m) && both.right - both.left >= 480 && both.bottom - both.top >= 270) m = both;  // in a window: inside that
    }
    return {(float)m.left, (float)m.top, (float)(m.right - m.left), (float)(m.bottom - m.top)};
  }

  void lay() {
    const float aspect = take && take->video->height > 0 ? (float)take->video->width / (float)take->video->height : 16 / 9.f;
    d = replay::lay_out(area, aspect, replay::size_from(set.size), set.x, set.y);
    pane.fit(card, (int)d.at.w, (int)d.at.h);
    SetWindowPos(hwnd, HWND_TOPMOST, (int)d.at.x, (int)d.at.y, (int)d.at.w, (int)d.at.h, SWP_NOACTIVATE | SWP_NOREDRAW);
    lay_sky();
    drew_ms = -2;
    dirty = true;
  }
  bool flies() const { return wear.moves && !wear.opening.pieces.empty(); }
  RECT sky_box() const {  // room around the deck, as far as the game goes
    const float mx = d.at.w * 0.45f, my = d.at.h * 0.4f;
    return {(LONG)std::max(area.x, d.at.x - mx), (LONG)std::max(area.y, d.at.y - my), (LONG)std::min(area.right(), d.at.right() + mx), (LONG)std::min(area.bottom(), d.at.bottom() + my)};
  }
  void lay_sky() {
    if (!flies()) return;
    const RECT r = sky_box();
    sky.fit(card, r.right - r.left, r.bottom - r.top);
    SetWindowPos(over, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_NOREDRAW);
  }

  void prepare(HMONITOR mon) {  // when a game starts, so that the key doesn't have to wait for it
    if (card.on == mon && !card.lost()) return;
    let_go_of_card();
    if (!card.make(mon)) { card = {}; log_warn("replay: no graphics card to draw with"); }
  }
  void let_go_of_card() {
    film.reset();
    pic.let_go();
    pieces.Reset();
    pieces_of = -1;
    ink.Reset();
    pane.let_go();
    sky.let_go();
    tag_pane.let_go();
    hi.back.Reset();
    hi.looked = false;
    card = {};
  }

  void show() {
    if (open) return;
    if (!rec.ring) return log_info("replay: no game is being recorded");
    QUERY_USER_NOTIFICATION_STATE q = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&q)) && q == QUNS_RUNNING_D3D_FULL_SCREEN) {
      // Windows also says so of games it can very well draw over: open it all the same.
      log_info("replay: Windows says the game has the whole screen to itself");
      if (!std::exchange(said_whole_screen, true)) tell({.what = ReplayNews::NeedsBorderless});
    }
    auto got = rec.ring->take();
    if (!got || got->to_ms - got->from_ms < 500) {  // the recording has only just begun
      log_info("replay: nothing to show yet ({} ms, {} bytes)", got ? got->to_ms - got->from_ms : 0, rec.ring->bytes());
      return tell({.what = ReplayNews::NothingYet});
    }
    HMONITOR mon = nullptr;
    area = place_of_game(rec.game, &mon);
    prepare(mon);
    if (!card.gpu) return tell({.what = ReplayNews::CantShow});
    take = std::make_shared<const ReplayTake>(std::move(*got));
    const int mine = ++turn;
    open = playing = true;
    slow = ready = holding = moving = in = false;
    hot = down = On::None;
    note.clear();
    base_ms = 0;
    opened_t = base_t = wheel_t = checked_t = qpc_100ns();
    ready_t = 0;
    wheel = 0;
    film = std::make_unique<ReplayFilm>(card.gpu, take);
    film->go(take->from_ms);
    pcm.reset();
    background([this, mine, t = take] {
      auto p = std::make_shared<std::vector<float>>(guarded("the replay's sound", [&] { return replay_sound(*t); }, std::vector<float>()));
      post([this, mine, p] {
        if (mine != turn || !open) return;
        pcm = p;
        if (ready) hear();
      });
    });
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    wait = GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) ? (UINT)std::clamp((int)std::lround(dm.dmDisplayFrequency / 60.0), 1, 4) : 1;
    lay();
    paint();
    paint_sky();
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if (flies()) ShowWindow(over, SW_SHOWNOACTIVATE);
    take_key(HK_BACK, set.key_back);
    take_key(HK_SLOW, set.key_slow);
    take_key(HK_SAVE, set.key_save);
    {
      std::lock_guard lk(st_mu);
      ++st.opened;
    }
    log_info("replay: open, {}x{} at {},{} with the last {} ms", (int)d.at.w, (int)d.at.h, (int)d.at.x, (int)d.at.y, length());
    remember();
  }

  void hear() {
    if (!pcm || pcm->empty()) return;
    sound.open(pcm);
    clock_at(at());
  }

  // Whatever it's doing: first silent, then gone, both before anything else. There's no animation on the way out.
  void hide() {
    if (!open) return;
    const int64_t t0 = qpc_100ns();
    open = false;
    ++turn;
    sound.quiet();
    HDWP both = BeginDeferWindowPos(2);  // together, in the same picture
    constexpr UINT away = SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER;
    if (both) both = DeferWindowPos(both, over, nullptr, 0, 0, 0, 0, away);
    if (both) both = DeferWindowPos(both, hwnd, nullptr, 0, 0, 0, 0, away);
    if (!both || !EndDeferWindowPos(both)) { ShowWindow(over, SW_HIDE); ShowWindow(hwnd, SW_HIDE); }
    const double took = (double)(qpc_100ns() - t0) / 10'000;
    if (GetCapture() == hwnd) ReleaseCapture();
    holding = moving = false;
    drop_keys(false);
    {
      std::lock_guard lk(st_mu);
      st.hid_in_ms = took;
    }
    remember();
    PostMessageW(hwnd, WM_LET_GO, (WPARAM)turn.load(), 0);  // the decoder and the speakers take a moment to end: not now
  }
  void toggle_now() { open ? hide() : show(); }

  // ---- what you can do with it

  void back() { jump(at() - 5000); }
  void slower() {
    const int64_t now = at();
    slow = !slow;
    clock_at(now);
  }
  void play(bool on) {
    const int64_t now = at();
    playing = on;
    if (on && now >= length()) return jump(0);
    clock_at(now);
  }
  void save() {
    if (!take) return;
    say(L"Saving\u2026");
    background([this, t = take, r = rec, mine = turn.load()] {
      SYSTEMTIME now{};
      GetLocalTime(&now);
      std::wstring name = r.name.empty() ? L"Replay" : r.name;
      for (auto& c : name) if (wcschr(L"\\/:*?\"<>|", c) || c < 32) c = L' ';
      std::error_code ec;
      fs::create_directories(r.clips, ec);
      const fs::path file = free_name(r.clips, std::format(L"{} replay {:04}-{:02}-{:02} {:02}.{:02}.{:02}", name, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond));
      std::string err = "it couldn't be written";
      const bool ok = guarded("saving the replay", [&] { return save_replay(*t, file, &err); }, false);
      if (ok) log_info("replay: saved {}", narrow(file.wstring()));
      else log_warn("replay: not saved: {}", err);
      post([this, ok, file, err, mine, id = r.id, a = t->ms(t->pictures.front(), true), b = t->to_ms] {
        ReplayNews n;
        n.what = ok ? ReplayNews::Saved : ReplayNews::NotSaved;
        n.file = file, n.text = err, n.recording = id, n.from_ms = a, n.to_ms = b;
        tell(std::move(n));
        if (mine == turn) say(ok ? L"Clip saved" : L"Couldn't save it");
      });
    });
  }
  void resize(int i) {
    const std::string s = replay::size_name(i);
    if (s == set.size) return;
    set.size = s;
    lay();
    tell({.what = ReplayNews::Changed});
  }

  // ---- the mouse. It never comes with the keyboard: the game stays in front

  On under(float x, float y) const {
    if (d.close.has(x, y)) return On::Close;
    if (d.sound.has(x, y)) return On::Sound;
    for (int i = 0; i < 3; ++i) if (d.sizes[i].has(x, y)) return (On)((int)On::Size0 + i);
    if (d.grab.has(x, y)) return On::Line;
    if (d.video.has(x, y)) return On::Video;
    return On::Shell;
  }
  void drag_to(float x) {
    const int64_t to = (int64_t)std::llround(replay::along(d, x) * (double)length());
    if (to != base_ms) jump(to);
  }
  void mouse_down(int x, int y) {
    down = under((float)x, (float)y);
    SetCapture(hwnd);
    if (down == On::Line) {
      held_playing = playing;
      const int64_t now = at();
      holding = true;
      clock_at(now);
      drag_to((float)x);
    } else if (down == On::Shell) {
      moving = true, moved = false;
      GetCursorPos(&hold_at);
      hold_from = {(LONG)d.at.x, (LONG)d.at.y};
    }
    dirty = true;
  }
  void mouse_move(int x, int y) {
    if (holding) return drag_to((float)x);
    if (moving) {
      POINT p{};
      GetCursorPos(&p);
      if (!moved && std::abs(p.x - hold_at.x) + std::abs(p.y - hold_at.y) < 5) return;
      moved = true;
      replay::place_of(area, d, (float)(hold_from.x + p.x - hold_at.x), (float)(hold_from.y + p.y - hold_at.y), &set.x, &set.y);
      const auto n = replay::lay_out(area, d.video.w / std::max(1.f, d.video.h), replay::size_from(set.size), set.x, set.y);
      d.at.x = n.at.x, d.at.y = n.at.y;
      SetWindowPos(hwnd, nullptr, (int)d.at.x, (int)d.at.y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
      lay_sky();
      dirty = true;
      return;
    }
    if (!in) {
      TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&t);
      in = true;
    }
    if (const On o = under((float)x, (float)y); o != hot) hot = o, dirty = true;
  }
  void mouse_up(int x, int y, bool clicked) {
    const On was = std::exchange(down, On::None);
    if (std::exchange(holding, false)) {
      const int64_t here = base_ms;
      playing = held_playing;
      if (here >= length() && playing) jump(0);
      else clock_at(here);
    }
    if (std::exchange(moving, false) && moved) tell({.what = ReplayNews::Changed});
    dirty = true;
    if (!clicked || under((float)x, (float)y) != was) return;
    switch (was) {
      case On::Close: hide(); break;
      case On::Video: play(!playing); break;
      case On::Sound:
        set.sound = !set.sound;
        clock_at(at());
        tell({.what = ReplayNews::Changed});
        break;
      case On::Size0: case On::Size1: case On::Size2: resize((int)was - (int)On::Size0); break;
      default: break;
    }
  }

  // ---- drawing

  ID2D1SolidColorBrush* brush(ID2D1RenderTarget* rt, uint32_t c, float a = 1) {
    if (!ink) rt->CreateSolidColorBrush(rgb(c, a), &ink);
    else ink->SetColor(rgb(c, a));
    return ink.Get();
  }
  IDWriteTextFormat* font(float size, bool bold) {
    auto& f = fonts[{(int)std::lround(size * 4), bold}];
    if (!f) {
      dwrite()->CreateTextFormat(L"Segoe UI", nullptr, bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
      if (f) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    return f.Get();
  }
  float width_of(const std::wstring& s, float size, bool bold) {
    ComPtr<IDWriteTextLayout> l;
    DWRITE_TEXT_METRICS m{};
    if (auto* f = font(size, bold); f && SUCCEEDED(dwrite()->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4000, 100, &l))) l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
  }
  void text(ID2D1RenderTarget* rt, const std::wstring& s, D2D1_RECT_F r, float size, uint32_t c, bool bold = false, DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {
    auto* f = font(size, bold);
    if (!f) return;
    f->SetTextAlignment(al);
    rt->DrawText(s.c_str(), (UINT32)s.size(), f, r, brush(rt, c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
  void across_fill(ID2D1RenderTarget* rt, D2D1_RECT_F r, float radius, uint32_t a, uint32_t b, bool downwards = false) {
    const D2D1_GRADIENT_STOP s[2] = {{0, rgb(a)}, {1, rgb(b)}};
    ComPtr<ID2D1GradientStopCollection> l;
    ComPtr<ID2D1LinearGradientBrush> g;
    if (FAILED(rt->CreateGradientStopCollection(s, 2, &l)) ||
        FAILED(rt->CreateLinearGradientBrush({{r.left, r.top}, downwards ? D2D1_POINT_2F{r.left, r.bottom} : D2D1_POINT_2F{r.right, r.top}}, l.Get(), &g))) return;
    rt->FillRoundedRectangle({r, radius, radius}, g.Get());
  }

  void reel(ID2D1RenderTarget* rt, const Box& b, float wound) {
    const auto& c = wear.c;
    const D2D1_POINT_2F m{b.x + b.w / 2, b.y + b.h / 2};
    const float s = b.w / 58;
    rt->FillEllipse({m, 28 * s, 28 * s}, brush(rt, c.well));
    rt->DrawEllipse({m, 28 * s, 28 * s}, brush(rt, c.edge), 1.5f * s);
    const float r = 13 + 12.5f * std::sqrt(std::clamp(wound, 0.f, 1.f));  // tape wound on a reel: twice as much isn't twice as wide
    rt->FillEllipse({m, r * s, r * s}, brush(rt, c.notch));
    rt->DrawEllipse({m, (r - 3) * s, (r - 3) * s}, brush(rt, c.well, 0.35f), 1 * s);
    rt->FillEllipse({m, 11 * s, 11 * s}, brush(rt, c.text));
    rt->FillEllipse({m, 6.5f * s, 6.5f * s}, brush(rt, c.well));
    for (int i = 0; i < 6; ++i) {
      const float a = (wheel + (float)i * 60) * 0.0174533f, x = std::cos(a), y = std::sin(a);
      rt->DrawLine({m.x + x * 4.6f * s, m.y + y * 4.6f * s}, {m.x + x * 9 * s, m.y + y * 9 * s}, brush(rt, c.text), 3.2f * s);
    }
  }

  void button(ID2D1RenderTarget* rt, const Box& b, On what, bool chosen) {
    const auto& c = wear.c;
    const bool on = hot == what || down == what;
    if (chosen || on) rt->FillRoundedRectangle({box(b), 6 * d.u, 6 * d.u}, brush(rt, chosen ? c.edge : c.panel2, chosen ? 1.f : 0.9f));
    const D2D1_POINT_2F m{b.x + b.w / 2, b.y + b.h / 2};
    const float u = d.u;
    const uint32_t col = chosen ? c.accent : on ? c.text : c.muted;
    if (what >= On::Size0 && what <= On::Size2) {  // three screens, small to large
      const float w = 4.f + 2.4f * (float)((int)what - (int)On::Size0), h = w * 0.64f;
      const D2D1_RECT_F r{m.x - w * u, m.y - h * u, m.x + w * u, m.y + h * u};
      if (chosen) rt->FillRoundedRectangle({r, 1.5f * u, 1.5f * u}, brush(rt, col));
      else rt->DrawRoundedRectangle({r, 1.5f * u, 1.5f * u}, brush(rt, col), 1.4f * u);
    } else if (what == On::Close) {
      const float k = 4.4f * u;
      rt->DrawLine({m.x - k, m.y - k}, {m.x + k, m.y + k}, brush(rt, col), 1.7f * u);
      rt->DrawLine({m.x - k, m.y + k}, {m.x + k, m.y - k}, brush(rt, col), 1.7f * u);
    } else if (what == On::Sound) {
      const float x = m.x - 3 * u;
      rt->FillRectangle({x - 4.5f * u, m.y - 2.4f * u, x - 1 * u, m.y + 2.4f * u}, brush(rt, col));
      ComPtr<ID2D1PathGeometry> g;
      ComPtr<ID2D1GeometrySink> s;
      if (SUCCEEDED(d2d()->CreatePathGeometry(&g)) && SUCCEEDED(g->Open(&s))) {
        s->BeginFigure({x - 2.5f * u, m.y - 2.4f * u}, D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine({x + 1.8f * u, m.y - 6 * u});
        s->AddLine({x + 1.8f * u, m.y + 6 * u});
        s->AddLine({x - 2.5f * u, m.y + 2.4f * u});
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (set.sound)
          for (float k : {3.4f, 6.6f}) {
            s->BeginFigure({x + 3.6f * u, m.y - k * u}, D2D1_FIGURE_BEGIN_HOLLOW);
            s->AddArc({{x + 3.6f * u, m.y + k * u}, {k * u, k * u}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL});
            s->EndFigure(D2D1_FIGURE_END_OPEN);
          }
        s->Close();
        rt->FillGeometry(g.Get(), brush(rt, col));
        if (set.sound) rt->DrawGeometry(g.Get(), brush(rt, col), 1.3f * u);
      }
      if (!set.sound) {
        const float k = 2.6f * u, cx = x + 6.6f * u;
        rt->DrawLine({cx - k, m.y - k}, {cx + k, m.y + k}, brush(rt, col), 1.5f * u);
        rt->DrawLine({cx - k, m.y + k}, {cx + k, m.y - k}, brush(rt, col), 1.5f * u);
      }
    }
  }

  float opened_for() const { return (float)(qpc_100ns() - opened_t) / 1e7f; }
  float ready_for() const { return ready ? (float)(qpc_100ns() - ready_t) / 1e7f : -1; }

  void draw(ID2D1DeviceContext* rt) {
    const auto& c = wear.c;
    const float u = d.u, W = d.at.w, H = d.at.h;
    const float in_ = wear.moves ? ease(opened_for() / 0.16f) : 1;
    if (in_ < 1) rt->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), in_), nullptr);
    rt->SetTransform(D2D1::Matrix3x2F::Translation(0, 16 * u * (1 - in_)));
    // the shell
    const D2D1_RECT_F shell{0.5f, 0.5f, W - 0.5f, H - 0.5f};
    across_fill(rt, shell, 15 * u, c.panel2, c.night, true);
    rt->DrawRoundedRectangle({shell, 15 * u, 15 * u}, brush(rt, c.edge), std::max(1.f, 1.2f * u));
    // the buttons
    text(rt, L"Replay", {d.video.x + 3 * u, d.close.y, d.sound.x, d.close.bottom()}, 13.5f * u, c.muted, true);
    button(rt, d.sound, On::Sound, false);
    for (int i = 0; i < 3; ++i) button(rt, d.sizes[i], (On)((int)On::Size0 + i), replay::size_from(set.size) == i);
    button(rt, d.close, On::Close, false);
    // the video
    const D2D1_RECT_F v = box(d.video);
    rt->FillRoundedRectangle({v, 9 * u, 9 * u}, brush(rt, c.well));
    if (ready) {
      D2D1_RECT_F shows = v;
      if (wear.moves) {
        const float k = ease((ready_for() - wear.opening.reveal_after) / wear.opening.reveal_takes);
        if (wear.opening.across) shows.right = v.left + (v.right - v.left) * k;
        else shows.top = v.bottom - (v.bottom - v.top) * k;
      }
      if (auto b = pic.bitmap(rt); b && shows.right > shows.left + 1 && shows.bottom > shows.top + 1) {
        ComPtr<ID2D1BitmapBrush> bb;
        const auto place = D2D1::BrushProperties(1, D2D1::Matrix3x2F::Scale(d.video.w / b->GetSize().width, d.video.h / b->GetSize().height) * D2D1::Matrix3x2F::Translation(v.left, v.top));
        if (SUCCEEDED(rt->CreateBitmapBrush(b.Get(), D2D1::BitmapBrushProperties(), place, &bb))) {
          rt->PushAxisAlignedClip(shows, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
          rt->FillRoundedRectangle({v, 9 * u, 9 * u}, bb.Get());
          rt->PopAxisAlignedClip();
        }
      }
      if (!playing && !holding) {
        const D2D1_POINT_2F m{(v.left + v.right) / 2, (v.top + v.bottom) / 2};
        rt->FillEllipse({m, 24 * u, 24 * u}, brush(rt, c.night, 0.72f));
        for (float x : {-5.5f, 5.5f}) rt->FillRoundedRectangle({{m.x + (x - 2.6f) * u, m.y - 8.5f * u, m.x + (x + 2.6f) * u, m.y + 8.5f * u}, 1.5f * u, 1.5f * u}, brush(rt, c.text));
      }
      if (slow) {
        const std::wstring s = L"Half speed";
        const float w = width_of(s, 13 * u, true) + 18 * u;
        const D2D1_RECT_F r{v.right - w - 8 * u, v.top + 8 * u, v.right - 8 * u, v.top + 30 * u};
        rt->FillRoundedRectangle({r, 11 * u, 11 * u}, brush(rt, c.night, 0.88f));
        text(rt, s, r, 13 * u, c.accent2, true, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
    }
    // the cassette under it
    const float share = length() > 0 ? (float)at() / (float)length() : 0;
    reel(rt, d.reel_l, 1 - share);
    reel(rt, d.reel_r, share);
    const float l = d.line.x, r = d.line.right(), base = d.line.y - (d.small ? 26 : 29) * u;
    const auto secs = [](int64_t ms) { return std::format(L"0:{:02}", ms / 1000); };
    const std::wstring when = secs(at()) + (d.small ? L"" : L" of " + secs(length() + 400));
    text(rt, note.empty() ? length() > kLength - 1500 ? std::wstring(L"Last 20 seconds") : std::format(L"Last {} seconds", (length() + 500) / 1000) : note, {l, base, r, base + 23 * u}, (d.small ? 14 : 16) * u, c.text, true);
    if (width_of(L"Last 20 seconds", (d.small ? 14 : 16) * u, true) + width_of(when, 13 * u, false) + 8 * u < d.line.w) text(rt, when, {l, base, r, base + 23 * u}, 13 * u, c.muted, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
    const bool grip = holding || hot == On::Line;
    D2D1_RECT_F bar = box(d.line);
    if (grip) bar.top -= 1.5f * u, bar.bottom += 1.5f * u;
    const float round = (bar.bottom - bar.top) / 2, x = l + d.line.w * share;
    rt->FillRoundedRectangle({bar, round, round}, brush(rt, c.well));
    rt->DrawRoundedRectangle({bar, round, round}, brush(rt, c.edge, 0.8f), std::max(1.f, 0.8f * u));
    if (x > l + 2 * round) {
      // The colours belong to the whole line: the part that's played shows more of them as it grows.
      rt->PushAxisAlignedClip({bar.left, bar.top, x, bar.bottom}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
      across_fill(rt, bar, round, c.from, c.to);
      rt->PopAxisAlignedClip();
    }
    const float knob = (grip ? 8.5f : 6.f) * u, ky = (bar.top + bar.bottom) / 2;
    rt->FillEllipse({{x, ky}, knob + 1.5f * u, knob + 1.5f * u}, brush(rt, c.night, 0.6f));
    rt->FillEllipse({{x, ky}, knob, knob}, brush(rt, c.text));
    if (!d.small) {
      // The keys, for games that keep the mouse to themselves. As many as there's room for, the one that hides it first.
      float kx = l;
      const float ky0 = d.line.bottom() + 9 * u;
      for (auto& [key, does] : {std::pair{set.key, L"hide"}, {set.key_back, L"back 5 s"}, {set.key_slow, L"slow"}, {set.key_save, L"save"}}) {
        if (key.empty()) continue;
        const std::wstring k = keys_text(key), t = does;
        const float kw = width_of(k, 12 * u, true) + 10 * u, tw = width_of(t, 12.5f * u, false) + 4 * u;
        if (kx + kw + 5 * u + tw > r + 2 * u) break;
        const D2D1_RECT_F cap{kx, ky0, kx + kw, ky0 + 18 * u};
        rt->FillRoundedRectangle({cap, 5 * u, 5 * u}, brush(rt, c.well));
        rt->DrawRoundedRectangle({cap, 5 * u, 5 * u}, brush(rt, c.edge), std::max(1.f, u));
        text(rt, k, cap, 12 * u, c.text, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        text(rt, t, {kx + kw + 5 * u, ky0, kx + kw + 5 * u + tw, ky0 + 18 * u}, 12.5f * u, c.muted);
        kx += kw + 5 * u + tw + 9 * u;
      }
    }
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (in_ < 1) rt->PopLayer();
  }

  static ComPtr<ID2D1Bitmap1> picture_from(ID2D1DeviceContext* rt, const fs::path& file) {
    ComPtr<ID2D1Bitmap1> b;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frm;
    ComPtr<IWICFormatConverter> conv;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) hr = wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
    if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &frm);
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr)) hr = conv->Initialize(frm.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = rt->CreateBitmapFromWicBitmap(conv.Get(), nullptr, b.ReleaseAndGetAddressOf());
    if (FAILED(hr)) log_warn("replay: {} can't be shown (0x{:08X})", narrow(file.wstring()), (unsigned)hr);
    return SUCCEEDED(hr) ? b : nullptr;
  }
  bool load_pieces(ID2D1DeviceContext* rt) {
    if (pieces_of == looks) return pieces != nullptr;
    pieces_of = looks;
    pieces = picture_from(rt, wear.folder / widen(wear.opening.picture.name));
    return pieces != nullptr;
  }
  void draw_sky(ID2D1DeviceContext* rt) {
    if (!load_pieces(rt)) return;
    const RECT r = sky_box();
    const float ox = d.at.x - (float)r.left, oy = d.at.y - (float)r.top, t = ready ? ready_for() : -1;
    // What comes from further away than there's room for fades in at the side, unless that's the edge of the screen.
    const float w_ = (float)(r.right - r.left), soft = std::min(0.2f, d.at.w * 0.3f / std::max(1.f, w_));
    const bool cut_l = (float)r.left > area.x + 1, cut_r = (float)r.right < area.right() - 1;
    const D2D1_GRADIENT_STOP side[4] = {{0, D2D1::ColorF(0, 0, 0, cut_l ? 0.f : 1.f)}, {soft, D2D1::ColorF(0, 0, 0, 1)}, {1 - soft, D2D1::ColorF(0, 0, 0, 1)}, {1, D2D1::ColorF(0, 0, 0, cut_r ? 0.f : 1.f)}};
    ComPtr<ID2D1GradientStopCollection> l;
    ComPtr<ID2D1LinearGradientBrush> fade;
    const bool soften = in_opening() && SUCCEEDED(rt->CreateGradientStopCollection(side, 4, &l)) && SUCCEEDED(rt->CreateLinearGradientBrush({{0, 0}, {w_, 0}}, l.Get(), &fade));
    if (soften) rt->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), 1, fade.Get()), nullptr);
    for (const auto& p : wear.opening.pieces) {
      const auto f = themes::flight_at(p, t);
      if (f.seen <= 0.004f) continue;
      // A shoal has to cover the deck; leaves are as large as they are, like the reels.
      const float w = f.wide * (wear.opening.across ? d.at.w : std::min(d.at.w, 560 * d.u)), h = w * p.h / p.w;
      rt->SetTransform(D2D1::Matrix3x2F::Rotation(f.turn) * D2D1::Matrix3x2F::Translation(ox + f.x * d.at.w, oy + f.y * d.at.h));
      rt->DrawBitmap(pieces.Get(), D2D1_RECT_F{-w / 2, -h / 2, w / 2, h / 2}, f.seen, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_RECT_F{p.x, p.y, p.x + p.w, p.y + p.h});
    }
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (soften) rt->PopLayer();
  }
  float opening_takes() const {
    float s = wear.opening.reveal_after + wear.opening.reveal_takes;
    for (auto& p : wear.opening.pieces) s = std::max(s, p.after + p.takes);
    return s + 0.05f;
  }
  bool in_opening() const { return wear.moves && (opened_for() < 0.2f || (ready && ready_for() < opening_takes())); }

  void paint() {
    if (pane.draw([this](ID2D1DeviceContext* rt) { draw(rt); }, 0)) return;
    if (card.lost()) lost();
  }
  void paint_sky() {
    if (flies() && sky.chain) sky.draw([this](ID2D1DeviceContext* rt) { draw_sky(rt); }, 0);
  }
  // ---- "Lobby Tapes is active": made in the same way as the deck, so where you see this you'll see the replay

  void tag_away() {
    if (!hi.asked_t) return;
    hi = {};
    ShowWindow(tag, SW_HIDE);
    tag_pane.let_go();
    if (!rec.ring) let_go_of_card();  // it was only here for this
  }
  void tag_step() {
    const float kIn = flies() ? 0.01f : 0.2f;  // a theme brings it in by itself
    constexpr float kStay = 4.5f, kOut = 0.5f;
    if (!hi.asked_t) return;
    const int64_t now = qpc_100ns();
    if (hi.game && !IsWindow(hi.game)) return tag_away();
    if (!hi.shown_t) {  // not before you're looking at the game
      if (!in_front(hi.game) || (hi.game && IsIconic(hi.game))) {
        if (now - hi.asked_t > 1'800'000'000) { log_info("overlay: the game never came to the front"); tag_away(); }
        return;
      }
      HMONITOR mon = nullptr;
      const Box on = place_of_game(hi.game, &mon);
      prepare(mon);
      const float u = std::clamp(on.h / 1080, 0.8f, 2.5f);
      const int w = (int)((kTagW + 2 * kTagSide) * u), h = (int)((kTagTop + kTagH + kTagUnder) * u);
      hi.u = u;
      if (!card.gpu || !tag_pane.fit(card, w, h)) { log_warn("overlay: it can't be shown"); return tag_away(); }
      hi.shown_t = now;
      draw_tag(0, 0);
      SetWindowPos(tag, HWND_TOPMOST, (int)(on.x + (on.w - (float)w) / 2), (int)on.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
      log_info("overlay: \"Lobby Tapes is active\" is over the game, dressed as {}", wear.folder.empty() ? "no theme" : narrow(wear.folder.filename().wstring()));
      return;
    }
    const float t = (float)(now - hi.shown_t) / 1e7f;
    if (t > kIn + kStay + kOut) return tag_away();
    const float a = t < kIn ? t / kIn : t < kIn + kStay ? 1 : 1 - (t - kIn - kStay) / kOut;
    if (a < 1 || !hi.still || wear.moves) draw_tag(a, t);
    hi.still = a >= 1;
  }
  // Each theme its own: its Library behind the words, drifting by, and what flies across the deck flies across this too.
  // Without a theme (or animations) it keeps still.
  void draw_tag(float a, float t) {
    const bool ok = tag_pane.draw([&](ID2D1DeviceContext* rt) {
      const auto& c = wear.c;
      const float u = hi.u, W = kTagW * u, H = kTagH * u, x = kTagSide * u, y = kTagTop * u;
      if (!std::exchange(hi.looked, true)) {
        std::error_code ec;
        if (const fs::path file = wear.folder / L"library.jpg"; !wear.folder.empty() && fs::exists(file, ec)) hi.back = picture_from(rt, file);
      }
      const auto whole = [&](float seen, ID2D1Brush* fade = nullptr) { return D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), seen, fade); };
      rt->PushLayer(whole(a), nullptr);
      const auto& o = wear.opening;
      // Behind the shoal when that brings it, wherever it is.
      const float shown = flies() && o.across && !o.pieces.empty() ? (t >= o.pieces[0].after + o.pieces[0].takes ? 1.f : std::clamp(themes::flight_at(o.pieces[0], t).x, 0.f, 1.f))
                          : flies() ? ease((t - o.reveal_after) / std::max(0.05f, o.reveal_takes)) : 1;
      if (shown > 0) {
        const bool across = flies() && o.across;
        if (across) rt->PushAxisAlignedClip({0, 0, x + (W + 2) * shown, y + H + 2}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        else if (shown < 1) rt->PushLayer(whole(shown), nullptr), rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -14 * u * (1 - shown)));
        const D2D1_RECT_F shell{x, y, x + W, y + H};
        const D2D1_ROUNDED_RECT round{shell, 15 * u, 15 * u};
        across_fill(rt, shell, 15 * u, c.panel2, c.night, true);
        ComPtr<ID2D1BitmapBrush> place;
        if (hi.back && SUCCEEDED(rt->CreateBitmapBrush(hi.back.Get(), &place))) {
          const auto px = hi.back->GetPixelSize();
          const float k = W * 1.12f / (float)px.width;  // a little wider than the note: it drifts
          const float drift = W * 0.12f * (wear.moves ? std::clamp(t / 5.5f, 0.f, 1.f) : 0.5f);
          place->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(x - drift, y + H / 2 - (float)px.height * 0.62f * k));
          rt->FillRoundedRectangle(round, place.Get());
          const D2D1_GRADIENT_STOP s[3] = {{0, rgb(c.night, 0.82f)}, {0.6f, rgb(c.night, 0.66f)}, {1, rgb(c.night, 0.12f)}};
          ComPtr<ID2D1GradientStopCollection> l;
          ComPtr<ID2D1LinearGradientBrush> g;  // so that the words can be read
          if (SUCCEEDED(rt->CreateGradientStopCollection(s, 3, &l)) && SUCCEEDED(rt->CreateLinearGradientBrush({{x, 0}, {x + W, 0}}, l.Get(), &g))) rt->FillRoundedRectangle(round, g.Get());
        }
        rt->DrawRoundedRectangle(round, brush(rt, c.accent, 0.9f), std::max(1.f, 1.4f * u));
        draw_mark(rt, {x + 14 * u, y + 8 * u, x + 62 * u, y + 56 * u}, 1, wear.moves ? t * 90 : 0);
        text(rt, hi.title, {x + 76 * u, y + 10 * u, x + W - 12 * u, y + 34 * u}, 16 * u, c.text, true);
        text(rt, hi.text, {x + 76 * u, y + 33 * u, x + W - 12 * u, y + 54 * u}, 12.5f * u, hi.back ? c.text : c.muted);
        if (across) rt->PopAxisAlignedClip();
        else if (shown < 1) rt->SetTransform(D2D1::Matrix3x2F::Identity()), rt->PopLayer();
      }
      if (flies() && load_pieces(rt)) {
        // What flies by fades out towards the sides, so that nothing ends in a straight line.
        const float mid = y + H / 2, room = (float)tag_pane.h - mid;
        const D2D1_GRADIENT_STOP s[3] = {{0, D2D1::ColorF(0, 0, 0, 1)}, {0.55f, D2D1::ColorF(0, 0, 0, 1)}, {1, D2D1::ColorF(0, 0, 0, 0)}};
        ComPtr<ID2D1GradientStopCollection> l;
        ComPtr<ID2D1RadialGradientBrush> g;
        const bool soft = SUCCEEDED(rt->CreateGradientStopCollection(s, 3, &l)) && SUCCEEDED(rt->CreateRadialGradientBrush({{x + W / 2, mid}, {0, 0}, (float)tag_pane.w / 2, room}, l.Get(), &g));
        for (const bool stay : {false, true}) {
          if (soft && !stay) rt->PushLayer(whole(1, g.Get()), nullptr);
          for (const auto& p : o.pieces) {
            const auto f = p.stays == stay ? themes::flight_at(p, t) : themes::Flight{.seen = 0};
            if (f.seen <= 0.004f) continue;
            const float w = f.wide * W * (stay ? 0.8f : 1.f), h = w * p.h / p.w;
            const float py = stay ? f.y : 0.5f + (f.y - 0.5f) * 1.7f;  // the note is much lower than the deck
            rt->SetTransform(D2D1::Matrix3x2F::Rotation(f.turn) * D2D1::Matrix3x2F::Translation(x + f.x * W, y + py * H));
            rt->DrawBitmap(pieces.Get(), D2D1_RECT_F{-w / 2, -h / 2, w / 2, h / 2}, f.seen, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_RECT_F{p.x, p.y, p.x + p.w, p.y + p.h});
          }
          rt->SetTransform(D2D1::Matrix3x2F::Identity());
          if (soft && !stay) rt->PopLayer();
        }
      }
      rt->PopLayer();
    }, 0);
    if (!ok && card.lost()) let_go_of_card();
  }
  void lost() {  // the graphics card was reset: away with it, the next time it's a new one
    log_warn("replay: the graphics card went away");
    hide();
    let_go_of_card();
  }

  // One round while it's open. False: nothing moves, there's no hurry.
  bool step() {
    const int64_t now = qpc_100ns();
    if (now - checked_t > 3'000'000) {  // you went to another window, or the game did
      checked_t = now;
      if (rec.game && (!IsWindow(rec.game) || IsIconic(rec.game) || !in_front())) {
        wchar_t name[64] = L"";
        GetClassNameW(GetForegroundWindow(), name, 64);
        log_info("replay: hidden, the game isn't in front any more ({} is)", narrow(name));
        hide();
        return false;
      }
    }
    if (!film || film->failed()) { log_warn("replay: hidden, there are no pictures"); hide(); tell({.what = ReplayNews::CantShow}); return false; }
    if (runs() && at() >= length()) jump(0);  // round and round until you've seen enough
    int64_t which = -1;
    const auto f = film->at(take->from_ms + at(), &which);
    if (f && which != drew_ms) {
      if (!pic.put(card, f.get(), std::max(8, (int)d.video.w), std::max(8, (int)d.video.h))) {
        if (card.lost()) lost();
        else { log_warn("replay: its pictures can't be drawn"); hide(); tell({.what = ReplayNews::CantShow}); }
        return false;
      }
      drew_ms = which;
      dirty = true;
      if (!ready) {
        ready = true;
        ready_t = base_t = now;
        if (pcm) hear();
        else clock_at(0);
      }
      std::lock_guard lk(st_mu);
      st.shown_ms = which;
      st.on_card = film->on_card();
    }
    if (!note.empty() && now - note_t > 18'000'000) note.clear(), dirty = true;
    if (runs() && wear.moves) {
      wheel += (float)(now - wheel_t) / 1e7f * (slow ? 70 : 150);
      dirty = true;
    }
    wheel_t = now;
    const bool opening = in_opening();
    if (!dirty && !opening && !runs()) { remember(); return !film->there(); }
    dirty = false;
    if (opening || (flies() && moving)) paint_sky();
    else if (std::exchange(was_opening, opening)) paint_sky();  // the last of it: what stays
    was_opening = opening;
    if (!pane.draw([this](ID2D1DeviceContext* rt) { draw(rt); }, wait)) {
      if (card.lost()) { lost(); return false; }
      Sleep(8);
    }
    remember();
    return true;
  }
  bool was_opening = false;

  // ---- the window

  void post(std::function<void()> f) {
    auto* p = new std::function<void()>(std::move(f));
    if (!hwnd || !PostMessageW(hwnd, WM_DO, 0, reinterpret_cast<LPARAM>(p))) delete p;
  }
  static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST && (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT)) return HTTRANSPARENT;
    if (m == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self || h != self->hwnd) return DefWindowProcW(h, m, w, l);
    return guarded("the replay's window", [&] { return self->handle(m, w, l); }, LRESULT{0});
  }
  LRESULT handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
      case WM_DO: {
        auto* f = reinterpret_cast<std::function<void()>*>(l);
        if (w) { (*f)(); return 0; }
        std::unique_ptr<std::function<void()>> own(f);
        (*own)();
        return 0;
      }
      case WM_HOTKEY:
        pressed((int)w, Told);
        return 0;
      case WM_SEEN_KEY:
        pressed((int)w, Seen);
        return 0;
      case WM_LET_GO:
        if (open || (int)w != turn) return 0;
        film.reset();
        sound.close();
        pcm.reset();
        take.reset();
        return 0;
      case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
      case WM_ERASEBKGND: return 1;
      case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, moving && moved ? IDC_SIZEALL : hot == On::Shell || hot == On::None ? IDC_ARROW : IDC_HAND));
        return TRUE;
      case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        if (open) mouse_down(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
      case WM_MOUSEMOVE:
        if (open) mouse_move(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
      case WM_MOUSELEAVE: in = false, hot = On::None, dirty = true; return 0;
      case WM_LBUTTONUP: {
        const int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        if (down == On::None) return 0;
        const On was = down;
        letting_go = true;
        ReleaseCapture();
        letting_go = false;
        down = was;
        if (open) mouse_up(x, y, true);
        return 0;
      }
      case WM_CAPTURECHANGED:
        if (!letting_go && open && down != On::None) mouse_up(0, 0, false);  // the game took the mouse
        return 0;
      case WM_DISPLAYCHANGE:
        if (open) hide();  // another resolution: it's laid out again the next time
        return 0;
      case WM_CLOSE: return 0;  // only hide() does that
    }
    return DefWindowProcW(hwnd, m, w, l);
  }
  bool letting_go = false;

  void run() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static const bool reg = [this] {
      WNDCLASSW wc{};
      wc.style = CS_DBLCLKS;
      wc.lpfnWndProc = proc;
      wc.hInstance = inst;
      wc.lpszClassName = L"LobbyTapesReplay";
      return RegisterClassW(&wc) != 0;
    }();
    (void)reg;
    constexpr DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    hwnd = CreateWindowExW(ex, L"LobbyTapesReplay", L"Lobby Tapes replay", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, inst, this);
    over = CreateWindowExW(ex | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"LobbyTapesReplay", L"", WS_POPUP, 0, 0, 8, 8, hwnd, nullptr, inst, this);
    SetLayeredWindowAttributes(over, 0, 255, LWA_ALPHA);
    tag = CreateWindowExW(ex | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"LobbyTapesReplay", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, inst, this);
    SetLayeredWindowAttributes(tag, 0, 255, LWA_ALPHA);
    pane.hwnd = hwnd, sky.hwnd = over, tag_pane.hwnd = tag;
    remember();
    watcher = std::thread([this] { guarded("the replay's keys", [this] { watch_keys(); }); watch_up = true; });
    while (!watch_up) Sleep(1);
    up = true;
    MSG m;
    for (bool go = true; go;) {
      bool busy = false;
      while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) { go = false; break; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
      }
      if (!go) break;
      guarded("the note over the game", [&] { tag_step(); });
      if (open) busy = guarded("the replay", [&] { return step(); }, false);
      if (!busy) MsgWaitForMultipleObjectsEx(0, nullptr, hi.asked_t ? 15 : open ? 30 : INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    hide();
    tag_away();
    drop_keys(true);
    if (watch_win) PostMessageW(watch_win, WM_QUIT, 0, 0);
    if (watcher.joinable()) watcher.join();
    film.reset();
    sound.close();
    let_go_of_card();
    DestroyWindow(tag);
    DestroyWindow(over);
    DestroyWindow(hwnd);
    hwnd = over = tag = nullptr;
    CoUninitialize();
  }
};

ReplayDeck::ReplayDeck() = default;
ReplayDeck::~ReplayDeck() { stop(); }

void ReplayDeck::start(HINSTANCE inst, HWND notify, UINT msg) {
  if (p_) return;
  p_ = std::make_unique<Impl>();
  p_->inst = inst, p_->notify = notify, p_->msg = msg;
  p_->th = std::thread([p = p_.get()] { guarded("the replay's thread", [p] { p->run(); }); p->up = true; });
  while (!p_->up) Sleep(1);
}

void ReplayDeck::stop() {
  if (!p_) return;
  if (p_->hwnd) p_->post([] { PostQuitMessage(0); });
  if (p_->th.joinable()) p_->th.join();
  p_->notify = nullptr;
  // What still saves a clip knows this one: it stays until the app ends.
  [[maybe_unused]] auto* rest = p_.release();
}

void ReplayDeck::setup(const Setup& s) {
  if (p_) p_->post([p = p_.get(), s] {
    if (s == p->set) return;
    const bool keys = s.key != p->set.key;
    const bool place = s.size != p->set.size || s.x != p->set.x || s.y != p->set.y;
    p->set = s;
    if (keys && p->rec.ring) {
      p->drop_keys(true);
      p->take_key(HK_SHOW, s.key);
    }
    if (p->open && place) p->lay();
  });
}

void ReplayDeck::look(const Look& l) {
  if (p_) p_->post([p = p_.get(), l] {
    p->wear = l;
    ++p->looks;
    p->dirty = true;
  });
}

void ReplayDeck::recording(std::shared_ptr<ReplayRing> ring, HWND game, const std::string& id, const std::wstring& name, const fs::path& clips) {
  if (p_) p_->post([p = p_.get(), ring = std::move(ring), game, id, name, clips] {
    p->rec = {ring, game, id, name, clips};
    p->said_whole_screen = false;
    p->drop_keys(true);
    p->take_key(HK_SHOW, p->set.key);
    HMONITOR mon = nullptr;
    p->area = Impl::place_of_game(game, &mon);
    p->prepare(mon);
    log_info("replay: ready for {}, key {}{}", narrow(name), p->set.key, p->taken.empty() ? " (not ours)" : "");
  });
}

void ReplayDeck::recording_over() {
  if (p_) p_->post([p = p_.get()] {
    p->hide();
    p->tag_away();
    p->drop_keys(true);
    p->rec = {};
    p->film.reset();
    p->sound.close();
    p->let_go_of_card();  // nothing of it stays behind on the graphics card
  });
}

void ReplayDeck::hello(HWND game, const std::wstring& title, const std::wstring& text) {
  if (p_) p_->post([p = p_.get(), game, title, text] {
    p->tag_away();
    p->hi = {.game = game, .title = title, .text = text, .asked_t = qpc_100ns()};
  });
}

void ReplayDeck::toggle() { if (p_) p_->post([p = p_.get()] { p->toggle_now(); }); }

ReplayDeck::State ReplayDeck::state() const {
  if (!p_) return {};
  std::lock_guard lk(p_->st_mu);
  return p_->st;
}

void ReplayDeck::run_on(const std::function<void()>& f) {
  if (p_ && p_->hwnd) SendMessageW(p_->hwnd, WM_DO, 1, reinterpret_cast<LPARAM>(&f));
}

}  // namespace gl::ui
