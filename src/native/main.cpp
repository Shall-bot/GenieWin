// GenieWin native host: tray app, hook host, minimize / restore / launch flows.
#include "genie.h"
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <map>
#include <set>

HWND g_main;

namespace {
HINSTANCE g_inst;
Settings g_settings;
NOTIFYICONDATAW g_nid{};
UINT g_taskbarCreated;
HHOOK g_cbt, g_cwp;
HMODULE g_hookDll;
HWINEVENTHOOK g_winEvent;
bool g_enabled;
CRITICAL_SECTION g_logCs;

UINT MsgMinimize, MsgRestore, MsgDoMinimize, MsgUncloak, MsgOpen;
constexpr int kMaxConcurrent = 4;
constexpr UINT_PTR kTimerTick = 1, kTimerOpen = 2, kTimerFadeBase = 1000;

std::map<HWND, uint32_t> g_active;              // window -> running genie
std::map<HWND, ULONGLONG> g_cloaked;            // reappeared cloaked (hook), since when
struct PendingMin { HWND hwnd; int cmd; bool exact; };
std::map<uint32_t, PendingMin> g_pendingMin;     // genie id -> minimize waiting to happen
struct PendingOpen { HWND hwnd; ULONGLONG since; };
std::vector<PendingOpen> g_pendingOpen;
int g_tickCount;

bool ReducedMotion() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return !on;
}

bool SystemMinimizeAnimationOn() { return SystemMinimizeAnimationIsOn(); }

// "Turn it off for me": only that one Windows effect, only on click; uninstall turns it back on.
void TurnOffSystemAnimation() {
    if (SetSystemMinimizeAnimationOn(false)) {
        g_settings.turnedOffSystemAnimation = true;
        g_settings.Save();
        LogF(L"system minimize animation turned off (user clicked)");
    }
}

// ---------------------------------------------------------------- start with Windows (HKCU Run)
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
std::wstring ExePath() { wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH); return b; }
bool AutoStartEnabled() {
    wchar_t b[1024]; DWORD n = sizeof(b);
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"GenieWin", RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS;
}
void SetAutoStart(bool on) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring cmd = L"\"" + ExePath() + L"\"";
        RegSetValueExW(k, L"GenieWin", 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * 2));
    } else RegDeleteValueW(k, L"GenieWin");
    RegCloseKey(k);
    LogF(L"start with Windows: %s", on ? L"on" : L"off");
}
void RefreshAutoStart() { // follow the exe if GenieWin was moved
    wchar_t b[1024]; DWORD n = sizeof(b);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"GenieWin", RRF_RT_REG_SZ, nullptr, b, &n) != ERROR_SUCCESS) return;
    if (_wcsicmp(b, (L"\"" + ExePath() + L"\"").c_str()) != 0) SetAutoStart(true);
}

// ---------------------------------------------------------------- hook host
bool InstallHook() {
    if (g_cbt) return true;
    std::wstring src = ExeDir() + L"\\GenieHook.dll";
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &fa)) { LogF(L"hook: GenieHook.dll not found"); return false; }
    // Apps keep the hook DLL loaded for a while after we quit, which locks the file: load a copy
    // named after this build, so rebuilding never collides. (Never from AppData: browsers refuse it.)
    std::wstring dir = ExeDir() + L"\\hook";
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t name[96];
    swprintf(name, 96, L"\\GenieHook-%x-%x%08x.dll", fa.nFileSizeLow, fa.ftLastWriteTime.dwHighDateTime, fa.ftLastWriteTime.dwLowDateTime);
    std::wstring dll = dir + name;
    CopyFileW(src.c_str(), dll.c_str(), TRUE);
    WIN32_FIND_DATAW fd; // remove older copies (fails silently while still loaded somewhere)
    HANDLE f = FindFirstFileW((dir + L"\\GenieHook-*.dll").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do { std::wstring p = dir + L"\\" + fd.cFileName; if (_wcsicmp(p.c_str(), dll.c_str())) DeleteFileW(p.c_str()); } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    g_hookDll = LoadLibraryW(dll.c_str());
    if (!g_hookDll) { LogF(L"hook: LoadLibrary failed (%u)", GetLastError()); return false; }
    auto cbt = (HOOKPROC)GetProcAddress(g_hookDll, "CBTProc");
    auto cwp = (HOOKPROC)GetProcAddress(g_hookDll, "CallWndProc");
    if (!cbt || !cwp) { LogF(L"hook: exports missing"); return false; }
    g_cbt = SetWindowsHookExW(WH_CBT, cbt, g_hookDll, 0);
    g_cwp = SetWindowsHookExW(WH_CALLWNDPROC, cwp, g_hookDll, 0);
    if (!g_cbt || !g_cwp) { LogF(L"hook: SetWindowsHookEx failed (%u)", GetLastError()); return false; }
    LogF(L"hook: installed");
    return true;
}

