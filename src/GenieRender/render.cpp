// GenieRender.dll: GPU overlay for GenieWin (Direct3D 11 + DirectComposition).
//
// Why: a WPF layered window has to hand a full-screen bitmap to Windows on every frame (GPU
// render + read back, or software render) - slow for big windows and ~100 MB of D3D9 memory.
// Here the genie mesh is drawn on the GPU into a premultiplied-alpha swap chain that DWM
// composites directly: vsync-exact, no read-back, ~15 MB. Same idea as
// ByteX420/Minimize-Effect-Windows (MIT).
//
// All functions must be called from one thread (GenieWin's render thread), which also pumps
// the overlay windows' messages.
//
// Build: zig c++ -shared -O2 -target x86_64-windows-gnu render.cpp -o GenieRender.dll
//        -ld3d11 -ldxgi -ldcomp -ld3dcompiler_47 -luser32
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d3dcompiler.h>

#define EXPORT extern "C" __declspec(dllexport)
#define REL(p) do { if (p) { (p)->Release(); (p) = nullptr; } } while (0)

static ID3D11Device* g_dev;
static ID3D11DeviceContext* g_ctx;
static IDXGIFactory2* g_factory;
static IDXGIDevice* g_dxgi;
static IDCompositionDevice* g_dcomp;
static ID3D11VertexShader* g_vs;
static ID3D11PixelShader* g_ps;
static ID3D11VertexShader* g_vsShadow;
static ID3D11PixelShader* g_psShadow;
static ID3D11Buffer* g_cbShadow;
static ID3D11InputLayout* g_layout;
static ID3D11Buffer* g_vb;
static ID3D11Buffer* g_cb;
static ID3D11SamplerState* g_sampler;
static ID3D11BlendState* g_blend;
static ID3D11RasterizerState* g_raster;
static HINSTANCE g_inst;
static const int kMaxVerts = 16384;

struct Overlay {
    HWND hwnd;
    int w, h;
    IDXGISwapChain1* swap;
    IDCompositionTarget* target;
    IDCompositionVisual* visual;
    ID3D11RenderTargetView* rtv;
};

struct Texture {
    ID3D11Texture2D* tex;
    ID3D11ShaderResourceView* srv;
};

// Genie mesh: mip-mapped, anisotropic sampling (no shimmer when the funnel squeezes the picture)
// and analytic edge anti-aliasing from the distance to the picture's edges in pixels. At rest,
// edges sit on whole pixels and the factor is exactly 1, so the hand-over to the real window is exact.
// Shadow: a soft Windows-11-like shadow around a rounded rectangle, outside the rectangle only.
static const char kShader[] =
    "cbuffer C : register(b0) { float2 viewport; float opacity; float pad; };\n"
    "cbuffer S : register(b1) { float4 rect; float4 prm; };\n" // rect x,y,w,h; prm radius,sigma,opacity,offsetY
    "Texture2D tex : register(t0); SamplerState smp : register(s0);\n"
    "struct V { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "float4 toClip(float2 p) { return float4(p.x / viewport.x * 2 - 1, 1 - p.y / viewport.y * 2, 0, 1); }\n"
    "V vs(float2 p : POSITION, float2 uv : TEXCOORD0) { V o; o.pos = toClip(p); o.uv = uv; return o; }\n"
    "float4 ps(V i) : SV_TARGET {\n"
    "  float4 c = tex.Sample(smp, i.uv);\n"
    "  float2 w = max(fwidth(i.uv), 1e-6);\n"
    "  float2 d = min(i.uv, 1 - i.uv) / w;\n"
    "  return c * (saturate(d.x + 0.5) * saturate(d.y + 0.5) * opacity); }\n"
    "struct SV { float4 pos : SV_POSITION; };\n"
    "SV vs_shadow(uint id : SV_VertexID) {\n"
    "  float pad = prm.y * 3.5; float2 off = float2(0, prm.w);\n"
    "  float2 lo = rect.xy - pad + off, hi = rect.xy + rect.zw + pad + off;\n"
    "  SV o; o.pos = toClip(float2((id & 1) ? hi.x : lo.x, (id & 2) ? hi.y : lo.y)); return o; }\n"
    "float4 ps_shadow(SV i) : SV_TARGET {\n"
    "  float2 c = rect.xy + rect.zw * 0.5 + float2(0, prm.w);\n"
    "  float2 q = abs(i.pos.xy - c) - (rect.zw * 0.5 - prm.x);\n"
    "  float d = length(max(q, 0)) + min(max(q.x, q.y), 0) - prm.x;\n"
    "  if (d < 0) return 0;\n"                       // never under the picture (no dark ghost while it deforms)
    "  float k = d / prm.y;\n"
    "  return float4(0, 0, 0, prm.z * exp(-0.5 * k * k)); }\n";

