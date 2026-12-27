#include "lightfeather_renderer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
using namespace lightfeather;
#ifndef LIGHTFEATHER_RENDERER_TESTING
#error "renderer_batch_test requires LIGHTFEATHER_RENDERER_TESTING"
#endif
namespace lightfeather { struct RendererTestAccess {
    static void Get(Renderer& r, ComPtr<ID3D11Device>& d, ComPtr<ID3D11DeviceContext>& c, ComPtr<IDXGISwapChain>& s) {
        d = r.m_device; c = r.m_context; s = r.m_swapChain;
    }
    static size_t DefaultCapacityQuads() { return Renderer::kDefaultMaxVertices / 6; }
    static Renderer::TextureId White(Renderer& r) { return r.m_whiteTexture; }
    static void Flush(Renderer& r) { r.Flush(); }
    static size_t VertexCapacity(const Renderer& r) { return r.m_vertices.capacity(); }
}; }
namespace {
constexpr int kWidth = 160;
constexpr int kHeight = 96;
const size_t kMaxQuads = RendererTestAccess::DefaultCapacityQuads();
constexpr int kGrow = 1100;
constexpr int kLargeGrow = 6007;
constexpr int kOverflowGrow = 12015;
struct TestWindow {
    HWND hwnd = nullptr;
    TestWindow() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"LightFeatherRendererBatchTest";
        RegisterClassW(&wc);
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"batch test", WS_OVERLAPPEDWINDOW,
                               0, 0, kWidth, kHeight, nullptr, nullptr, wc.hInstance, nullptr);
    }
    ~TestWindow() {
        if (hwnd) DestroyWindow(hwnd);
        UnregisterClassW(L"LightFeatherRendererBatchTest", GetModuleHandleW(nullptr));
    }
};
struct Pixels {
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
};
Pixels CopyBackBuffer(IDXGISwapChain* sc, ID3D11Device* device, ID3D11DeviceContext* context) {
    Pixels out;
    ComPtr<ID3D11Texture2D> back;
    if (!sc || !device || !context || FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&back)))) return out;
    D3D11_TEXTURE2D_DESC d{};
    back->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd = d;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging))) return out;
    context->CopyResource(staging.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return out;
    out.w = (int)d.Width;
    out.h = (int)d.Height;
    out.rgba.resize((size_t)out.w * out.h * 4);
    for (int y = 0; y < out.h; ++y)
        std::memcpy(out.rgba.data() + (size_t)y * out.w * 4,
                    static_cast<const uint8_t*>(map.pData) + (size_t)y * map.RowPitch,
                    (size_t)out.w * 4);
    context->Unmap(staging.Get(), 0);
    return out;
}
bool Near(uint8_t a, uint8_t b, int tolerance) { return std::abs((int)a - (int)b) <= tolerance; }
bool CheckPixel(const Pixels& p, int x, int y, uint8_t r, uint8_t g, uint8_t b, const char* context) {
    if (x < 0 || y < 0 || p.w <= x || p.h <= y) {
        std::fprintf(stderr, "FAIL: %s: missing pixel %d,%d\n", context, x, y);
        return false;
    }
    const uint8_t* at = &p.rgba[((size_t)y * p.w + x) * 4];
    const bool yes = Near(at[0], r, 3) && Near(at[1], g, 3) && Near(at[2], b, 3) && at[3] == 255;
    if (!yes) std::fprintf(stderr, "FAIL: %s: pixel %d,%d=(%u,%u,%u,%u), expected~(%u,%u,%u,255)\n",
                           context, x, y, at[0], at[1], at[2], at[3], r, g, b);
    return yes;
}
bool CheckRegion(const Pixels& p, int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, const char* context) {
    for (int yy = y; yy < y + h; ++yy)
        for (int xx = x; xx < x + w; ++xx)
            if (!CheckPixel(p, xx, yy, r, g, b, context)) return false;
    return true;
}
static bool CheckCounts(const Renderer& renderer, uint32_t draws, uint32_t triangles,
                 uint32_t growths, uint32_t overflows, const char* context) {
    const RenderStats& s = renderer.Stats();
    if (s.drawCalls == draws && s.triangles == triangles &&
        s.capacityGrowths == growths && s.batchOverflows == overflows) return true;
    std::fprintf(stderr, "FAIL: %s stats=(draws=%u tris=%u growths=%u overflows=%u) expected=(%u,%u,%u,%u)\n",
        context, s.drawCalls, s.triangles, s.capacityGrowths, s.batchOverflows,
        draws, triangles, growths, overflows);
    return false;
}
}
bool GetRendererNative(Renderer& r, ComPtr<ID3D11Device>& d,
                        ComPtr<ID3D11DeviceContext>& c, ComPtr<IDXGISwapChain>& s) {
    lightfeather::RendererTestAccess::Get(r, d, c, s);
    return d && c && s;
}
int main() {
    bool ok = true;
    TestWindow window;
    if (!window.hwnd) { std::fprintf(stderr, "FAIL: cannot create test window\n"); return 2; }
    Renderer renderer;
    renderer.SetVSync(false);
    if (!renderer.Initialize(window.hwnd, kWidth, kHeight)) {
        std::fprintf(stderr, "FAIL: DX11 renderer initialization failed\n"); return 3;
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swapChain;
    UINT support = 0;
    if (!GetRendererNative(renderer, device, context, swapChain) ||
        FAILED(device->CheckFormatSupport(DXGI_FORMAT_R8G8B8A8_UNORM, &support)) ||
        (support & (D3D11_FORMAT_SUPPORT_BACK_BUFFER_CAST | D3D11_FORMAT_SUPPORT_RENDER_TARGET)) !=
            (D3D11_FORMAT_SUPPORT_BACK_BUFFER_CAST | D3D11_FORMAT_SUPPORT_RENDER_TARGET)) {
        std::fprintf(stderr, "FAIL: test device lacks RGBA readback support\n"); return 4;
    }
    auto begin = [&](const Color& c) { renderer.BeginFrame(c); };
    auto pixels = [&]() { return CopyBackBuffer(swapChain.Get(), device.Get(), context.Get()); };
    auto flush = [&]() { RendererTestAccess::Flush(renderer); };
    auto readAndPresent = [&]() -> Pixels {
        flush();
        Pixels result = pixels();
        renderer.EndFrame();
        return result;
    };
    const Color black{ 0, 0, 0, 1 }, red{ 1, 0, 0, 1 }, green{ 0, 1, 0, 1 };
    // 1. An exact-capacity batch submits once. Frames always restart at the first
    // vertex, so stale geometry or stats cannot leak into the next frame.
    begin(black);
    for (size_t i = 0; i < kMaxQuads; ++i) {
        renderer.DrawRect((float)((i % 50) * 2), (float)((i / 50) * 2), 1.0f, 1.0f, red);
    }
    Pixels frame = readAndPresent();
    ok = CheckCounts(renderer, 1, (uint32_t)kMaxQuads * 2, 0, 0, "one full batch") && ok;
    ok = CheckPixel(frame, 0, 0, 255, 0, 0, "first frame full batch") && ok;
    ok = CheckPixel(frame, 98, 38, 255, 0, 0, "last quad of full batch") && ok;
    ok = CheckPixel(frame, 100, 40, 0, 0, 0, "no excess quad") && ok;
    begin(black);
    ok = CheckCounts(renderer, 0, 0, 0, 0, "new frame clears counters") && ok;
    renderer.DrawRect(10, 20, 12, 8, green);
    frame = readAndPresent();
    ok = CheckCounts(renderer, 1, 2, 0, 0, "small rectangle after full batch") && ok;
    ok = CheckPixel(frame, 14, 23, 0, 255, 0, "small rectangle visible") && ok;
    ok = CheckPixel(frame, 0, 0, 0, 0, 0, "no retained full batch") && ok;
    // 2. Full-batch reuse keeps the fixed GPU buffer; geometry spills into a
    // second batch, and the next frame cannot upload old vertices.
    begin(black);
    renderer.DrawRect(0, 0, 6, 6, red);
    for (int i = 0; i < kGrow; ++i)
        renderer.DrawRectCentered(16.0f + (float)(i % 65) * 2.0f, 10.0f + (float)(i / 65) * 5.0f, 2.0f, 2.0f, green);
    Pixels grown = readAndPresent();
    ok = CheckCounts(renderer, 2, (uint32_t)(kGrow + 1) * 2, 0, 1, "batched rectangle reuse") && ok;
    ok = CheckRegion(grown, 0, 0, 6, 6, 255, 0, 0, "first batch preserved before overflow") && ok;
    ok = CheckPixel(grown, 64, 85, 0, 255, 0, "second batch first quad") && ok;
    ok = CheckPixel(grown, 16 + ((kGrow - 1) % 65) * 2.0f, 10 + ((kGrow - 1) / 65) * 5.0f, 0, 255, 0, "second batch last quad") && ok;
    ok = CheckPixel(grown, 16 + ((kGrow - 1) % 65) * 2.0f + 4, 10 + ((kGrow - 1) / 65) * 5.0f, 0, 0, 0, "batch preserves trailing area") && ok;
    begin(black);
    renderer.DrawRect(8, 8, 4, 4, green);
    Pixels reusedFrame = readAndPresent();
    ok = CheckCounts(renderer, 1, 2, 0, 0, "buffer reused after overflow") && ok;
    ok = CheckPixel(reusedFrame, 9, 9, 0, 255, 0, "reused buffer quad") && ok;
    ok = CheckPixel(reusedFrame, 21, 21, 0, 0, 0, "reused buffer has no old frame data") && ok;
    // 3. A single DrawTexturedRects call larger than the current capacity grows
    // once, writes all quads, and does not need another allocation on next frame.
    begin(black);
    std::vector<float> quads((size_t)kLargeGrow * 8);
    for (int i = 0; i < kLargeGrow; ++i) {
        const float data[8] = { (float)(i % 50) * 2, (float)(i / 50) * 2, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f };
        std::memcpy(quads.data() + (size_t)i * 8, data, sizeof(data));
    }
    renderer.DrawTexturedRects(quads.data(), kLargeGrow, red, lightfeather::RendererTestAccess::White(renderer));
    Pixels large = readAndPresent();
    ok = CheckCounts(renderer, 1, (uint32_t)kLargeGrow * 2, 1, 0, "one over-capacity textured batch") && ok;
    ok = CheckPixel(large, 0, 0, 255, 0, 0, "large batch first quad") && ok;
    ok = CheckPixel(large, 98, 90, 255, 0, 0, "large batch last quad") && ok;
    begin(black);
    renderer.DrawTexturedRects(quads.data(), kLargeGrow, red, RendererTestAccess::White(renderer));
    flush();
    ok = CheckCounts(renderer, 1, (uint32_t)kLargeGrow * 2, 0, 0, "large buffer reused on next frame") && ok;
    renderer.DrawRect(1, 1, 2, 2, green);
    renderer.EndFrame();
    // 4. Overflow splits one frame into two ordered batches without realloc.
    begin(black);
    renderer.DrawRect(0, 0, 8, 8, red);
    for (int i = 0; i < kOverflowGrow; ++i)
        renderer.DrawRect(12.0f + (float)(i % 50) * 0.05f, 10.0f, 1.0f, 1.0f, green);
    const Pixels overflow = readAndPresent();
    ok = CheckCounts(renderer, 2, 2 * (uint32_t)(kOverflowGrow + 1), 0, 1, "overflow keeps grown capacity") && ok;
    ok = CheckPixel(overflow, 1, 1, 255, 0, 0, "first batch retained before overflow") && ok;
    ok = CheckPixel(overflow, 12, 10, 0, 255, 0, "quad after overflow") && ok;
    // 5. Clip and texture transitions flush only when required.
    begin(black);
    renderer.PushClipRect(10.0f, 10.0f, 15.0f, 15.0f);
    renderer.DrawRect(0.0f, 0.0f, 30.0f, 30.0f, red);
    renderer.PopClipRect();
    renderer.DrawRect(2.0f, 2.0f, 4.0f, 4.0f, green);
    const Pixels clipped = readAndPresent();
    ok = CheckCounts(renderer, 2, 4, 0, 0, "clip splits batches") && ok;
    ok = CheckPixel(clipped, 11, 11, 255, 0, 0, "inside clipped red") && ok;
    ok = CheckPixel(clipped, 7, 7, 0, 0, 0, "outside clip rejects red") && ok;
    ok = CheckPixel(clipped, 3, 3, 0, 255, 0, "green drawn after clip") && ok;
    ok = CheckPixel(clipped, 24, 24, 255, 0, 0, "clip reaches right edge") && ok;
    ok = CheckPixel(clipped, 26, 24, 0, 0, 0, "clip rejects right edge") && ok;
    std::array<uint8_t, 4 * 4 * 4> pixels4{};
    pixels4.fill(255);
    const Renderer::TextureId tex = renderer.CreateTexture(pixels4.data(), 4, 4);
    begin(black);
    renderer.DrawRect(0, 0, 3, 3, red);
    renderer.DrawTexturedRect(6, 6, 3, 3, 0, 0, 1, 1, green, tex);
    renderer.DrawRect(12, 12, 3, 3, red);
    const Pixels varied = readAndPresent();
    ok = CheckCounts(renderer, 3, 6, 0, 0, "texture switch draws all quads") && ok;
    ok = CheckPixel(varied, 1, 1, 255, 0, 0, "rect before texture") && ok;
    ok = CheckPixel(varied, 7, 7, 0, 255, 0, "textured tint uses green") && ok;
    ok = CheckPixel(varied, 7, 1, 0, 0, 0, "textured does not extend") && ok;
    ok = CheckPixel(varied, 13, 13, 255, 0, 0, "rect after texture") && ok;
    // 6. Mid-frame resize rebinds 2D state immediately. Pending NDC vertices are
    // not dropped and stretch to the new viewport; subsequent draws use its size.
    begin(black);
    renderer.DrawRect(0.0f, 0.0f, (float)kWidth, (float)kHeight, red);
    ok = renderer.OnResize(200, 120) && ok;
    const Pixels resized = readAndPresent();
    ok = CheckPixel(resized, 159, 95, 255, 0, 0, "resized frame preserves pending batch") && ok;
    ok = CheckPixel(resized, 199, 119, 255, 0, 0, "pending NDC quad spans resized viewport") && ok;
    begin(black);
    renderer.DrawRect(0.0f, 0.0f, 200.0f, 120.0f, green);
    const Pixels resized2 = readAndPresent();
    ok = CheckPixel(resized2, 199, 119, 0, 255, 0, "draws use the new client size") && ok;
    renderer.OnResize(kWidth, kHeight);
    begin(black);
    renderer.DrawRect(1, 1, 2, 2, green);
    const Pixels reverted = readAndPresent();
    ok = CheckPixel(reverted, 1, 1, 0, 255, 0, "frame after second resize") && ok;
    ok = !renderer.OnResize(0, 100) && ok;
    begin(black);
    renderer.DrawRect(1, 1, 2, 2, green);
    const Pixels invalidResize = readAndPresent();
    ok = CheckPixel(invalidResize, 1, 1, 0, 255, 0, "invalid resize keeps drawing intact") && ok;
    // 7. 64k separate calls reuse the grown buffer without post-init growth.
    begin(black);
    const std::array<float, 8> one{ 8, 9, 4, 5, 0, 0, 1, 1 };
    for (int i = 0; i < 64000; ++i)
        renderer.DrawTexturedRects(one.data(), 1, red, RendererTestAccess::White(renderer));
    const Pixels bulk = readAndPresent();
    // The one-call growth above created 12014 quads of capacity. 64000 calls
    // therefore take six batches (five bounded overflows) and zero new buffers.
    ok = CheckCounts(renderer, 6, 128000, 0, 5, "bulk reuses grown buffer without realloc") && ok;
    ok = CheckPixel(bulk, 8, 9, 255, 0, 0, "bulk first pixel") && ok;
    // 8. Reinitialization leaves no stale buffer or growth counter.
    renderer.Shutdown();
    device.Reset(); context.Reset(); swapChain.Reset();
    ok = !renderer.IsReady() && renderer.Stats().drawCalls == 0 &&
         RendererTestAccess::VertexCapacity(renderer) == 0 && ok;
    if (!renderer.Initialize(window.hwnd, kWidth, kHeight)) ok = false;
    renderer.SetVSync(false);
    if (!GetRendererNative(renderer, device, context, swapChain)) ok = false;
    begin(black);
    renderer.DrawRect(3, 3, 4, 4, red);
    const Pixels fresh = readAndPresent();
    ok = CheckCounts(renderer, 1, 2, 0, 0, "fresh renderer after Shutdown") && ok;
    ok = CheckPixel(fresh, 4, 4, 255, 0, 0, "fresh renderer draws") && ok;
    std::printf("Renderer batch device checks: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 5;
}