void UninstallHook() {
    if (g_cbt) UnhookWindowsHookEx(g_cbt);
    if (g_cwp) UnhookWindowsHookEx(g_cwp);
    g_cbt = g_cwp = nullptr;
}

// ---------------------------------------------------------------- reveal / skip helpers
void Reveal(HWND h) {
    auto it = g_cloaked.find(h);
    if (it == g_cloaked.end()) return;
    g_cloaked.erase(it);
    DWORD_PTR r;
    SendMessageTimeoutW(h, MsgUncloak, 0, 0, SMTO_ABORTIFHUNG, 250, &r); // runs in the window's own process
}

void Skip(HWND h, const wchar_t* what, const std::wstring& why) {
    LogF(L"skip %s %p '%s' [%s]: %s", what, h, WindowTitle(h).c_str(), WindowClass(h).c_str(), why.c_str());
}

// ---------------------------------------------------------------- minimize (hook)
// The hook blocked the native minimize. Capture the still-visible window, put the genie over it,
// and minimize the window underneath only once the genie is on screen.
void HookMinimize(HWND h, int cmd) {
    Picture pic;
    std::wstring why;
    bool have = CaptureFromScreen(h, pic, &why) || CapturePrintWindow(h, pic) || CacheGet(h, pic);
    uint32_t id = 0;
    if (have) {
        std::wstring src;
        RECT tb = TaskbarLocate(h, pic.bounds, &src);
        LogF(L"minimize (hook) %p '%s' picture=%s -> %s", h, WindowTitle(h).c_str(),
             pic.exact ? L"screen" : (L"PrintWindow, " + why).c_str(), src.c_str());
        CacheStore(h, pic);
        // an inexact (PrintWindow) picture fades in over the window first
        id = AnimPlay(h, pic, pic.bounds, tb, -1, true, !pic.exact, GetTickCount(), 3);
    }
    if (id) {
        g_active[h] = id;
        g_pendingMin[id] = {h, cmd, pic.exact};
        return; // continues in WM_GENIE_FRAMES
    }
    LogF(L"minimize (hook) %p: no genie, minimizing normally", h);
    g_pendingMin[0] = {h, cmd, true};
    PostMessageW(g_main, WM_GENIE_FRAMES, 0, 0);
}

struct DoMinWork { uint32_t id; HWND h; int cmd; };
VOID CALLBACK DoMinimizeWork(PTP_CALLBACK_INSTANCE, PVOID ctx) {
    auto* w = (DoMinWork*)ctx;
    DWORD_PTR r = 0;
    LRESULT ok = SendMessageTimeoutW(w->h, MsgDoMinimize, w->cmd, 0, SMTO_ABORTIFHUNG, 1000, &r);
    PostMessageW(g_main, WM_GENIE_MINDONE, w->id, ok ? 1 : 0);
    delete w;
}
void DoMinimize(uint32_t id) {
    auto it = g_pendingMin.find(id);
    if (it == g_pendingMin.end()) return;
    auto* w = new DoMinWork{id, it->second.hwnd, it->second.cmd};
    if (!TrySubmitThreadpoolCallback(DoMinimizeWork, w, nullptr)) DoMinimizeWork(nullptr, w);
}

