// Window pictures and eligibility checks.
#include "genie.h"
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <math.h>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 2
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

std::wstring WindowTitle(HWND h) {
    wchar_t b[256];
    int n = GetWindowTextW(h, b, 256);
    return std::wstring(b, n > 0 ? n : 0);
}

std::wstring WindowClass(HWND h) {
    wchar_t b[256];
    int n = GetClassNameW(h, b, 256);
    return std::wstring(b, n > 0 ? n : 0);
}

RECT VisibleBounds(HWND h) {
    RECT r{};
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && r.right > r.left && r.bottom > r.top)
        return r;
    GetWindowRect(h, &r);
    return r;
}

// null = process can't be opened (protected / higher integrity)
static int ProcessElevated(DWORD pid) {
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return -1;
    int result = -1;
    HANDLE tok;
    if (OpenProcessToken(hp, TOKEN_QUERY, &tok)) {
        TOKEN_ELEVATION e{};
        DWORD len;
        if (GetTokenInformation(tok, TokenElevation, &e, sizeof(e), &len)) result = e.TokenIsElevated ? 1 : 0;
        CloseHandle(tok);
    }
    CloseHandle(hp);
    return result;
}

static bool SelfElevated() {
    static int v = -2;
    if (v == -2) v = ProcessElevated(GetCurrentProcessId());
    return v == 1;
}

bool IsEligible(HWND h, bool requireVisible, std::wstring* why, bool ignoreCloak) {
    auto fail = [&](const wchar_t* r) { if (why) *why = r; return false; };
    if (!h || !IsWindow(h)) return fail(L"gone");
    if (GetAncestor(h, GA_ROOT) != h) return fail(L"not top-level");
    LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE), ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (st & WS_CHILD) return fail(L"child");
    if (ex & WS_EX_TOOLWINDOW) return fail(L"tool window");
    if (requireVisible && !IsWindowVisible(h)) return fail(L"invisible");
    if (!ignoreCloak) {
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return fail(L"cloaked");
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return fail(L"own process");
    if (!SelfElevated()) {
        int e = ProcessElevated(pid);
        if (e != 0) return fail(e == 1 ? L"elevated" : L"protected process");
    }
    std::wstring cls = WindowClass(h);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd")
        return fail(L"shell");
    return true;
}

// ---------------------------------------------------------------- pixel helpers

// Draws into a top-down 32-bit DIB of w x h and copies the (cx,cy,cw,ch) part, alpha forced to 255
// (GDI leaves alpha undefined).
static bool RenderToBuffer(int w, int h, const std::function<bool(HDC)>& draw, int cx, int cy, int cw, int ch,
                           std::vector<uint8_t>& out) {
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (!mem) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { DeleteDC(mem); return false; }
    HGDIOBJ old = SelectObject(mem, dib);
    bool ok = draw(mem);
    if (ok) {
        GdiFlush();
        out.resize((size_t)cw * ch * 4);
        for (int y = 0; y < ch; y++) {
            const uint32_t* s = (const uint32_t*)bits + (size_t)(y + cy) * w + cx;
            uint32_t* d = (uint32_t*)out.data() + (size_t)y * cw;
            for (int x = 0; x < cw; x++) d[x] = s[x] | 0xFF000000u;
        }
    }
    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    return ok;
}

// PrintWindow returns all black for windows it can't render (e.g. some games).
static bool LooksBlank(const std::vector<uint8_t>& px) {
    size_t n = px.size() / 4, step = n / 2048 + 1;
    for (size_t i = 0; i < n; i += step)
        if ((px[i * 4] | px[i * 4 + 1] | px[i * 4 + 2]) > 8) return false;
    return true;
}

// Windows 11 rounds normal (not maximized) windows: cut the corners out, premultiplied.
static void RoundCorners(std::vector<uint8_t>& px, int w, int h, double r) {
    int ri = (int)ceil(r);
    if (ri * 2 > w || ri * 2 > h) return;
    auto scale = [&](int x, int y, double a) {
        uint8_t* p = px.data() + ((size_t)y * w + x) * 4;
        p[0] = (uint8_t)(p[0] * a); p[1] = (uint8_t)(p[1] * a); p[2] = (uint8_t)(p[2] * a); p[3] = (uint8_t)(255 * a);
    };
    for (int y = 0; y < ri; y++)
        for (int x = 0; x < ri; x++) {
            double dx = r - (x + 0.5), dy = r - (y + 0.5);
            double a = r - sqrt(dx * dx + dy * dy) + 0.5;
            a = a < 0 ? 0 : a > 1 ? 1 : a;
            if (a >= 1) continue;
            scale(x, y, a); scale(w - 1 - x, y, a); scale(x, h - 1 - y, a); scale(w - 1 - x, h - 1 - y, a);
        }
}

