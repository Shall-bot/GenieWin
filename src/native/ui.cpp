// Small dark dialog (dark, no red accents): title, text, status line, buttons.
// Used for install / update / uninstall and the first-run note. Pure GDI, DPI-aware.
#include "genie.h"
#include <dwmapi.h>
#include <windowsx.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

namespace {
const COLORREF kBg = RGB(0x1E, 0x21, 0x2B), kFg = RGB(0xEC, 0xEE, 0xF4), kDim = RGB(0xA4, 0xAB, 0xBD);
const COLORREF kAccent = RGB(0x8F, 0xB4, 0xFF), kPrimary = RGB(0x3A, 0x55, 0x8C), kPrimaryHot = RGB(0x46, 0x66, 0xA6);
const COLORREF kSecondary = RGB(0x2E, 0x32, 0x40), kSecondaryHot = RGB(0x3A, 0x3F, 0x50);
}

struct DialogImpl {
    HWND hwnd = nullptr;
    std::wstring title, body, status;
    std::vector<std::wstring> buttons;
    std::vector<RECT> btnRects;
    int hot = -1, primary = 0;
    bool closed = false;
    std::function<void(int)> onClick;
    HFONT fTitle = nullptr, fBody = nullptr, fSmall = nullptr;
    UINT dpi = 96;

    int S(int v) const { return MulDiv(v, dpi, 96); }