// ---------------------------------------------------------------- restore (WinEvent after the hook cloaked it)
void OnRestore(HWND h) {
    auto act = g_active.find(h);
    if (act != g_active.end()) { AnimReverse(act->second, +1); return; } // still minimizing: fly back out
    bool cloaked = g_cloaked.count(h) > 0;
    if (!cloaked) return; // not hooked (e.g. 32-bit app): Windows shows it normally
    std::wstring why;
    if (!IsEligible(h, false, &why, true)) { Reveal(h); Skip(h, L"restore", why); return; }
    if (ReducedMotion() || g_active.size() >= (size_t)kMaxConcurrent) { Reveal(h); return; }
    RECT now = VisibleBounds(h);
    Picture pic;
    const wchar_t* from = L"cached";
    if (!CacheGet(h, pic)) { from = L"captured now"; if (!CapturePrintWindow(h, pic)) { Reveal(h); Skip(h, L"restore", L"no picture"); return; } }
    RECT content = (!IsIconic(h) && now.right - now.left > 40 && now.bottom - now.top > 30) ? now : pic.bounds;
    std::wstring src;
    RECT tb = TaskbarLocate(h, content, &src);
    LogF(L"restore %p '%s' picture %s -> %s", h, WindowTitle(h).c_str(), from, src.c_str());
    uint32_t id = AnimPlay(h, pic, content, tb, +1, false, false, GetTickCount(), 0);
    if (id) g_active[h] = id; else Reveal(h);
}

// ---------------------------------------------------------------- launch (first show, cloaked by the hook)
void TryOpen(PendingOpen& p, bool last) {
    HWND h = p.hwnd;
    Picture pic;
    if (!IsWindow(h) || !g_cloaked.count(h)) return;
    if (!(IsWindowVisible(h) && !IsIconic(h) && CapturePrintWindow(h, pic))) {
        if (last) { Reveal(h); LogF(L"open %p: no picture, shown without genie", h); }
        return;
    }
    RECT b = pic.bounds;
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromRect(&b, MONITOR_DEFAULTTONEAREST), &mi);
    if (b.right - b.left >= mi.rcMonitor.right - mi.rcMonitor.left && b.bottom - b.top >= mi.rcMonitor.bottom - mi.rcMonitor.top) {
        Reveal(h); Skip(h, L"open", L"fullscreen"); return;
    }
    std::wstring src;
    RECT tb = TaskbarLocate(h, b, &src);
    LogF(L"open %p '%s' [%s] -> %s", h, WindowTitle(h).c_str(), WindowClass(h).c_str(), src.c_str());
    uint32_t id = AnimPlay(h, pic, b, tb, +1, false, false, GetTickCount(), 0);
    if (id) g_active[h] = id; else Reveal(h);
}

void PumpOpens() {
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_pendingOpen.size();) {
        auto& p = g_pendingOpen[i];
        ULONGLONG age = now - p.since;
        if (age < 200) { i++; continue; } // give the app time to paint its first frame (it is invisible)
        bool last = age > 900;
        size_t before = g_active.size();
        TryOpen(p, last);
        bool settled = last || g_active.size() != before || !g_cloaked.count(p.hwnd);
        if (settled) g_pendingOpen.erase(g_pendingOpen.begin() + i); else i++;
    }
    if (g_pendingOpen.empty()) KillTimer(g_main, kTimerOpen);
}

// ---------------------------------------------------------------- hook requests (sent from the app's own thread: answer fast)
LRESULT OnHookRequest(UINT msg, HWND h, int cmd) {
    if (!g_enabled || ReducedMotion()) return 0;
    if (msg == MsgMinimize) {
        if (g_active.count(h) || g_active.size() >= (size_t)kMaxConcurrent) return 0;
        if (!IsEligible(h, true, nullptr)) return 0;
        PostMessageW(g_main, WM_APP + 1, (WPARAM)h, cmd); // HookMinimize, after we answered
        return 1;
    }
    if (msg == MsgRestore) {
        if (!g_active.count(h)) {
            if (g_active.size() >= (size_t)kMaxConcurrent) return 0;
            if (!IsEligible(h, false, nullptr)) return 0;
        }
        g_cloaked[h] = GetTickCount64();
        return 1;
    }
    if (msg == MsgOpen) {
        if (g_active.count(h) || g_active.size() >= (size_t)kMaxConcurrent) return 0;
        if (!IsEligible(h, false, nullptr)) return 0;
        g_cloaked[h] = GetTickCount64();
        g_pendingOpen.push_back({h, GetTickCount64()});
        SetTimer(g_main, kTimerOpen, 80, nullptr);
        TaskbarRefreshAsync(); // its button is probably brand new
        return 1;
    }
    return 0;
}