static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) g_inst = inst;
    return TRUE;
}

EXPORT void gr_shutdown();

// Returns S_OK or the failing HRESULT.
EXPORT HRESULT gr_init() {
    if (g_dev) return S_OK;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels, 3, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx);
    if (FAILED(hr)) return hr;
    if (FAILED(hr = g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&g_dxgi))) goto fail;
    {
        IDXGIAdapter* adapter = nullptr;
        if (FAILED(hr = g_dxgi->GetAdapter(&adapter))) goto fail;
        hr = adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&g_factory);
        adapter->Release();
        if (FAILED(hr)) goto fail;
    }
    if (FAILED(hr = DCompositionCreateDevice(g_dxgi, __uuidof(IDCompositionDevice), (void**)&g_dcomp))) goto fail;

    {
        ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
        hr = D3DCompile(kShader, sizeof(kShader) - 1, "genie", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err);
        REL(err);
        if (FAILED(hr)) goto fail;
        hr = D3DCompile(kShader, sizeof(kShader) - 1, "genie", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err);
        REL(err);
        if (FAILED(hr)) { vsb->Release(); goto fail; }
        {
            ID3DBlob *svb = nullptr, *spb = nullptr;
            HRESULT h2 = D3DCompile(kShader, sizeof(kShader) - 1, "genie", nullptr, nullptr, "vs_shadow", "vs_4_0", 0, 0, &svb, &err);
            REL(err);
            if (SUCCEEDED(h2)) h2 = D3DCompile(kShader, sizeof(kShader) - 1, "genie", nullptr, nullptr, "ps_shadow", "ps_4_0", 0, 0, &spb, &err);
            REL(err);
            if (SUCCEEDED(h2)) h2 = g_dev->CreateVertexShader(svb->GetBufferPointer(), svb->GetBufferSize(), nullptr, &g_vsShadow);
            if (SUCCEEDED(h2)) h2 = g_dev->CreatePixelShader(spb->GetBufferPointer(), spb->GetBufferSize(), nullptr, &g_psShadow);
            REL(svb);
            REL(spb);
            // a missing shadow is not fatal: the genie still works without it
        }
        hr = g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs);
        if (SUCCEEDED(hr)) hr = g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps);
        D3D11_INPUT_ELEMENT_DESC il[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        if (SUCCEEDED(hr)) hr = g_dev->CreateInputLayout(il, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g_layout);
        vsb->Release();
        psb->Release();
        if (FAILED(hr)) goto fail;
    }
    {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = kMaxVerts * 16;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(hr = g_dev->CreateBuffer(&bd, nullptr, &g_vb))) goto fail;
        bd.ByteWidth = 16;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(hr = g_dev->CreateBuffer(&bd, nullptr, &g_cb))) goto fail;
        bd.ByteWidth = 32;
        if (FAILED(hr = g_dev->CreateBuffer(&bd, nullptr, &g_cbShadow))) goto fail;
    }
    {
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = 16;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(hr = g_dev->CreateSamplerState(&sd, &g_sampler))) goto fail;
        D3D11_BLEND_DESC b = {};
        b.RenderTarget[0].BlendEnable = TRUE;
        b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;            // premultiplied alpha
        b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(hr = g_dev->CreateBlendState(&b, &g_blend))) goto fail;
        D3D11_RASTERIZER_DESC r = {};
        r.FillMode = D3D11_FILL_SOLID;
        r.CullMode = D3D11_CULL_NONE;
        r.DepthClipEnable = TRUE;
        if (FAILED(hr = g_dev->CreateRasterizerState(&r, &g_raster))) goto fail;
    }

    {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = OverlayProc;
        wc.hInstance = g_inst;
        wc.lpszClassName = L"GenieWinOverlay";
        RegisterClassExW(&wc); // may already exist
    }
    return S_OK;
