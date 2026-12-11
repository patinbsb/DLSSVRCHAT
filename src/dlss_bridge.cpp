// MSVC-built DLSS stage for the vrupscale fork (vrupscale_dlss/, built with MinGW). The NGX import
// library is MSVC-only, so NGX lives here behind a small C ABI (dlss_bridge.h, shared with the hook
// layer). Everything that touches the compositor's device runs on its render thread, inside
// vrupscale's hooks, on the immediate context.
//
// Hosting rules (fork plan, Phase 1 and 2 findings in docs/vrupscale-dlss-fork-plan.md):
// - Never change the device's multithread protection. Toggling it switches the context to other
//   method bodies, and vrupscale cannot re-hook them from inside its own hooks.
// - Never call SwapDeviceContextState: in this host it removes the device a few frames later.
//   Instead the compute stage and the pixel-shader views are saved and restored (SavedState); NGX
//   evaluation is compute work. VB_CHECKSTATE=1 compares the whole graphics state around every
//   evaluation (self-test).
// - Never initialize NGX on another thread with the compositor's device: that removes the device.
//   Initialization runs on the render thread (about 1 s, once per process). Warming NGX up first
//   on a private device of the same adapter, on a worker thread, did not shorten it.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <atomic>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <memory>
#include <functional>
#include <thread>
#include <vector>
#include <stdexcept>
#include "nvsdk_ngx.h"
#include "nvsdk_ngx_params.h"
#include "nvsdk_ngx_helpers_d3d.h"
#include "dlss_bridge.h"
#include "dlss_prepare.h"
#include "dlss_store.h"
#include "dlss_choose.h"

using Microsoft::WRL::ComPtr;

thread_local bool g_d2StateSaved = false;
static thread_local bool g_ngxStateSaved = false;

namespace {
struct Params {
    UINT srcRect[4], outRect[4], slices[4];
    float flowInfo[4];
    float pose[3][4];   // homography rows; pose[0][3] = 1: use it, 2: the one the choose pass picked
    float extra[4];     // sharpen
    float motion4[4];   // motion 4: translation (input px, homogeneous), near plane
    UINT depthInfo[4];  // motion 4: depth step, depth width, height, depth present
    UINT residualInfo[4];   // v11 motion 4: residual block size (0 none), blocks across, down
    float detect[4];    // goal 2026-11-20 motion 4: motionBias strength (0 off), threshold, ramp, movingSharpen
    float fovea[4];     // 2026-11-30 foveate: DLSS's output rectangle x, y, w, h (w 0: off, DLSS everywhere)
    float foveaInfo[4]; // margin and band (output px), the input's jitter to subtract (input px)
    float foveaMore[4]; // x the outer filter (0 Catmull-Rom, 1 FSR 1 EASU)
    UINT uiRect[4];     // 2026-12-01 overlay 2: the UI mask's rectangle (x, y, flipped, eye height); prepare
    UINT nvofInfo[4];   // x: nvofGridW (0 off), y: nvofGridH, z: bit0 costBound, bit1 mirrorReproj, w: 0
};
static_assert(sizeof(Params) == 272, "cbuffer layout must match dlss_bridge.hlsl");

struct PickParams {     // motion 2's candidates (dlss_bridge.hlsl Pick)
    float rot[24][4];
    float proj[4];
    UINT info[4];       // first frame, known mask, time match's frame, model slice
    float geo[4];       // input w, h, max error, force
};
static_assert(sizeof(PickParams) == 432, "cbuffer layout must match dlss_bridge.hlsl");
constexpr UINT kPickStatsWords = 13;

struct Timing {   // one sampled evaluation: prepare, NGX, store
    ComPtr<ID3D11Query> disjoint, t[4];
    bool busy = false;
};

struct Slot {
    UINT inW = 0, inH = 0, outW = 0, outH = 0, preset = 0, motionMode = 0;
    float depthValue = -1;
    NVSDK_NGX_PerfQuality_Value quality = NVSDK_NGX_PerfQuality_Value_MaxQuality;
    NVSDK_NGX_Handle* feature = nullptr;
    ComPtr<ID3D11Texture2D> colour, motion, bias, depth, output;
    ComPtr<ID3D11UnorderedAccessView> colourUAV, motionUAV, biasUAV, depthUAV;
    ComPtr<ID3D11ShaderResourceView> outputSRV;
    // 2026-11-30 foveate: the share it was made with, DLSS's input and output rectangles, store's Fovea constants (the jitter
    // of the input in colour, kept for a hold) and the colour input's view for the upscale outside the rectangle
    float foveate = 0;
    UINT fin[4]{}, fout[4]{};
    float foveaCb[12]{};
    ComPtr<ID3D11ShaderResourceView> colourSRV;
    // Goal 2026-11-20 (motionBias): the previous DLSS colour input, copied before prepare overwrites it, so prepare can
    // compare the new eye with the previous one reprojected by the camera's motion (dlss_bridge.hlsl Detect).
    ComPtr<ID3D11Texture2D> prevColour, prevDepth;
    ComPtr<ID3D11ShaderResourceView> prevColourSRV, prevDepthSRV, biasSRV;   // (biasSRV: movingSharpen's store pass reads prepare's mask)
    ComPtr<ID3D11Buffer> poseState;   // the choose pass's per-history state (128 B, raw)
    ComPtr<ID3D11UnorderedAccessView> poseStateUAV;
    LARGE_INTEGER lastQpc{};
    bool fresh = true;
    bool autoExposure = true, floatOutput = false;
};

struct Host {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext1> context;
    ComPtr<ID3D11ComputeShader> prepare, store, choose;
    ComPtr<ID3D11Buffer> constants, pickConstants;
    ComPtr<ID3D11Buffer> pickStats, pickStaging;   // the choose pass's counters (raw, cumulative) and their readback
    ComPtr<ID3D11UnorderedAccessView> pickStatsUAV;
    bool pickCopied = false, chooseUsed = false;
    UINT pickLast[kPickStatsWords]{};
    ComPtr<ID3D11SamplerState> sampler;
    std::atomic<int> state{0};   // 0 started (the render thread initializes next), 1 ready, -1 failed
    std::wstring runtimes, cache;
    std::string error;
    NVSDK_NGX_Parameter* parameters = nullptr;
    std::map<uint64_t, Slot> slots;
    Timing timing[4];
    LARGE_INTEGER lastTimed{};
    VbStats stats{};
    std::mutex statsLock;
};

std::mutex g_lock;
std::map<ID3D11Device*, Host*> g_hosts;   // never freed: the compositor's device lives as long as the process
LARGE_INTEGER g_qpf{};
bool g_checkState = false;

void copyMessage(char* out, int size, const char* text) { if (out && size > 0) snprintf(out, size_t(size), "%s", text); }

ComPtr<ID3D11Texture2D> texture(ID3D11Device* d, UINT w, UINT h, DXGI_FORMAT f, UINT bind, const void* init = nullptr, UINT pitch = 0)
{
    D3D11_TEXTURE2D_DESC t{};
    t.Width = w; t.Height = h; t.MipLevels = t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1; t.BindFlags = bind;
    D3D11_SUBRESOURCE_DATA s{init, pitch, 0};
    ComPtr<ID3D11Texture2D> r;
    if (FAILED(d->CreateTexture2D(&t, init ? &s : nullptr, &r))) throw std::runtime_error("DLSS texture allocation failed");
    return r;
}

// A raw UAV buffer of the given size, zeroed.
void rawBuffer(ID3D11Device* d, UINT bytes, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11UnorderedAccessView>& uav)
{
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = bytes; b.Usage = D3D11_USAGE_DEFAULT; b.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    b.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    std::vector<uint8_t> zero(bytes);
    D3D11_SUBRESOURCE_DATA s{zero.data(), 0, 0};
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS; u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = bytes / 4; u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (FAILED(d->CreateBuffer(&b, &s, &buf)) || FAILED(d->CreateUnorderedAccessView(buf.Get(), &u, &uav)))
        throw std::runtime_error("DLSS buffer allocation failed");
}

void ngx(NVSDK_NGX_Result r, const char* what)
{
    if (NVSDK_NGX_FAILED(r)) {
        char m[160]; snprintf(m, sizeof(m), "%s failed (NGX 0x%08x)", what, unsigned(r));
        throw std::runtime_error(m);
    }
}

// Quality mode by ratio; DLSS accepts any input size, the mode only selects the network's tuning.
NVSDK_NGX_PerfQuality_Value qualityFor(UINT inW, UINT outW)
{
    const double r = double(outW) / double(inW);
    if (r <= 1.01) return NVSDK_NGX_PerfQuality_Value_DLAA;
    if (r <= 1.55) return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    if (r <= 1.75) return NVSDK_NGX_PerfQuality_Value_Balanced;
    if (r <= 2.05) return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}

// The compositor's compute stage and pixel-shader views, put back as they were. Binding the proxy
// as a UAV makes the runtime unbind it from the pixel shader, where the compositor's draw is about
// to read it.
class SavedState {
    ID3D11DeviceContext1* c;
    bool active = false, prevSaved = false;
    ComPtr<ID3D11ComputeShader> cs;
    ID3D11ShaderResourceView* srv[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
    ID3D11UnorderedAccessView* uav[D3D11_1_UAV_SLOT_COUNT]{};
    ID3D11Buffer* cb[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{};
    UINT cbFirst[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{}, cbNum[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{};
    ID3D11SamplerState* smp[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};
    ID3D11ShaderResourceView* ps[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
    template <class T, size_t N> static void drop(T* (&a)[N]) { for (auto*& p : a) if (p) { p->Release(); p = nullptr; } }
public:
    SavedState(const SavedState&) = delete;
    SavedState& operator=(const SavedState&) = delete;
    explicit SavedState(ID3D11DeviceContext1* ctx) : c(ctx) {
        if (g_ngxStateSaved && !g_checkState) return;
        prevSaved = g_ngxStateSaved;
        g_ngxStateSaved = true;
        active = true;
        c->CSGetShader(&cs, nullptr, nullptr);
        c->CSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, srv);
        c->CSGetUnorderedAccessViews(0, D3D11_1_UAV_SLOT_COUNT, uav);
        c->CSGetConstantBuffers1(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, cb, cbFirst, cbNum);
        c->CSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, smp);
        c->PSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, ps);
    }
    ~SavedState() {
        if (!active) return;
        ID3D11UnorderedAccessView* none[D3D11_1_UAV_SLOT_COUNT]{};
        c->CSSetUnorderedAccessViews(0, D3D11_1_UAV_SLOT_COUNT, none, nullptr);   // ours off first: no conflicts
        c->CSSetShader(cs.Get(), nullptr, 0);
        c->CSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, srv);
        UINT keep[D3D11_1_UAV_SLOT_COUNT];
        for (auto& k : keep) k = UINT(-1);
        c->CSSetUnorderedAccessViews(0, D3D11_1_UAV_SLOT_COUNT, uav, keep);
        c->CSSetConstantBuffers1(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, cb, cbFirst, cbNum);
        c->CSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, smp);
        c->PSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, ps);
        drop(srv); drop(uav); drop(cb); drop(smp); drop(ps);
        g_ngxStateSaved = prevSaved;
    }
};

