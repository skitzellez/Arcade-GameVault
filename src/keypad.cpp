// Copyright (c) 2026 Skitzelles - part of Game Vault's arcade loader, GPL-3.0.
// The on-screen keypad, for cabinets with a dashboard keypad (Batman's missile disarm codes, its leaderboard keys).
// A game's I/O stand-in turns it on (gvio.dll GvKeypad, libusb0_rio.cpp) and asks it which key is held.
//   Tap View: the keypad opens on the right of the picture (and closes again). D-pad: move. A: press the key
//   (held as long as A is). B: close. While it is open the game gets no buttons (sticks and triggers still go).
//   Hold View + a button: a key straight away (A 1, B 2, X 3, Y 4, D-pad up 5 / right 6 / down 7 / left 8, LB 9,
//   RB 0, L3 *, R3 #), with no keypad shown.
// Drawn into the game's back buffer just before it is shown (window_xbox.cpp H_Present), from a picture made on
// the CPU (only when it changes) and copied in with UpdateSubresource: no shaders, no state of the game's touched.
#include "peload.h"
#include "keypad_font.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <atomic>
#include <cmath>
#include <mutex>
#include <vector>

namespace arcade {
namespace {
enum : uint16_t { kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kStart = 0x10, kBack = 0x20, kLThumb = 0x40, kRThumb = 0x80,
                  kLB = 0x100, kRB = 0x200, kA = 0x1000, kB = 0x2000, kX = 0x4000, kY = 0x8000 };
// grid place (row by row: 1 2 3 / 4 5 6 / 7 8 9 / * 0 #) -> the board's key number (10 '*', 11 '#', 15 none)
const int kCode[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0, 11};
std::atomic<bool> g_on{false}, g_open{false};
std::atomic<int> g_cur{4};      // the key the cursor is on (starts on 5, the middle)
std::atomic<int> g_down{-1};    // the grid key being pressed now (A held), for the picture
std::atomic<int> g_key{15};     // what the board reports
}  // namespace

bool KeypadOn() { return g_on; }
int KeypadKey() { return g_key; }
void KeypadEnable() {
    if (!g_on.exchange(true)) Log("keypad: on (tap View for the on-screen keypad, or hold View + a button)");
}

// the pad as the game will see it: the keypad takes its buttons while it is open or View is held
void KeypadFilter(uint16_t& buttons) {
    if (!g_on) return;
    static uint16_t prev = 0;
    static bool viewUsed = false;   // View did something else while held (a key, closing): its release does not open
    uint16_t b = buttons, pressed = b & ~prev, released = prev & ~b;
    prev = b;
    int key = 15;
    if (g_open) {
        int cur = g_cur;
        if (pressed & kUp) cur = cur >= 3 ? cur - 3 : cur + 9;
        if (pressed & kDown) cur = cur < 9 ? cur + 3 : cur - 9;
        if (pressed & kLeft) cur = cur % 3 ? cur - 1 : cur + 2;
        if (pressed & kRight) cur = cur % 3 != 2 ? cur + 1 : cur - 2;
        g_cur = cur;
        if (pressed & (kB | kBack)) {
            g_open = false;
            if (pressed & kBack) viewUsed = true;
            Log("keypad: closed");
        } else if (b & kA) {
            key = kCode[cur];
        }
        g_down = key != 15 ? cur : -1;
        buttons = 0;
    } else {
        g_down = -1;
        if (pressed & kBack) viewUsed = false;
        if (b & kBack) {
            static const struct { uint16_t bit; int key; } kChord[] = {
                {kA, 1}, {kB, 2}, {kX, 3}, {kY, 4}, {kUp, 5}, {kRight, 6}, {kDown, 7}, {kLeft, 8},
                {kLB, 9}, {kRB, 0}, {kLThumb, 10}, {kRThumb, 11}};
            for (auto& c : kChord)
                if (b & c.bit) { key = c.key, viewUsed = true; break; }
            buttons = 0;
        } else if ((released & kBack) && !viewUsed) {
            g_open = true;
            Log("keypad: open");
        }
    }
    if (key != g_key.exchange(key) && key != 15) Log("keypad: key %d", key);
}

// --- the picture -----------------------------------------------------------------------------------------------
namespace {
const int kPW = 420, kPH = 650;                  // the panel at 1080 lines (scaled to the screen's)
const int kKeyW = 112, kKeyH = 102, kGap = 16, kGridX = (kPW - 3 * kKeyW - 2 * kGap) / 2, kGridY = 96;
struct Canvas {
    int w, h;
    float s;   // pixels per panel unit
    std::vector<float> rgb;
    void Px(int x, int y, float r, float g, float b, float a) {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
        float* p = &rgb[(size_t(y) * w + x) * 3];
        p[0] += (r - p[0]) * a, p[1] += (g - p[1]) * a, p[2] += (b - p[2]) * a;
    }
    // a rounded rectangle in panel units, edges smoothed
    void RRect(float x, float y, float rw, float rh, float rad, uint32_t c, float alpha = 1.f) {
        float r = (c >> 16 & 255) / 255.f, g = (c >> 8 & 255) / 255.f, b = (c & 255) / 255.f;
        int x0 = int(floorf(x * s)), y0 = int(floorf(y * s)), x1 = int(ceilf((x + rw) * s)), y1 = int(ceilf((y + rh) * s));
        float R = rad * s, cx0 = x * s + R, cy0 = y * s + R, cx1 = (x + rw) * s - R, cy1 = (y + rh) * s - R;
        for (int py = y0; py < y1; py++)
            for (int px = x0; px < x1; px++) {
                float fx = px + 0.5f, fy = py + 0.5f;
                float dx = fx < cx0 ? cx0 - fx : fx > cx1 ? fx - cx1 : 0, dy = fy < cy0 ? cy0 - fy : fy > cy1 ? fy - cy1 : 0;
                float edge = (dx || dy) ? R - sqrtf(dx * dx + dy * dy) : fminf(fminf(fx - x * s, (x + rw) * s - fx), fminf(fy - y * s, (y + rh) * s - fy));
                float cov = fminf(fmaxf(edge + 0.5f, 0.f), 1.f);
                Px(px, py, r, g, b, cov * alpha);
            }
    }
    // a text mask centred on (cx, cy) in panel units, at its own size times the screen's scale
    void Text(const kpfont::Mask& m, float cx, float cy, uint32_t c) {
        float r = (c >> 16 & 255) / 255.f, g = (c >> 8 & 255) / 255.f, b = (c & 255) / 255.f;
        float mw = m.w * s, mh = m.h * s, ox = cx * s - mw / 2, oy = cy * s - mh / 2;
        for (int py = int(oy); py < int(oy + mh) + 1; py++)
            for (int px = int(ox); px < int(ox + mw) + 1; px++) {
                float u = (px + 0.5f - ox) / s - 0.5f, v = (py + 0.5f - oy) / s - 0.5f;   // bilinear
                int iu = int(floorf(u)), iv = int(floorf(v));
                float fu = u - iu, fv = v - iv, a = 0;
                for (int k = 0; k < 4; k++) {
                    int x = iu + (k & 1), y = iv + (k >> 1);
                    if (x < 0 || y < 0 || x >= m.w || y >= m.h) continue;
                    a += m.a[y * m.w + x] / 255.f * ((k & 1) ? fu : 1 - fu) * ((k >> 1) ? fv : 1 - fv);
                }
                Px(px, py, r, g, b, a);
            }
    }
};
void Paint(Canvas& c, int cur, int down) {
    c.rgb.assign(size_t(c.w) * c.h * 3, 0.f);
    c.RRect(0, 0, kPW, kPH, 0, 0xC8102E);                 // the cabinet keypad's red rim
    c.RRect(4, 4, kPW - 8, kPH - 8, 0, 0x121418);         // panel
    c.Text(kpfont::title, kPW / 2.f, 50, 0xE6E6EA);
    c.RRect(kGridX, 80, kPW - 2 * kGridX, 2, 1, 0x2C3036);
    for (int i = 0; i < 12; i++) {
        float x = kGridX + (i % 3) * (kKeyW + kGap), y = kGridY + (i / 3) * (kKeyH + kGap);
        bool sel = i == cur, pressed = i == down;
        if (sel) c.RRect(x - 6, y - 6, kKeyW + 12, kKeyH + 12, 20, 0xF5D21F, 0.35f);    // glow
        c.RRect(x, y, kKeyW, kKeyH, 14, sel ? (pressed ? 0xFFF3A6 : 0xF5D21F) : 0x6A6F77);   // rim
        c.RRect(x + 2, y + 2, kKeyW - 4, kKeyH - 4, 12, sel ? (pressed ? 0xFFF3A6 : 0xF5D21F) : 0x3A3E45);
        if (!sel) c.RRect(x + 2, y + 2, kKeyW - 4, (kKeyH - 4) / 2.f, 12, 0x4A4F57, 0.45f);   // top light
        c.Text(*kpfont::keys[i], x + kKeyW / 2.f, y + kKeyH / 2.f + 1, sel ? 0x15171A : 0xEDEDED);
    }
    float hy = kPH - 44;   // hints: (A) Press   (B) Close
    c.RRect(54, hy - 17, 34, 34, 17, 0x107C10);
    c.Text(kpfont::btnA, 71, hy, 0xFFFFFF);
    c.Text(kpfont::press, 136, hy, 0xC9CCD1);
    c.RRect(230, hy - 17, 34, 34, 17, 0xBE1E2D);
    c.Text(kpfont::btnB, 247, hy, 0xFFFFFF);
    c.Text(kpfont::close, 312, hy, 0xC9CCD1);
}
}  // namespace

void KeypadDraw(void* swapChain) {
    if (!g_on || !g_open || !swapChain) return;
    IDXGISwapChain* sc = (IDXGISwapChain*)swapChain;
    ID3D11Texture2D* back = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) return;
    D3D11_TEXTURE2D_DESC d;
    back->GetDesc(&d);
    bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM;
    bool rgba = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
    if ((!bgra && !rgba) || d.SampleDesc.Count != 1 || d.Height < 240) {
        static bool told = false;
        if (!told) told = true, Log("keypad: not drawn on this screen (format %d, %u samples)", (int)d.Format, d.SampleDesc.Count);
        back->Release();
        return;
    }
    float s = d.Height / 1080.f;
    int pw = int(ceilf(kPW * s)), ph = int(ceilf(kPH * s));
    static std::vector<uint32_t> pix;
    static int lastCur = -2, lastDown = -2, lastW = 0, lastH = 0;
    static bool lastBgra = false;
    int cur = g_cur, down = g_down;
    if (cur != lastCur || down != lastDown || pw != lastW || ph != lastH || bgra != lastBgra) {
        Canvas c{pw, ph, s, {}};
        Paint(c, cur, down);
        pix.resize(size_t(pw) * ph);
        for (size_t i = 0; i < pix.size(); i++) {
            auto q = [](float v) { return (uint32_t)(fminf(fmaxf(v, 0.f), 1.f) * 255.f + 0.5f); };
            uint32_t r = q(c.rgb[i * 3]), g = q(c.rgb[i * 3 + 1]), b = q(c.rgb[i * 3 + 2]);
            pix[i] = 0xFF000000u | (bgra ? (r << 16 | g << 8 | b) : (b << 16 | g << 8 | r));
        }
        lastCur = cur, lastDown = down, lastW = pw, lastH = ph, lastBgra = bgra;
    }
    int x0 = int(d.Width) - pw - int(60 * s), y0 = (int(d.Height) - ph) / 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 + pw <= (int)d.Width && y0 + ph <= (int)d.Height) {
        ID3D11Device* dev = nullptr;
        back->GetDevice(&dev);
        ID3D11DeviceContext* ctx = nullptr;
        if (dev) dev->GetImmediateContext(&ctx);
        if (ctx) {
            D3D11_BOX box = {(UINT)x0, (UINT)y0, 0, (UINT)(x0 + pw), (UINT)(y0 + ph), 1};
            ctx->UpdateSubresource(back, 0, &box, pix.data(), pw * 4, 0);
            ctx->Release();
        }
        if (dev) dev->Release();
    }
    back->Release();
}
}  // namespace arcade