fail:
    gr_shutdown();
    return hr;
}

EXPORT void gr_shutdown() {
    REL(g_raster); REL(g_blend); REL(g_sampler); REL(g_cb); REL(g_vb);
    REL(g_cbShadow); REL(g_psShadow); REL(g_vsShadow);
    REL(g_layout); REL(g_ps); REL(g_vs); REL(g_dcomp); REL(g_factory); REL(g_dxgi);
    if (g_ctx) { g_ctx->ClearState(); g_ctx->Flush(); }
    REL(g_ctx); REL(g_dev);
}

// Overlay window covering x,y,w,h (physical px). Hidden until gr_overlay_show.
EXPORT Overlay* gr_overlay_create(int x, int y, int w, int h, HRESULT* out_hr) {
    *out_hr = E_FAIL;
    if (!g_dev) return nullptr;
    Overlay* o = (Overlay*)calloc(1, sizeof(Overlay));
    o->w = w;
    o->h = h;
    o->hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED |
                                  WS_EX_NOREDIRECTIONBITMAP,
                              L"GenieWinOverlay", L"GenieWin overlay", WS_POPUP, x, y, w, h, nullptr, nullptr, g_inst, nullptr);
    HRESULT hr = E_FAIL;
    if (!o->hwnd) goto fail;
    SetLayeredWindowAttributes(o->hwnd, 0, 255, LWA_ALPHA);
    {
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = w;
        d.Height = h;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(hr = g_factory->CreateSwapChainForComposition(g_dev, &d, nullptr, &o->swap))) goto fail;
    }
    if (FAILED(hr = g_dcomp->CreateTargetForHwnd(o->hwnd, TRUE, &o->target))) goto fail;
    if (FAILED(hr = g_dcomp->CreateVisual(&o->visual))) goto fail;
    if (FAILED(hr = o->visual->SetContent(o->swap))) goto fail;
    if (FAILED(hr = o->target->SetRoot(o->visual))) goto fail;
    if (FAILED(hr = g_dcomp->Commit())) goto fail;
    {
        ID3D11Texture2D* back = nullptr;
        if (FAILED(hr = o->swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back))) goto fail;
        hr = g_dev->CreateRenderTargetView(back, nullptr, &o->rtv);
        back->Release();
        if (FAILED(hr)) goto fail;
    }
    *out_hr = S_OK;
    return o;
fail:
    *out_hr = hr;
    if (o->rtv) o->rtv->Release();
    if (o->visual) o->visual->Release();
    if (o->target) o->target->Release();
    if (o->swap) o->swap->Release();
    if (o->hwnd) DestroyWindow(o->hwnd);
    free(o);
    return nullptr;
}

EXPORT void gr_overlay_destroy(Overlay* o) {
    if (!o) return;
    if (o->rtv) o->rtv->Release();
    if (o->visual) o->visual->Release();
    if (o->target) o->target->Release();
    if (o->swap) o->swap->Release();
    if (o->hwnd) DestroyWindow(o->hwnd);
    if (g_dcomp) g_dcomp->Commit();
    free(o);
}

EXPORT HWND gr_overlay_hwnd(Overlay* o) { return o ? o->hwnd : nullptr; }