// Self-test only (VB_CHECKSTATE=1): the bindings of every stage, to show that the compositor's
// state comes back exactly. Compared by address; the references are released at once.
struct GraphicsSnapshot {
    std::vector<void*> v;
    template <class T> void add(T* p) { v.push_back(p); if (p) p->Release(); }
    template <class T, size_t N> void addAll(T* (&a)[N]) { for (auto* p : a) add(p); }
    explicit GraphicsSnapshot(ID3D11DeviceContext1* c) {
        constexpr UINT S = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, B = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,
                       M = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
        ID3D11ShaderResourceView* srv[S]; ID3D11Buffer* cb[B]; ID3D11SamplerState* smp[M];
        { ID3D11VertexShader* x = nullptr; c->VSGetShader(&x, nullptr, nullptr); add(x); }
        c->VSGetShaderResources(0, S, srv); addAll(srv); c->VSGetConstantBuffers(0, B, cb); addAll(cb); c->VSGetSamplers(0, M, smp); addAll(smp);
        { ID3D11PixelShader* x = nullptr; c->PSGetShader(&x, nullptr, nullptr); add(x); }
        c->PSGetShaderResources(0, S, srv); addAll(srv); c->PSGetConstantBuffers(0, B, cb); addAll(cb); c->PSGetSamplers(0, M, smp); addAll(smp);
        { ID3D11GeometryShader* x = nullptr; c->GSGetShader(&x, nullptr, nullptr); add(x); }
        { ID3D11HullShader* x = nullptr; c->HSGetShader(&x, nullptr, nullptr); add(x); }
        { ID3D11DomainShader* x = nullptr; c->DSGetShader(&x, nullptr, nullptr); add(x); }
        { ID3D11ComputeShader* x = nullptr; c->CSGetShader(&x, nullptr, nullptr); add(x); }
        c->CSGetShaderResources(0, S, srv); addAll(srv); c->CSGetConstantBuffers(0, B, cb); addAll(cb); c->CSGetSamplers(0, M, smp); addAll(smp);
        { ID3D11UnorderedAccessView* u[D3D11_1_UAV_SLOT_COUNT]; c->CSGetUnorderedAccessViews(0, D3D11_1_UAV_SLOT_COUNT, u); addAll(u); }
        { ID3D11InputLayout* x = nullptr; c->IAGetInputLayout(&x); add(x); }
        { D3D11_PRIMITIVE_TOPOLOGY t; c->IAGetPrimitiveTopology(&t); v.push_back(reinterpret_cast<void*>(size_t(t))); }
        { ID3D11Buffer* b[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT]; UINT st[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT], of[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
          c->IAGetVertexBuffers(0, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, b, st, of); addAll(b); }
        { ID3D11Buffer* b = nullptr; DXGI_FORMAT f; UINT o; c->IAGetIndexBuffer(&b, &f, &o); add(b); }
        { ID3D11RasterizerState* x = nullptr; c->RSGetState(&x); add(x); }
        { UINT n = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE; D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
          c->RSGetViewports(&n, vp); v.push_back(reinterpret_cast<void*>(size_t(n)));
          for (UINT i = 0; i < n; ++i) v.push_back(reinterpret_cast<void*>(size_t(vp[i].TopLeftX * 4 + vp[i].Width * 65536))); }
        { ID3D11RenderTargetView* r[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]; ID3D11DepthStencilView* d = nullptr;
          c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, r, &d); addAll(r); add(d); }
        { ID3D11BlendState* x = nullptr; float f[4]; UINT m; c->OMGetBlendState(&x, f, &m); add(x); }
        { ID3D11DepthStencilState* x = nullptr; UINT r; c->OMGetDepthStencilState(&x, &r); add(x); }
    }
    int differences(const GraphicsSnapshot& o) const {
        int n = 0;
        for (size_t i = 0; i < v.size() && i < o.v.size(); ++i) n += v[i] != o.v[i];
        return n;
    }
};