void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD) {
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !h) return;
    if (ev == EVENT_SYSTEM_MINIMIZEEND) OnRestore(h);
    else if (ev == EVENT_SYSTEM_MINIMIZESTART) {
        auto it = g_active.find(h);
        if (it != g_active.end()) AnimReverse(it->second, -1);
    } else if (ev == EVENT_SYSTEM_FOREGROUND) TaskbarRefreshAsync();
}

// ---------------------------------------------------------------- enable / tray
void SetEnabled(bool on) {
    if (on == g_enabled) return;
    g_enabled = on;
    if (on) {
        InstallHook();
        g_winEvent = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0,
                                     WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    } else {
        UninstallHook();
        if (g_winEvent) UnhookWinEvent(g_winEvent);
        g_winEvent = nullptr;
        for (auto& kv : g_active) AnimAbort(kv.second);
        g_active.clear();
        std::vector<HWND> cl;
        for (auto& kv : g_cloaked) cl.push_back(kv.first);
        for (HWND h : cl) Reveal(h);
    }
    LogF(on ? L"enabled" : L"disabled");
}

void UpdateTip() {
    wcscpy(g_nid.szTip, g_enabled ? L"GenieWin: on" : L"GenieWin: off");
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void AddTrayIcon() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_main;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.uCallbackMessage = WM_GENIE_TRAY;
    g_nid.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wcscpy(g_nid.szTip, g_enabled ? L"GenieWin: on" : L"GenieWin: off");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

Dialog* g_notice;

void ShowNotice() {
    if (g_notice && g_notice->IsOpen()) return;
    delete g_notice;
    g_notice = new Dialog(L"Genie is ready",
        L"Windows still plays its own minimize animation, so you would see both. GenieWin can turn off just that one "
        L"effect (\"Animate windows when minimizing and maximizing\"); uninstalling GenieWin turns it back on.\n\n"
        L"Or do it yourself: Win + R \u2192 SystemPropertiesPerformance \u2192 Visual Effects.");
    g_notice->SetButtons({L"Turn it off for me", L"Not now"}, 0, [](int b) {
        if (b == 0) TurnOffSystemAnimation();
        g_notice->Close();
    });
    g_notice->Show(false);
}

void Balloon(const wchar_t* title, const wchar_t* text) {
    g_nid.uFlags = NIF_INFO;
    wcsncpy(g_nid.szInfoTitle, title, 63);
    wcsncpy(g_nid.szInfo, text, 255);
    g_nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

enum { ID_TOGGLE = 100, ID_AUTOSTART, ID_SYSANIM, ID_QUIT };

void ShowMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_enabled ? MF_CHECKED : 0), ID_TOGGLE, L"Genie animations");
    AppendMenuW(m, MF_STRING | (AutoStartEnabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    if (SystemMinimizeAnimationOn()) AppendMenuW(m, MF_STRING, ID_SYSANIM, L"Turn off Windows' own minimize animation");
    if (ReducedMotion()) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"Paused: Animation effects are off in Settings");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quit");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_main);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_main, nullptr);
    DestroyMenu(m);
    switch (cmd) {
    case ID_TOGGLE: SetEnabled(!g_enabled); g_settings.enabled = g_enabled; g_settings.Save(); UpdateTip(); break;
    case ID_AUTOSTART: SetAutoStart(!AutoStartEnabled()); break;
    case ID_SYSANIM:
        TurnOffSystemAnimation();
        break;
    case ID_QUIT: DestroyWindow(g_main); break;
    }
}

// Menus follow the Windows dark/light setting (uxtheme ordinals 135/136, Windows 10 1903+).
void AllowDarkMenus() {
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    typedef int(WINAPI * SetPreferredAppModeFn)(int);
    typedef void(WINAPI * FlushMenuThemesFn)();
    auto setMode = (SetPreferredAppModeFn)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    auto flush = (FlushMenuThemesFn)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (setMode) setMode(1 /* AllowDark */);
    if (flush) flush();
}