// Shows the overlay right below insert_after (a topmost window, so the overlay stays topmost but
// under it), or at the very top of the topmost band when insert_after is NULL.
EXPORT void gr_overlay_show(Overlay* o, int show, HWND insert_after) {
    if (!o) return;
    if (show)
        SetWindowPos(o->hwnd, insert_after ? insert_after : HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    else ShowWindow(o->hwnd, SW_HIDE);
}

// Starts a frame: binds the overlay's back buffer and clears it to transparent.
EXPORT void gr_overlay_begin(Overlay* o) {
    float clear[4] = {0, 0, 0, 0};
    g_ctx->OMSetRenderTargets(1, &o->rtv, nullptr);
    g_ctx->ClearRenderTargetView(o->rtv, clear);
    D3D11_VIEWPORT vp = {0, 0, (float)o->w, (float)o->h, 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetState(g_raster);
    float bf[4] = {0, 0, 0, 0};
    g_ctx->OMSetBlendState(g_blend, bf, 0xFFFFFFFF);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11Buffer* cbs[2] = {g_cb, g_cbShadow};
    g_ctx->VSSetConstantBuffers(0, 2, cbs);
    g_ctx->PSSetConstantBuffers(0, 2, cbs);
    g_ctx->PSSetSamplers(0, 1, &g_sampler);
}

// Soft shadow around the rounded rectangle x,y,w,h (overlay px). Draw it before the genie.
EXPORT HRESULT gr_overlay_shadow(Overlay* o, float x, float y, float w, float h,
                                 float radius, float sigma, float opacity, float offsetY) {
    if (!o || !g_vsShadow || !g_psShadow || opacity <= 0.001f) return S_OK;
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT hr = g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    float c[4] = {(float)o->w, (float)o->h, 1, 0};
    memcpy(m.pData, c, sizeof(c));
    g_ctx->Unmap(g_cb, 0);
    hr = g_ctx->Map(g_cbShadow, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    float sp[8] = {x, y, w, h, radius, sigma, opacity, offsetY};
    memcpy(m.pData, sp, sizeof(sp));
    g_ctx->Unmap(g_cbShadow, 0);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(g_vsShadow, nullptr, 0);
    g_ctx->PSSetShader(g_psShadow, nullptr, 0);
    g_ctx->Draw(4, 0);
    return S_OK;
}

// Draws one triangle strip: verts = [x, y, u, v] * count, x/y in overlay pixels.
EXPORT HRESULT gr_overlay_draw(Overlay* o, Texture* t, const float* verts, int count, float opacity) {
    if (!o || !t || count < 3) return S_OK;
    if (count > kMaxVerts) count = kMaxVerts;
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT hr = g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    float c[4] = {(float)o->w, (float)o->h, opacity, 0};
    memcpy(m.pData, c, sizeof(c));
    g_ctx->Unmap(g_cb, 0);
    hr = g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    memcpy(m.pData, verts, (size_t)count * 16);
    g_ctx->Unmap(g_vb, 0);
    UINT stride = 16, offset = 0;
    g_ctx->IASetInputLayout(g_layout);
    g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &offset);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->PSSetShaderResources(0, 1, &t->srv);
    g_ctx->Draw(count, 0);
    return S_OK;
}

EXPORT HRESULT gr_overlay_present(Overlay* o) {
    return o ? o->swap->Present(0, 0) : E_POINTER;
}

// Uploads premultiplied BGRA pixels and builds the mip chain (render thread: uses the context).
EXPORT Texture* gr_texture_create(const void* pixels, int w, int h, int stride, HRESULT* out_hr) {
    *out_hr = E_FAIL;
    if (!g_dev) return nullptr;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 0; // full chain
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    Texture* t = (Texture*)calloc(1, sizeof(Texture));
    HRESULT hr = g_dev->CreateTexture2D(&d, nullptr, &t->tex);
    if (SUCCEEDED(hr)) hr = g_dev->CreateShaderResourceView(t->tex, nullptr, &t->srv);
    if (SUCCEEDED(hr)) {
        g_ctx->UpdateSubresource(t->tex, 0, nullptr, pixels, (UINT)stride, 0);
        g_ctx->GenerateMips(t->srv);
    }
    if (FAILED(hr)) {
        if (t->tex) t->tex->Release();
        free(t);
        *out_hr = hr;
        return nullptr;
    }
    *out_hr = S_OK;
    return t;
}

EXPORT void gr_texture_free(Texture* t) {
    if (!t) return;
    if (t->srv) t->srv->Release();
    if (t->tex) t->tex->Release();
    free(t);
}

// Device removed/reset? (driver update, GPU switch) -> caller re-initialises.
EXPORT HRESULT gr_device_status() { return g_dev ? g_dev->GetDeviceRemovedReason() : E_POINTER; }