void releaseSlot(Slot& s) { if (s.feature) NVSDK_NGX_D3D11_ReleaseFeature(s.feature); s.feature = nullptr; }

// 2026-11-30 foveate: a centred rectangle of share f of the input (even size), and where it lands in the output.
void foveaRects(UINT inW, UINT inH, UINT outW, UINT outH, float f, UINT in[4], UINT out[4])
{
    // (the origin and the far edge are nudged, within 8 input px, to where they land closest to whole output pixels, so DLSS
    //  and the upscale register in the band; exact at 2x, about 0.5 px off at 1.5x otherwise)
    auto snap = [](UINT inN, UINT outN, double share, UINT& o, UINT& n) {
        const UINT n0 = std::min(inN, std::max(64u, UINT(std::lround(inN * share / 2.0)) * 2)), o0 = (inN - n0) / 2;
        auto off = [&](UINT v) { const double x = double(v) * outN / inN; return std::abs(x - std::round(x)); };
        double best = 9; o = o0; n = n0;
        for (int a = -8; a <= 8; ++a) for (int b = -8; b <= 8; ++b) {
            const int oo = int(o0) + a, end = int(o0 + n0) + b;
            if (oo < 0 || end > int(inN) || end - oo < 64 || (end - oo) % 2) continue;
            if (std::lround(double(end - oo) * outN / inN) % 2) continue;   // (an odd output size broke DLSS's picture at 1.5x, 60%: centre -6 dB)
            const double e = off(UINT(oo)) + off(UINT(end)) + 1e-4 * (std::abs(a) + std::abs(b));
            if (e < best) { best = e; o = UINT(oo); n = UINT(end - oo); }
        }
    };
    UINT w = 0, hh = 0;
    snap(inW, outW, f, in[0], w); snap(inH, outH, f, in[1], hh); in[2] = w; in[3] = hh;
    out[0] = UINT(std::lround(double(in[0]) * outW / inW)); out[1] = UINT(std::lround(double(in[1]) * outH / inH));
    out[2] = std::min(outW - out[0], UINT(std::lround(double(w) * outW / inW))); out[3] = std::min(outH - out[1], UINT(std::lround(double(hh) * outH / inH)));
}

void makeSlot(Host& h, Slot& s, const VbDlssDesc& d, NVSDK_NGX_PerfQuality_Value quality,
              bool autoExposure, bool floatOutput, float foveate)
{
    releaseSlot(s);
    s = Slot{};
    ID3D11Device* dev = h.device.Get();
    const UINT uav = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    s.inW = d.srcW; s.inH = d.srcH; s.outW = d.outW; s.outH = d.outH;
    s.colour = texture(dev, s.inW, s.inH, DXGI_FORMAT_R8G8B8A8_UNORM, uav);
    s.motion = texture(dev, s.inW, s.inH, DXGI_FORMAT_R16G16_FLOAT, uav);
    s.bias = texture(dev, s.inW, s.inH, DXGI_FORMAT_R8_UNORM, uav);
    std::vector<float> depth(size_t(s.inW) * s.inH, d.depth);
    // motion 4 writes device depth per pixel (inverted: 0 is far); other modes keep the constant.
    if (d.motion == 4) std::fill(depth.begin(), depth.end(), 0.f);
    s.depth = texture(dev, s.inW, s.inH, DXGI_FORMAT_R32_FLOAT, uav, depth.data(), s.inW * 4);
    s.output = texture(dev, s.outW, s.outH, floatOutput?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM, uav);
    if (FAILED(dev->CreateUnorderedAccessView(s.colour.Get(), nullptr, &s.colourUAV)) ||
        FAILED(dev->CreateUnorderedAccessView(s.motion.Get(), nullptr, &s.motionUAV)) ||
        FAILED(dev->CreateUnorderedAccessView(s.bias.Get(), nullptr, &s.biasUAV)) ||
        FAILED(dev->CreateUnorderedAccessView(s.depth.Get(), nullptr, &s.depthUAV)) ||
        FAILED(dev->CreateShaderResourceView(s.output.Get(), nullptr, &s.outputSRV)) ||
        FAILED(dev->CreateShaderResourceView(s.colour.Get(), nullptr, &s.colourSRV)))
        throw std::runtime_error("DLSS view creation failed");
    s.foveate = foveate;
    if (foveate > 0) foveaRects(s.inW, s.inH, s.outW, s.outH, foveate, s.fin, s.fout);
    else { s.fin[2] = s.inW; s.fin[3] = s.inH; s.fout[2] = s.outW; s.fout[3] = s.outH; }
    if (d.motion == 4) {
        s.prevColour = texture(dev, s.inW, s.inH, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE);
        s.prevDepth = texture(dev, s.inW, s.inH, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(dev->CreateShaderResourceView(s.prevColour.Get(), nullptr, &s.prevColourSRV)) ||
            FAILED(dev->CreateShaderResourceView(s.prevDepth.Get(), nullptr, &s.prevDepthSRV)) ||
            FAILED(dev->CreateShaderResourceView(s.bias.Get(), nullptr, &s.biasSRV)))
            throw std::runtime_error("DLSS view creation failed");
    }
    rawBuffer(dev, 128, s.poseState, s.poseStateUAV);
    const float black[4] = {0, 0, 0, 1};
    h.context->ClearUnorderedAccessViewFloat(s.colourUAV.Get(), black);
    s.quality = quality;
    s.autoExposure = autoExposure;
    s.floatOutput = floatOutput;
    s.preset = d.preset;
    s.depthValue = d.depth;
    s.motionMode = d.motion;
    for (const char* mode : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
                             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
                             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance})
        h.parameters->Set(mode, d.preset);
    NVSDK_NGX_DLSS_Create_Params create{};
    create.Feature.InWidth = s.fin[2]; create.Feature.InHeight = s.fin[3];   // (foveate: the rectangle's size)
    create.Feature.InTargetWidth = s.fout[2]; create.Feature.InTargetHeight = s.fout[3];
    create.InEnableOutputSubrects = foveate > 0;
    create.Feature.InPerfQualityValue = s.quality;
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
        (autoExposure ? NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0) |
        (d.motion == 4 ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
    ngx(NGX_D3D11_CREATE_DLSS_EXT(h.context.Get(), &s.feature, h.parameters, &create), "DLSS feature creation");
}