void LogMemory() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof(c);
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&c, sizeof(c));
    LogF(L"memory: working set %.1f MB, commit %.1f MB, picture cache %.1f MB", c.WorkingSetSize / 1048576.0,
         c.PrivateUsage / 1048576.0, CacheBytes() / 1048576.0);
}

LRESULT CALLBACK MainProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == MsgMinimize || msg == MsgRestore || msg == MsgOpen) return OnHookRequest(msg, (HWND)wp, (int)(lp & 0xFFFF));
    if (msg == g_taskbarCreated && g_taskbarCreated) { AddTrayIcon(); return 0; } // Explorer restarted
    switch (msg) {
    case WM_APP + 1: HookMinimize((HWND)wp, (int)lp); return 0;
    case WM_GENIE_FRAMES: { // the held genie is on screen: now minimize the real window
        uint32_t id = (uint32_t)wp;
        auto it = g_pendingMin.find(id);
        if (it == g_pendingMin.end()) return 0;
        if (!it->second.exact && id) SetTimer(w, kTimerFadeBase + id, (UINT)kFadeMs, nullptr); // let the fade-in finish
        else DoMinimize(id);
        return 0;
    }
    case WM_GENIE_MINDONE: {
        uint32_t id = (uint32_t)wp;
        auto it = g_pendingMin.find(id);
        if (it == g_pendingMin.end()) return 0;
        HWND h = it->second.hwnd;
        g_pendingMin.erase(it);
        if (!id) return 0;
        if (lp || IsIconic(h)) AnimRelease(id);
        else { LogF(L"minimize (hook) %p: window did not minimize", h); AnimAbort(id); g_active.erase(h); }
        return 0;
    }
    case WM_GENIE_LANDED: { // reveal the real window first, then let the genie fade out over it
        uint32_t id = (uint32_t)wp;
        HWND h = (HWND)lp;
        Reveal(h);
        AnimLandedAck(id);
        auto it = g_active.find(h);
        if (it != g_active.end() && it->second == id) g_active.erase(it);
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimerOpen) { PumpOpens(); return 0; }
        if (wp >= kTimerFadeBase) { KillTimer(w, wp); DoMinimize((uint32_t)(wp - kTimerFadeBase)); return 0; }
        if (wp == kTimerTick) {
            g_tickCount++;
            AnimIdleTick();
            ULONGLONG now = GetTickCount64(); // safety net: never leave a window cloaked
            std::vector<HWND> stale;
            for (auto& kv : g_cloaked)
                if (!g_active.count(kv.first) && now - kv.second > 1500) {
                    bool opening = false;
                    for (auto& p : g_pendingOpen) if (p.hwnd == kv.first) opening = true;
                    if (!opening) stale.push_back(kv.first);
                }
            for (HWND h : stale) Reveal(h);
            if (g_tickCount % 10 == 0) CachePurge();
            if (g_tickCount % 300 == 0) LogMemory();
            return 0;
        }
        return 0;
    case WM_GENIE_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) { SetEnabled(!g_enabled); g_settings.enabled = g_enabled; g_settings.Save(); UpdateTip(); }
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) ShowMenu();
        return 0;
    case WM_CLOSE: DestroyWindow(w); return 0;
    case WM_DESTROY:
        SetEnabled(false);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

DWORD WINAPI QuitListener(LPVOID ev) { // an update or uninstall asks us to quit
    WaitForSingleObject((HANDLE)ev, INFINITE);
    PostMessageW(g_main, WM_CLOSE, 0, 0);
    return 0;
}
} // namespace

// ---------------------------------------------------------------- shared helpers
std::wstring DataDir() {
    PWSTR p = nullptr;
    std::wstring d;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) d = std::wstring(p) + L"\\GenieWin";
    CoTaskMemFree(p);
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::wstring ExeDir() {
    std::wstring p = ExePath();
    return p.substr(0, p.find_last_of(L'\\'));
}