static double MonitorScale(const RECT& r) {
    HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    UINT dx = 96, dy = 96;
    GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy);
    return dx / 96.0;
}

static bool Win11() {
    static int v = -1;
    if (v < 0) {
        OSVERSIONINFOEXW o{sizeof(o)};
        typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOEXW*);
        auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        v = (fn && fn(&o) == 0 && o.dwBuildNumber >= 22000) ? 1 : 0;
    }
    return v == 1;
}

// ---------------------------------------------------------------- captures

// Does a visible window above `h` overlap `r`? (It would end up in a screen copy.)
struct CoverCheck { HWND target; RECT r; std::wstring found; };
static BOOL CALLBACK CoverProc(HWND w, LPARAM lp) {
    auto* c = (CoverCheck*)lp;
    if (w == c->target) return FALSE; // everything above has been checked
    if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    std::wstring cls = WindowClass(w);
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if ((ex & WS_EX_TRANSPARENT) && cls != L"GenieWinOverlay") return TRUE; // click-through overlays are usually empty
    RECT b = VisibleBounds(w);
    if (b.right <= b.left || b.bottom <= b.top) return TRUE;
    if (b.left < c->r.right && b.right > c->r.left && b.top < c->r.bottom && b.bottom > c->r.top) {
        c->found = L"covered by [" + cls + L"] '" + WindowTitle(w) + L"'";
        return FALSE;
    }
    return TRUE;
}

bool CaptureFromScreen(HWND h, Picture& out, std::wstring* why) {
    auto fail = [&](const std::wstring& r) { if (why) *why = r; return false; };
    if (!IsWindow(h) || IsIconic(h) || !IsWindowVisible(h)) return fail(L"not visible");
    RECT v = VisibleBounds(h);
    int w = v.right - v.left, hh = v.bottom - v.top;
    if (w < 40 || hh < 30) return fail(L"too small");
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (v.left < vx || v.top < vy || v.right > vx + vw || v.bottom > vy + vh) return fail(L"partly off-screen");
    CoverCheck cc{h, v, L""};
    EnumWindows(CoverProc, (LPARAM)&cc);
    if (!cc.found.empty()) return fail(cc.found);

    HDC screen = GetDC(nullptr);
    bool ok = RenderToBuffer(w, hh, [&](HDC mem) { return BitBlt(mem, 0, 0, w, hh, screen, v.left, v.top, SRCCOPY | CAPTUREBLT) != 0; },
                             0, 0, w, hh, out.px);
    ReleaseDC(nullptr, screen);
    if (!ok) return fail(L"screen copy failed");
    if (!IsZoomed(h) && Win11()) RoundCorners(out.px, w, hh, 8.0 * MonitorScale(v));
    out.w = w; out.h = hh; out.bounds = v; out.exact = true; out.taken = GetTickCount64();
    return true;
}

bool CapturePrintWindow(HWND h, Picture& out) {
    if (!IsWindow(h) || IsIconic(h) || !IsWindowVisible(h)) return false;
    RECT wr;
    if (!GetWindowRect(h, &wr)) return false;
    int w = wr.right - wr.left, hh = wr.bottom - wr.top;
    if (w < 40 || hh < 30 || w > 8192 || hh > 8192) return false;
    RECT v = VisibleBounds(h);
    int cx = v.left - wr.left > 0 ? v.left - wr.left : 0, cy = v.top - wr.top > 0 ? v.top - wr.top : 0;
    int cw = v.right - v.left < w - cx ? v.right - v.left : w - cx;
    int ch = v.bottom - v.top < hh - cy ? v.bottom - v.top : hh - cy;
    if (cw < 40 || ch < 30) return false;
    if (!RenderToBuffer(w, hh, [&](HDC mem) { return PrintWindow(h, mem, PW_RENDERFULLCONTENT) != 0; }, cx, cy, cw, ch, out.px))
        return false;
    if (LooksBlank(out.px)) return false;
    if (!IsZoomed(h) && Win11()) RoundCorners(out.px, cw, ch, 8.0 * MonitorScale(v));
    out.w = cw; out.h = ch; out.bounds = v; out.exact = false; out.taken = GetTickCount64();
    return true;
}