void pollTiming(Host& h)
{
    for (auto& t : h.timing) {
        if (!t.busy) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (h.context->GetData(t.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        UINT64 ts[4]{};
        bool ok = true;
        for (int i = 0; i < 4; ++i) ok = ok && h.context->GetData(t.t[i].Get(), &ts[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (!ok) continue;
        t.busy = false;
        if (dj.Disjoint || !dj.Frequency) continue;
        const double k = 1000.0 / double(dj.Frequency);
        std::lock_guard<std::mutex> g(h.statsLock);
        h.stats.gpuPrepareMs += double(ts[1] - ts[0]) * k;
        h.stats.gpuDlssMs += double(ts[2] - ts[1]) * k;
        h.stats.gpuStoreMs += double(ts[3] - ts[2]) * k;
        h.stats.gpuSamples++;
    }
}

Timing* acquireTiming(Host& h)
{
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (now.QuadPart - h.lastTimed.QuadPart < g_qpf.QuadPart / 10) return nullptr;   // at most 10 a second
    for (auto& t : h.timing) {
        if (t.busy) continue;
        if (!t.disjoint) {
            D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            if (FAILED(h.device->CreateQuery(&q, &t.disjoint))) return nullptr;
            q.Query = D3D11_QUERY_TIMESTAMP;
            for (auto& s : t.t) if (FAILED(h.device->CreateQuery(&q, &s))) return nullptr;
        }
        h.lastTimed = now;
        return &t;
    }
    return nullptr;
}

// NGX's log goes to this callback only (no NGX log file). It is scanned for the NVIDIA driver's
// DLSS preset override (NVIDIA App "DLSS Override - Model presets", stored in the driver profile):
// while it is set, NGX ignores the preset this bridge asks for. v11 found it forcing preset L for
// every application on the target machine. VB_NGX_LOG=1 also appends every line to ngx-log.txt in
// the cache folder (diagnostics).
FILE* g_ngxLog = nullptr;
std::atomic<int> g_presetOverride{0};   // the preset value NGX reports applying from the driver profile, 0 none seen
void NVSDK_CONV ngxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
{
    if (!message) return;
    if (g_ngxLog) { fputs(message, g_ngxLog); fflush(g_ngxLog); }
    // "Info: (Perf) Using DRS Overridden Preset L" and "Override Reported: ModelPreset, Value: 12, ... Applied: Yes"
    if (const char* p = strstr(message, "DRS Overridden Preset ")) {
        const char letter = p[22];
        if (letter >= 'A' && letter <= 'Z') g_presetOverride = letter - 'A' + 1;
    } else if (const char* q = strstr(message, "Override Reported: ModelPreset, Value: ")) {
        const int value = atoi(q + 39);
        if (value > 0 && value < 26 && strstr(message, "Applied: Yes")) g_presetOverride = value;
    }
}

NVSDK_NGX_Result ngxInit(ID3D11Device* device, const std::wstring& runtimes, const std::wstring& cache)
{
    const wchar_t* paths[] = {runtimes.c_str()};
    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo = {paths, 1};
    const bool file = GetEnvironmentVariableW(L"VB_NGX_LOG", nullptr, 0) != 0;
    if (file) {
        std::filesystem::create_directories(cache);
        if (!g_ngxLog) g_ngxLog = _wfopen((cache + L"\\ngx-log.txt").c_str(), L"a");
    }
    info.LoggingInfo.LoggingCallback = ngxLog;
    info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_VERBOSE;
    info.LoggingInfo.DisableOtherLoggingSinks = true;
    std::filesystem::create_directories(cache);
    return NVSDK_NGX_D3D11_Init_with_ProjectID("8de41a4d-9473-4d72-b5a9-0e14ad2cecc8", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.3.0",
        cache.c_str(), device, &info);
}

// Render thread, inside the hooks: NGX on the compositor's device. Feature creation comes later,
// per eye, in vb_eval.
void initialize(Host* h)
{
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    try {
        ngx(ngxInit(h->device.Get(), h->runtimes, h->cache), "NGX initialization");
        ngx(NVSDK_NGX_D3D11_GetCapabilityParameters(&h->parameters), "NGX capabilities");
        int available = 0;
        ngx(h->parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available), "DLSS availability");
        if (!available) throw std::runtime_error("NVIDIA DLSS is not available (requires an NVIDIA GeForce RTX 20-series or newer GPU and updated driver)");
        h->state = 1;
    } catch (const std::exception& e) {
        h->error = e.what();
        h->state = -1;
    }
    QueryPerformanceCounter(&b);
    std::lock_guard<std::mutex> g(h->statsLock);
    h->stats.initMs = double(b.QuadPart - a.QuadPart) * 1000.0 / double(g_qpf.QuadPart);
}
}

extern "C" __declspec(dllexport) int vb_start(ID3D11Device* device, const wchar_t* runtimes, const wchar_t* cache, char* message, int size)
{
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    if (g_hosts.count(device)) return 0;
    try {
        auto* h = new Host();
        h->device = device;
        ComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        ComPtr<ID3D11Device1> d1;
        if (FAILED(ctx.As(&h->context)) || FAILED(h->device.As(&d1))) throw std::runtime_error("D3D11.1 device required");
        if (FAILED(device->CreateComputeShader(g_dlss_prepare, sizeof(g_dlss_prepare), nullptr, &h->prepare)) ||
            FAILED(device->CreateComputeShader(g_dlss_store, sizeof(g_dlss_store), nullptr, &h->store)) ||
            FAILED(device->CreateComputeShader(g_dlss_choose, sizeof(g_dlss_choose), nullptr, &h->choose)))
            throw std::runtime_error("DLSS shader creation failed");
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(Params); cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateBuffer(&cb, nullptr, &h->constants)) || FAILED(device->CreateSamplerState(&sd, &h->sampler)))
            throw std::runtime_error("DLSS constant/sampler creation failed");
        cb.ByteWidth = sizeof(PickParams);
        if (FAILED(device->CreateBuffer(&cb, nullptr, &h->pickConstants))) throw std::runtime_error("DLSS constant creation failed");
        rawBuffer(device, 64, h->pickStats, h->pickStatsUAV);
        D3D11_BUFFER_DESC st{};
        st.ByteWidth = 64; st.Usage = D3D11_USAGE_STAGING; st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateBuffer(&st, nullptr, &h->pickStaging))) throw std::runtime_error("DLSS staging creation failed");
        { wchar_t v[4]{}; GetEnvironmentVariableW(L"VB_CHECKSTATE", v, 4); g_checkState = v[0] == L'1'; }
        h->runtimes = runtimes;
        h->cache = cache;
        g_hosts[device] = h;
        return 0;
    } catch (const std::exception& e) {
        copyMessage(message, size, e.what());
        return -1;
    }
}