void LogF(const wchar_t* fmt, ...) {
    static std::wstring path;
    wchar_t msg[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, 1023, fmt, ap);
    va_end(ap);
    msg[1023] = 0;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[1100];
    int n = swprintf(line, 1100, L"%02d:%02d:%02d.%03d %s\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
    EnterCriticalSection(&g_logCs);
    if (path.empty()) path = DataDir() + L"\\genie.log";
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 512 * 1024)
        MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char utf8[2400];
        int len = WideCharToMultiByte(CP_UTF8, 0, line, n, utf8, sizeof(utf8), nullptr, nullptr);
        DWORD wr;
        WriteFile(f, utf8, len, &wr, nullptr);
        CloseHandle(f);
    }
    LeaveCriticalSection(&g_logCs);
}

void Settings::Load() {
    std::wstring f = DataDir() + L"\\settings.ini";
    enabled = GetPrivateProfileIntW(L"GenieWin", L"Enabled", 1, f.c_str()) != 0;
    turnedOffSystemAnimation = GetPrivateProfileIntW(L"GenieWin", L"TurnedOffSystemAnimation", 0, f.c_str()) != 0;
    noticeShown = GetPrivateProfileIntW(L"GenieWin", L"NoticeShown", 0, f.c_str()) != 0;
}

void Settings::Save() const {
    std::wstring f = DataDir() + L"\\settings.ini";
    WritePrivateProfileStringW(L"GenieWin", L"Enabled", enabled ? L"1" : L"0", f.c_str());
    WritePrivateProfileStringW(L"GenieWin", L"TurnedOffSystemAnimation", turnedOffSystemAnimation ? L"1" : L"0", f.c_str());
    WritePrivateProfileStringW(L"GenieWin", L"NoticeShown", noticeShown ? L"1" : L"0", f.c_str());
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    g_inst = inst;
    InitializeCriticalSection(&g_logCs);
    AllowDarkMenus();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool uninstall = false, quiet = false;
    for (int i = 1; i < argc; i++) {
        if (_wcsicmp(argv[i], L"--uninstall") == 0) uninstall = true;
        if (_wcsicmp(argv[i], L"--quiet") == 0) quiet = true;
    }
    LocalFree(argv);
    if (uninstall) return RunUninstall(quiet);
    if (IsSetupRun()) return RunSetup();
    ExtractNativeDlls(ExeDir()); // an installed copy always has them; refresh if this build differs

    HANDLE single = CreateMutexW(nullptr, TRUE, L"GenieWin.SingleInstance"); // shared with v0.1: never both
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    HANDLE quit = CreateEventW(nullptr, FALSE, FALSE, L"GenieWin.Quit");

    MsgMinimize = RegisterWindowMessageW(L"GenieWin.Minimize");
    MsgRestore = RegisterWindowMessageW(L"GenieWin.Restore");
    MsgDoMinimize = RegisterWindowMessageW(L"GenieWin.DoMinimize");
    MsgUncloak = RegisterWindowMessageW(L"GenieWin.Uncloak");
    MsgOpen = RegisterWindowMessageW(L"GenieWin.Open");
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    LogF(L"start (native %s); system minimize animation=%s, animation effects=%s", GENIEWIN_VERSION,
         SystemMinimizeAnimationOn() ? L"on" : L"off", ReducedMotion() ? L"off" : L"on");
    g_settings.Load();
    RefreshAutoStart();

    // The hook finds us by this exact title (FindWindow), so the main window is the "sink".
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"GenieWinMain";
    RegisterClassExW(&wc);
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"GenieWinMain", L"GenieWin.HookSink.v1", WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    ChangeWindowMessageFilterEx(g_main, MsgMinimize, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_main, MsgRestore, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_main, MsgOpen, MSGFLT_ALLOW, nullptr);

    TaskbarInit();
    AnimStart(); // GPU warm-up happens on the render thread
    AddTrayIcon();
    SetEnabled(g_settings.enabled);
    SetTimer(g_main, kTimerTick, 1000, nullptr);
    CreateThread(nullptr, 0, QuitListener, quit, 0, nullptr);

    if (SystemMinimizeAnimationOn() && !g_settings.noticeShown) {
        g_settings.noticeShown = true;
        g_settings.Save();
        ShowNotice();
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    TaskbarShutdown();
    AnimShutdown();
    LogF(L"quit");
    ReleaseMutex(single);
    return 0;
}