    void MakeFonts() {
        if (fTitle) { DeleteObject(fTitle); DeleteObject(fBody); DeleteObject(fSmall); }
        fTitle = CreateFontW(-S(20), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        fBody = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        fSmall = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    }

    // Lays out text and buttons; returns the needed client height.
    int Layout(HDC dc, bool apply) {
        int w = S(480), pad = S(24), x = pad, inner = w - 2 * pad, y = pad;
        RECT r{x, y, x + inner, y};
        SelectObject(dc, fTitle);
        DrawTextW(dc, title.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK);
        y = r.bottom + S(10);
        r = {x, y, x + inner, y};
        SelectObject(dc, fBody);
        DrawTextW(dc, body.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK);
        y = r.bottom;
        if (!status.empty()) {
            r = {x, y + S(12), x + inner, y + S(12)};
            SelectObject(dc, fSmall);
            DrawTextW(dc, status.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK);
            y = r.bottom;
        }
        y += S(20);
        if (apply) {
            btnRects.assign(buttons.size(), RECT{});
            int bx = x + inner, bh = S(34);
            SelectObject(dc, fBody);
            for (int i = (int)buttons.size() - 1; i >= 0; i--) {
                SIZE sz;
                GetTextExtentPoint32W(dc, buttons[i].c_str(), (int)buttons[i].size(), &sz);
                int bw = sz.cx + S(32);
                btnRects[i] = {bx - bw, y, bx, y + bh};
                bx -= bw + S(8);
            }
        }
        return y + (buttons.empty() ? 0 : S(34)) + pad;
    }

    void Resize() {
        HDC dc = GetDC(hwnd);
        int h = Layout(dc, true);
        ReleaseDC(hwnd, dc);
        RECT wr;
        GetWindowRect(hwnd, &wr);
        int w = S(480);
        if (wr.right - wr.left != w || wr.bottom - wr.top != h) {
            int cx = (wr.left + wr.right) / 2, cy = (wr.top + wr.bottom) / 2;
            SetWindowPos(hwnd, nullptr, cx - w / 2, cy - h / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    void Paint(HDC dc) {
        RECT cr;
        GetClientRect(hwnd, &cr);
        HBRUSH bg = CreateSolidBrush(kBg);
        FillRect(dc, &cr, bg);
        DeleteObject(bg);
        SetBkMode(dc, TRANSPARENT);
        int pad = S(24), x = pad, inner = cr.right - 2 * pad, y = pad;
        RECT r{x, y, x + inner, y};
        SelectObject(dc, fTitle);
        SetTextColor(dc, kFg);
        DrawTextW(dc, title.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK);
        DrawTextW(dc, title.c_str(), -1, &r, DT_WORDBREAK);
        y = r.bottom + S(10);
        r = {x, y, x + inner, y};
        SelectObject(dc, fBody);
        SetTextColor(dc, kDim);
        DrawTextW(dc, body.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK);
        DrawTextW(dc, body.c_str(), -1, &r, DT_WORDBREAK);
        y = r.bottom;
        if (!status.empty()) {
            r = {x, y + S(12), x + inner, y + S(12)};
            SelectObject(dc, fSmall);
            SetTextColor(dc, kAccent);
            DrawTextW(dc, status.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK);
            DrawTextW(dc, status.c_str(), -1, &r, DT_WORDBREAK);
        }
        SelectObject(dc, fBody);
        for (size_t i = 0; i < buttons.size() && i < btnRects.size(); i++) {
            bool isPrimary = (int)i == primary, isHot = (int)i == hot;
            HBRUSH b = CreateSolidBrush(isPrimary ? (isHot ? kPrimaryHot : kPrimary) : (isHot ? kSecondaryHot : kSecondary));
            HPEN p = CreatePen(PS_NULL, 0, 0);
            HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
            RECT br = btnRects[i];
            RoundRect(dc, br.left, br.top, br.right, br.bottom, S(10), S(10));
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(b);
            DeleteObject(p);
            SetTextColor(dc, isPrimary ? RGB(255, 255, 255) : kAccent);
            DrawTextW(dc, buttons[i].c_str(), -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    int HitButton(int x, int y) {
        for (size_t i = 0; i < btnRects.size(); i++) {
            POINT pt{x, y};
            if (PtInRect(&btnRects[i], pt)) return (int)i;
        }
        return -1;
    }

    static LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
        auto* d = (DialogImpl*)GetWindowLongPtrW(w, GWLP_USERDATA);
        if (m == WM_NCCREATE) {
            d = (DialogImpl*)((CREATESTRUCTW*)lp)->lpCreateParams;
            SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)d);
            d->hwnd = w;
        }
        if (!d) return DefWindowProcW(w, m, wp, lp);
        switch (m) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            RECT cr;
            GetClientRect(w, &cr);
            HDC mem = CreateCompatibleDC(dc); // double-buffered: no flicker
            HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
            HGDIOBJ old = SelectObject(mem, bmp);
            d->Paint(mem);
            BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(w, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_NCHITTEST: { // drag anywhere except on a button
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(w, &pt);
            return d->HitButton(pt.x, pt.y) >= 0 ? HTCLIENT : HTCAPTION;
        }
        case WM_MOUSEMOVE: {
            int h = d->HitButton(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (h != d->hot) { d->hot = h; InvalidateRect(w, nullptr, FALSE); }
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, w, 0};
            TrackMouseEvent(&t);
            return 0;
        }
        case WM_MOUSELEAVE: if (d->hot != -1) { d->hot = -1; InvalidateRect(w, nullptr, FALSE); } return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        case WM_LBUTTONUP: {
            int h = d->HitButton(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (h >= 0 && d->onClick) { auto cb = d->onClick; cb(h); } // a copy: the handler may replace the buttons
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) { DestroyWindow(w); return 0; }
            if (wp == VK_RETURN && !d->buttons.empty() && d->onClick) { auto cb = d->onClick; cb(d->primary); return 0; }
            break;
        case WM_DPICHANGED: d->dpi = HIWORD(wp); d->MakeFonts(); d->Resize(); return 0;
        case WM_DESTROY: d->closed = true; return 0;
        }
        return DefWindowProcW(w, m, wp, lp);
    }
};

Dialog::Dialog(const std::wstring& title, const std::wstring& body) : d(new DialogImpl()) {
    d->title = title;
    d->body = body;
}
Dialog::~Dialog() {
    if (d->hwnd && IsWindow(d->hwnd)) DestroyWindow(d->hwnd);
    if (d->fTitle) { DeleteObject(d->fTitle); DeleteObject(d->fBody); DeleteObject(d->fSmall); }
    delete d;
}

void Dialog::SetButtons(const std::vector<std::wstring>& buttons, int primary, std::function<void(int)> onClick) {
    d->buttons = buttons;
    d->primary = primary;
    d->onClick = std::move(onClick);
    d->hot = -1;
    if (d->hwnd) d->Resize();
}

void Dialog::SetStatus(const std::wstring& s) {
    d->status = s;
    if (d->hwnd) { d->Resize(); UpdateWindow(d->hwnd); }
}

void Dialog::SetBody(const std::wstring& s) {
    d->body = s;
    if (d->hwnd) d->Resize();
}

void Dialog::Close() { if (d->hwnd && IsWindow(d->hwnd)) DestroyWindow(d->hwnd); }

HWND Dialog::Hwnd() const { return d->hwnd; }

void Dialog::Show(bool inTaskbar) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = DialogImpl::Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"GenieWinDialog";
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    POINT pt;
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    d->hwnd = CreateWindowExW((inTaskbar ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW | WS_EX_TOPMOST), L"GenieWinDialog", L"GenieWin",
                              WS_POPUP | WS_SYSMENU, mi.rcWork.left, mi.rcWork.top, 100, 100, nullptr, nullptr,
                              GetModuleHandleW(nullptr), d);
    d->dpi = GetDpiForWindow(d->hwnd);
    d->MakeFonts();
    BOOL dark = TRUE;
    DwmSetWindowAttribute(d->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    int round = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(d->hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof(round));
    COLORREF border = RGB(0x40, 0x44, 0x54);
    DwmSetWindowAttribute(d->hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
    // centre on the monitor with the mouse
    HDC dc = GetDC(d->hwnd);
    int h = d->Layout(dc, true);
    ReleaseDC(d->hwnd, dc);
    int w = d->S(480);
    SetWindowPos(d->hwnd, nullptr, (mi.rcWork.left + mi.rcWork.right - w) / 2, (mi.rcWork.top + mi.rcWork.bottom - h) / 2, w, h,
                 SWP_NOZORDER);
    ShowWindow(d->hwnd, SW_SHOW);
    SetForegroundWindow(d->hwnd);
}

bool Dialog::IsOpen() const { return d->hwnd && !d->closed; }

void Dialog::RunModal() {
    MSG m;
    while (IsOpen() && GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
}