// Query readiness without initializing NGX or treating its first frame as a fault.
// v11: the driver profile's DLSS preset override NGX reported (the preset value: L = 12), 0 none seen.
extern "C" int vb_preset_override() { return g_presetOverride.load(); }

extern "C" int vb_state(ID3D11Device* device)
{
    std::lock_guard<std::mutex> g(g_lock);
    auto it = g_hosts.find(device);
    return it == g_hosts.end() ? -2 : it->second->state.load();
}

extern "C" __declspec(dllexport) int vb_status(ID3D11Device* device, char* message, int size)
{
    std::lock_guard<std::mutex> g(g_lock);
    auto it = g_hosts.find(device);
    if (it == g_hosts.end()) { copyMessage(message, size, "not started"); return -1; }
    Host* h = it->second;
    if (h->state == 0) initialize(h);   // (the caller is the render thread)
    const int s = h->state;
    if (s < 0) copyMessage(message, size, h->error.c_str());
    else if (message && size > 0) snprintf(message, size_t(size), "NGX initialization %.0f ms on the render thread", h->stats.initMs);
    return s;
}

static int evaluate(const VbDlssDesc* d, const VbDepthMotion* dm, char* message, int size);
extern "C" __declspec(dllexport) int vb_eval(const VbDlssDesc* d, char* message, int size) { return evaluate(d, nullptr, message, size); }
// motion 4 needs its depth inputs; called from d2_entry.cpp in the same DLL.
int vb_eval_depth(const VbDlssDesc* d, const VbDepthMotion* dm, char* message, int size) { return evaluate(d, dm, message, size); }
static int evaluate(const VbDlssDesc* d, const VbDepthMotion* dm, char* message, int size)
{
    if (!d || d->size != sizeof(VbDlssDesc)) { copyMessage(message, size, "descriptor size mismatch"); return -1; }
    if (d->motion == 4 && !dm) { copyMessage(message, size, "motion 4 needs depth inputs"); return -1; }
    Host* h = nullptr;
    {
        std::lock_guard<std::mutex> g(g_lock);
        auto it = g_hosts.find(d->device);
        if (it != g_hosts.end() && it->second->state == 1) h = it->second;
    }
    if (!h) { copyMessage(message, size, "DLSS not ready"); return -1; }
    LARGE_INTEGER c0; QueryPerformanceCounter(&c0);
    int created = 0, reset = d->reset ? 1 : 0, leaks = 0;
    try {
        ID3D11DeviceContext1* c = h->context.Get();
        std::unique_ptr<GraphicsSnapshot> before;
        if (g_checkState) before = std::make_unique<GraphicsSnapshot>(c);
        {
            SavedState saved(c);
            pollTiming(*h);
            if (d->force == 3) {   // hold: the latest output into the proxy, if this frame is new (store's gate)
                auto it = h->slots.find(d->key);
                if (it == h->slots.end() || !it->second.feature || it->second.outW != d->outW || it->second.outH != d->outH)
                    return 2;
                Params p{};
                p.outRect[0] = d->outX; p.outRect[1] = d->outY; p.outRect[2] = d->outW; p.outRect[3] = d->outH;
                p.srcRect[2] = it->second.inW; p.srcRect[3] = it->second.inH;
                for (int k = 0; k < 4; ++k) { p.fovea[k] = it->second.foveaCb[k]; p.foveaInfo[k] = it->second.foveaCb[4 + k]; p.foveaMore[k] = it->second.foveaCb[8 + k]; }
                p.slices[2] = d->proxySlice;
                p.extra[0] = d->sharpen;
                c->UpdateSubresource(h->constants.Get(), 0, nullptr, &p, 0, 0);
                ID3D11Buffer* cb = h->constants.Get();
                ID3D11SamplerState* smp = h->sampler.Get();
                ID3D11ShaderResourceView* srv[4] = {it->second.outputSRV.Get(), nullptr, d->ctrl, it->second.colourSRV.Get()};
                ID3D11UnorderedAccessView* uav[3] = {d->proxy, nullptr, nullptr};
                ID3D11ShaderResourceView* nsrv[4] = {};
                ID3D11UnorderedAccessView* nuav[3] = {};
                c->CSSetShader(h->store.Get(), nullptr, 0);
                c->CSSetConstantBuffers(0, 1, &cb);
                c->CSSetSamplers(0, 1, &smp);
                c->CSSetShaderResources(0, 4, srv);
                c->CSSetUnorderedAccessViews(0, 3, uav, nullptr);
                c->Dispatch((d->outW + 7) / 8, (d->outH + 7) / 8, 1);
                c->CSSetShaderResources(0, 4, nsrv);
                c->CSSetUnorderedAccessViews(0, 3, nuav, nullptr);
                return 0;
            }
            Slot& s = h->slots[d->key];
            const auto quality=d->quality?NVSDK_NGX_PerfQuality_Value(d->quality-1):qualityFor(d->srcW,d->outW);
            const bool autoExposure=!dm||dm->autoExposure;
            const bool floatOutput=dm&&dm->floatOutput;
            const float foveate=dm&&dm->foveate>0&&dm->foveate<1?dm->foveate:0.f;
            if (!s.feature || s.foveate != foveate || s.inW != d->srcW || s.inH != d->srcH || s.outW != d->outW || s.outH != d->outH ||
                s.preset != d->preset || s.depthValue != d->depth || s.motionMode != d->motion ||
                s.quality != quality || s.autoExposure != autoExposure || s.floatOutput != floatOutput) {
                makeSlot(*h, s, *d, quality, autoExposure, floatOutput, foveate);
                created = 1;
            }
            // reset policy: new feature, the caller's reset (new/reset history, settings), or a gap in
            // the frames long enough that the history no longer matches the picture
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            const double gapMs = s.lastQpc.QuadPart ? double(now.QuadPart - s.lastQpc.QuadPart) * 1000.0 / double(g_qpf.QuadPart) : 0;
            if (created || s.fresh || gapMs > d->maxGapMs) reset = 1;
            const float dt = gapMs > 0 && gapMs < 100 ? float(gapMs) : 11.1f;
            s.lastQpc = now;
            s.fresh = false;

            Timing* t = d->timed ? acquireTiming(*h) : nullptr;
            if (t) { c->Begin(t->disjoint.Get()); c->End(t->t[0].Get()); }
            Params p{};
            p.srcRect[0] = d->srcX; p.srcRect[1] = d->srcY; p.srcRect[2] = d->srcW; p.srcRect[3] = d->srcH;
            p.outRect[0] = d->outX; p.outRect[1] = d->outY; p.outRect[2] = d->outW; p.outRect[3] = d->outH;
            p.slices[0] = d->srcSlice; p.slices[1] = d->flowSlice; p.slices[2] = d->proxySlice; p.slices[3] = d->xform;
            p.flowInfo[0] = float(d->flowW); p.flowInfo[1] = float(d->flowH); p.flowInfo[2] = d->biasStrength; p.flowInfo[3] = float(d->force);
            if (d->motion == 1 || d->motion == 3) {
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j) p.pose[i][j] = d->homography[i * 3 + j];
                p.pose[0][3] = d->motion == 3 ? 3.f : 1.f;
            }
            const bool depthMotion = d->motion == 4 && dm;
            if (depthMotion) {
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j) p.pose[i][j] = d->homography[i * 3 + j];
                p.pose[0][3] = 4.f;
                for (int i = 0; i < 3; ++i) p.motion4[i] = dm->translation[i];
                p.motion4[3] = dm->depthNear;
                p.depthInfo[0] = dm->depthStep ? dm->depthStep : 1; p.depthInfo[1] = dm->depthW; p.depthInfo[2] = dm->depthH;
                p.depthInfo[3] = dm->depthSource && dm->depthW && dm->depthH ? 1 : 0;
                p.extra[1] = dm->fillInvalidDepth?1.f:0.f;
                if (dm->depthScale && dm->depthScaleStep) { const float e = float(dm->depthScaleStep) + (dm->depthScaleGate ? .5f : 0.f); p.extra[3] = dm->depthScaleSmooth ? -e : e; } // (negative: smoothed; +.5: surface gate)
                if (dm->residual && dm->residualStep) { p.residualInfo[0] = dm->residualStep; p.residualInfo[1] = (d->srcW + dm->residualStep - 1) / dm->residualStep; p.residualInfo[2] = (d->srcH + dm->residualStep - 1) / dm->residualStep; p.residualInfo[3] = (dm->residualGate ? 1u : 0u) | (dm->residualFlipY ? 2u : 0u) | (dm->residualReplace ? 4u : 0u) | (dm->residualHybrid ? 8u : 0u); }
                const bool depthBiasOnly = std::abs(dm->motionReject - 0.25f) < 0.005f;
                if ((dm->motionBias > 0 || dm->movingSharpen > 0 || dm->motionReject > 0 || (dm->parts && dm->avatarVote) || dm->mirrorReproj || (dm->uiMask && dm->uiBias > 0)) && s.prevColour && !reset) {
                    p.detect[0] = dm->motionBias; p.detect[1] = dm->motionBiasThreshold; p.detect[2] = std::max(dm->motionBiasRamp, .001f); p.detect[3] = dm->movingSharpen; p.extra[2] = depthBiasOnly ? 0.f : dm->motionReject;
                    if (depthBiasOnly) p.nvofInfo[2] |= 4u;
                    if (foveate > 0 && s.fin[2] > 0 && s.fin[3] > 0) {
                        const UINT pad = 64u;
                        D3D11_BOX fbox{};
                        fbox.left   = s.fin[0] > pad ? s.fin[0] - pad : 0u;
                        fbox.top    = s.fin[1] > pad ? s.fin[1] - pad : 0u;
                        fbox.right  = std::min(s.inW, s.fin[0] + s.fin[2] + pad);
                        fbox.bottom = std::min(s.inH, s.fin[1] + s.fin[3] + pad);
                        fbox.front  = 0u;
                        fbox.back   = 1u;
                        c->CopySubresourceRegion(s.prevColour.Get(), 0, fbox.left, fbox.top, 0, s.colour.Get(), 0, &fbox);
                        if (s.prevDepth && s.depth) c->CopySubresourceRegion(s.prevDepth.Get(), 0, fbox.left, fbox.top, 0, s.depth.Get(), 0, &fbox);
                    } else {
                        c->CopyResource(s.prevColour.Get(), s.colour.Get());
                        if (s.prevDepth && s.depth) c->CopyResource(s.prevDepth.Get(), s.depth.Get());
                    }
                }
                if (dm->mirrorReproj && !reset) p.nvofInfo[2] |= 2u;
            }
            const bool motionBias = p.detect[0] > 0, detecting = p.detect[0] > 0 || p.detect[3] > 0 || p.extra[2] > 0;
            const bool mirrorOrDepthBias = depthMotion && (p.nvofInfo[2] & 6u) != 0 && s.prevColour && !reset;
            const bool voting = depthMotion && dm->parts && dm->avatarVote && s.prevColour && !reset;
            const bool pick = d->motion == 2 && d->model;
            if (pick) p.pose[0][3] = 2.f;
            p.extra[0] = d->sharpen;
            if (foveate > 0) {
                const float ow = float(s.outW);
                s.foveaCb[0] = float(s.fout[0]); s.foveaCb[1] = float(s.fout[1]); s.foveaCb[2] = float(s.fout[2]); s.foveaCb[3] = float(s.fout[3]);
                s.foveaCb[4] = dm->foveaMargin * ow; s.foveaCb[5] = std::max(dm->foveaBand * ow, 1.f);
                s.foveaCb[6] = d->jitter[0] * dm->foveaJitter[0]; s.foveaCb[7] = d->jitter[1] * dm->foveaJitter[1];
                s.foveaCb[8] = 0.f;
            } else for (float& v : s.foveaCb) v = 0;
            for (int k = 0; k < 4; ++k) { p.fovea[k] = s.foveaCb[k]; p.foveaInfo[k] = s.foveaCb[4 + k]; p.foveaMore[k] = s.foveaCb[8 + k]; }
            p.foveaMore[1] = depthMotion ? float(dm->ownBodyMotion) : 0.f;
            p.foveaMore[2] = depthMotion && dm->uiMask ? dm->uiBias : 0.f;
            p.foveaMore[3] = 0.f;
            if (depthMotion && dm->uiMask) for (int k = 0; k < 4; ++k) p.uiRect[k] = dm->uiRect[k];                 // (2026-12-01, overlay 2: prepare's bias where the depth is void)
            if (reset) {   // (the history's chosen frame goes with it)
                const UINT zero[4] = {};
                c->ClearUnorderedAccessViewUint(s.poseStateUAV.Get(), zero);
            }
            c->UpdateSubresource(h->constants.Get(), 0, nullptr, &p, 0, 0);
            ID3D11Buffer* cb = h->constants.Get();
            ID3D11SamplerState* smp = h->sampler.Get();
            ID3D11ShaderResourceView* nsrv[3] = {};
            ID3D11UnorderedAccessView* nuav[3] = {};
            ID3D11ShaderResourceView* nsrv4[4] = {};
            ID3D11UnorderedAccessView* nuav5[5] = {};
            if (pick) {   // the image picks the pose (one thread)
                h->chooseUsed = true;
                PickParams q{};
                for (int i = 0; i < 8; ++i)
                    for (int r = 0; r < 3; ++r)
                        for (int k = 0; k < 3; ++k) q.rot[i * 3 + r][k] = d->poseRot[i][r * 3 + k];
                for (int k = 0; k < 4; ++k) q.proj[k] = d->poseProj[k];
                q.info[0] = d->poseBase; q.info[1] = d->poseMask; q.info[2] = d->poseExpect; q.info[3] = d->modelSlice;
                q.geo[0] = float(d->srcW); q.geo[1] = float(d->srcH); q.geo[2] = d->poseMaxErr; q.geo[3] = float(d->force);
                c->UpdateSubresource(h->pickConstants.Get(), 0, nullptr, &q, 0, 0);
                ID3D11Buffer* cbs[2] = {cb, h->pickConstants.Get()};
                ID3D11ShaderResourceView* srv[4] = {nullptr, nullptr, d->ctrl, d->model};
                ID3D11UnorderedAccessView* uav[5] = {nullptr, nullptr, nullptr, s.poseStateUAV.Get(), h->pickStatsUAV.Get()};
                c->CSSetShader(h->choose.Get(), nullptr, 0);
                c->CSSetConstantBuffers(0, 2, cbs);
                c->CSSetShaderResources(0, 4, srv);
                c->CSSetUnorderedAccessViews(0, 5, uav, nullptr);
                c->Dispatch(1, 1, 1);
                c->CSSetShaderResources(0, 4, nsrv4);
                c->CSSetUnorderedAccessViews(0, 5, nuav5, nullptr);
            }
            {
                ID3D11ShaderResourceView* srv[11] = {d->source, d->flow, d->ctrl, nullptr, depthMotion ? dm->depthSource : nullptr, depthMotion ? dm->residual : nullptr, (detecting || voting || mirrorOrDepthBias || (depthMotion && dm->uiMask && dm->uiBias > 0)) ? s.prevColourSRV.Get() : nullptr, depthMotion && p.extra[3] != 0 ? dm->depthScale : nullptr, depthMotion ? dm->parts : nullptr, depthMotion ? dm->uiMask : nullptr, (detecting || mirrorOrDepthBias) ? s.prevDepthSRV.Get() : nullptr};
                ID3D11UnorderedAccessView* uav[6] = {s.colourUAV.Get(), s.motionUAV.Get(), s.biasUAV.Get(), s.poseStateUAV.Get(), nullptr, s.depthUAV.Get()};
                ID3D11ShaderResourceView* nsrv11[11] = {};
                ID3D11UnorderedAccessView* nuav6[6] = {};
                c->CSSetShader(h->prepare.Get(), nullptr, 0);
                c->CSSetConstantBuffers(0, 1, &cb);
                c->CSSetSamplers(0, 1, &smp);
                c->CSSetShaderResources(0, 11, srv);
                c->CSSetUnorderedAccessViews(0, 6, uav, nullptr);
                c->Dispatch((d->srcW + 7) / 8, (d->srcH + 7) / 8, 1);
                c->CSSetShaderResources(0, 11, nsrv11);
                c->CSSetUnorderedAccessViews(0, 6, nuav6, nullptr);
            }
            // (goal 2026-11-21, idea 34, offline D2_MV_OUT: the motion vectors DLSS gets, to check D2_MV_FILE's convention)
            if (dm && dm->motionDump && s.motion) {
                D3D11_TEXTURE2D_DESC td; s.motion->GetDesc(&td); td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
                ComPtr<ID3D11Texture2D> st; D3D11_MAPPED_SUBRESOURCE mp;
                if (SUCCEEDED(h->device->CreateTexture2D(&td, nullptr, &st))) {
                    c->CopyResource(st.Get(), s.motion.Get());
                    if (SUCCEEDED(c->Map(st.Get(), 0, D3D11_MAP_READ, 0, &mp))) {
                        if (FILE* f = _wfopen(dm->motionDump, L"wb")) { for (UINT y = 0; y < UINT(d->srcH) && y < td.Height; ++y) fwrite((const char*)mp.pData + size_t(y) * mp.RowPitch, 4, size_t(d->srcW), f); fclose(f); }
                        c->Unmap(st.Get(), 0);
                    }
                }
            }
            if (t) c->End(t->t[1].Get());
            NVSDK_NGX_D3D11_DLSS_Eval_Params e{};
            e.Feature.pInColor = s.colour.Get();
            e.Feature.pInOutput = s.output.Get();
            e.pInDepth = s.depth.Get();
            e.pInMotionVectors = s.motion.Get();
            e.pInBiasCurrentColorMask = d->biasStrength > 0 || motionBias || p.foveaMore[2] > 0 || (p.nvofInfo[2] & 6u) != 0 ? s.bias.Get() : nullptr;
            e.InRenderSubrectDimensions = {s.fin[2], s.fin[3]};
            if (foveate > 0) {   // (2026-11-30 foveate: NGX reads and writes only the rectangle)
                e.InColorSubrectBase = e.InDepthSubrectBase = e.InMVSubrectBase = e.InBiasCurrentColorSubrectBase = {s.fin[0], s.fin[1]};
                e.InOutputSubrectBase = {s.fout[0], s.fout[1]};
            }
            e.InReset = reset;
            e.InJitterOffsetX = d->jitter[0]; e.InJitterOffsetY = d->jitter[1];
            e.InMVScaleX = e.InMVScaleY = 1.f;   // vrupscale's flow is already in input pixels, current -> previous
            e.InPreExposure = e.InExposureScale = 1.f;
            e.InFrameTimeDeltaInMsec = dt;
            ngx(NGX_D3D11_EVALUATE_DLSS_EXT(c, s.feature, h->parameters, &e), "DLSS evaluation");
            if (t) c->End(t->t[2].Get());
            {
                ID3D11ShaderResourceView* srv[4] = {s.outputSRV.Get(), p.detect[3] > 0 ? s.biasSRV.Get() : nullptr, d->ctrl, s.colourSRV.Get()};
                ID3D11ShaderResourceView* nsrv4s[4] = {};
                ID3D11UnorderedAccessView* uav[3] = {d->proxy, nullptr, nullptr};
                c->CSSetShader(h->store.Get(), nullptr, 0);
                c->CSSetConstantBuffers(0, 1, &cb);
                c->CSSetSamplers(0, 1, &smp);
                c->CSSetShaderResources(0, 4, srv);
                c->CSSetUnorderedAccessViews(0, 3, uav, nullptr);
                c->Dispatch((d->outW + 7) / 8, (d->outH + 7) / 8, 1);
                c->CSSetShaderResources(0, 4, nsrv4s);
                c->CSSetUnorderedAccessViews(0, 3, nuav, nullptr);
            }
            if (t) { c->End(t->t[3].Get()); c->End(t->disjoint.Get()); t->busy = true; }
        }
        if (before) leaks = before->differences(GraphicsSnapshot(c));
    } catch (const std::exception& e) {
        auto it = h->slots.find(d->key);
        if (it != h->slots.end()) { releaseSlot(it->second); h->slots.erase(it); }
        std::lock_guard<std::mutex> g(h->statsLock);
        h->stats.failures++;
        copyMessage(message, size, e.what());
        return -1;
    }
    LARGE_INTEGER c1; QueryPerformanceCounter(&c1);
    std::lock_guard<std::mutex> g(h->statsLock);
    const double cpu = double(c1.QuadPart - c0.QuadPart) * 1000.0 / double(g_qpf.QuadPart);
    if (created) { h->stats.created++; h->stats.createMs += cpu; }
    else { h->stats.evals++; h->stats.cpuMs += cpu; if (cpu > h->stats.cpuMaxMs) h->stats.cpuMaxMs = cpu; }
    h->stats.resets += reset;
    h->stats.stateLeaks += leaks;
    if (message && size > 0) snprintf(message, size_t(size), "%s %ux%u->%ux%u quality=%d preset=%u reset=%d %.2f ms",
        created ? "created" : "eval", d->srcW, d->srcH, d->outW, d->outH, int(h->slots[d->key].quality), d->preset, reset, cpu);
    return created ? 1 : 0;
}

// A history the hook layer no longer uses (its stream went away). Render thread.
extern "C" __declspec(dllexport) void vb_release(ID3D11Device* device, uint64_t key)
{
    Host* h = nullptr;
    {
        std::lock_guard<std::mutex> g(g_lock);
        auto it = g_hosts.find(device);
        if (it != g_hosts.end() && it->second->state == 1) h = it->second;
    }
    if (!h) return;
    auto it = h->slots.find(key);
    if (it == h->slots.end()) return;
    releaseSlot(it->second);
    h->slots.erase(it);
}

// Totals since the last call with reset != 0.
extern "C" __declspec(dllexport) int vb_stats(ID3D11Device* device, VbStats* out, int reset)
{
    Host* h = nullptr;
    {
        std::lock_guard<std::mutex> g(g_lock);
        auto it = g_hosts.find(device);
        if (it != g_hosts.end()) h = it->second;
    }
    if (!h || !out) return -1;
    if (h->state == 1 && h->chooseUsed) {   // the choose pass's counters (render thread; unused in motion 4)
        const bool wait = reset == 2;   // (self-test: read them now; the log takes the previous call's copy)
        const D3D11_BOX box = {0, 0, 0, 64, 1, 1};
        if (wait) {
            h->context->CopySubresourceRegion(h->pickStaging.Get(), 0, 0, 0, 0, h->pickStats.Get(), 0, &box);
            h->pickCopied = true;
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (h->pickCopied &&
            h->context->Map(h->pickStaging.Get(), 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m) == S_OK) {
            UINT now[kPickStatsWords];
            memcpy(now, m.pData, sizeof(now));
            h->context->Unmap(h->pickStaging.Get(), 0);
            std::lock_guard<std::mutex> g(h->statsLock);
            for (int k = 0; k < 8; ++k) h->stats.posePick[k] += int(now[k] - h->pickLast[k]);
            h->stats.poseUsed += int(now[8] - h->pickLast[8]);
            h->stats.poseFlowErr += int(now[9] - h->pickLast[9]);
            h->stats.poseFlowWeak += int(now[10] - h->pickLast[10]);
            h->stats.poseFlowNone += int(now[11] - h->pickLast[11]);
            h->stats.poseErrSum += double(now[12] - h->pickLast[12]) / 1000.0;
            memcpy(h->pickLast, now, sizeof(now));
            h->pickCopied = false;
        }
        if (!h->pickCopied) {
            h->context->CopySubresourceRegion(h->pickStaging.Get(), 0, 0, 0, 0, h->pickStats.Get(), 0, &box);
            h->context->Flush();   // (once per stats line: otherwise the copy may wait for the next present)
            h->pickCopied = true;
        }
    }
    std::lock_guard<std::mutex> g(h->statsLock);
    *out = h->stats;
    out->slots = int(h->slots.size());
    if (reset) h->stats = VbStats{};
    return 0;
}


