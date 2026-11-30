// GenieHook.dll: global WH_CBT + WH_CALLWNDPROC hook loaded into every 64-bit GUI process.
// Lets GenieWin act *before* Windows minimizes or restores a window, so the genie can take over
// without any visible gap (approach after ByteX420/Minimize-Effect-Windows, MIT).
//
//  Minimize: HCBT_MINMAX(minimize) -> ask GenieWin (SendMessageTimeout, 150 ms). If it answers 1,
//            the native minimize is blocked. GenieWin captures the still-visible window, puts the
//            genie on screen, then sends GENIE_DOMIN to the window; we minimize it for real.
//  Restore:  HCBT_MINMAX(restore of an iconic window) -> ask GenieWin. If it answers 1, the window
//            is cloaked (DWMWA_CLOAK, allowed in-process only) before it reappears; GenieWin sends
//            GENIE_UNCLOAK when the genie lands. Safety: auto-uncloak after 3 s, and on unload.
//  Open:     WM_SHOWWINDOW(TRUE) for an app window's first show -> ask GenieWin. If it answers 1,
//            the window is cloaked before it ever becomes visible; GenieWin captures it once it
//            has painted and flies the genie out of its taskbar button, then uncloaks it.
//
// Build (x64): zig cc -shared -O2 -target x86_64-windows-gnu hook.c -o GenieHook.dll -luser32 -ldwmapi
#include <windows.h>
#include <dwmapi.h>
#include <wchar.h>

#define SINK_TITLE L"GenieWin.HookSink.v1"
#define MAX_CLOAKED 32
#define CLOAK_TIMEOUT_MS 3000
#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif

static UINT g_msgMin, g_msgRestore, g_msgDoMin, g_msgUncloak, g_msgOpen;
static HWND g_allowMin;                      // set while we minimize on GenieWin's request
static HWND g_cloaked[MAX_CLOAKED];
static DWORD g_cloakedAt[MAX_CLOAKED];
static volatile LONG g_cloakedCount;

static void InitMessages(void) {
    if (g_msgMin) return;
    g_msgRestore = RegisterWindowMessageW(L"GenieWin.Restore");
    g_msgDoMin = RegisterWindowMessageW(L"GenieWin.DoMinimize");
    g_msgUncloak = RegisterWindowMessageW(L"GenieWin.Uncloak");
    g_msgOpen = RegisterWindowMessageW(L"GenieWin.Open");
    g_msgMin = RegisterWindowMessageW(L"GenieWin.Minimize");
}

static void SetCloak(HWND h, BOOL on) {
    BOOL v = on;
    DwmSetWindowAttribute(h, DWMWA_CLOAK, &v, sizeof(v));
}

static void TrackCloak(HWND h) {
    for (int i = 0; i < MAX_CLOAKED; i++)
        if (g_cloaked[i] == h) { g_cloakedAt[i] = GetTickCount(); return; }
    for (int i = 0; i < MAX_CLOAKED; i++)
        if (!g_cloaked[i]) {
            g_cloaked[i] = h;
            g_cloakedAt[i] = GetTickCount();
            InterlockedIncrement(&g_cloakedCount);
            return;
        }
}

static void Uncloak(HWND h) {
    for (int i = 0; i < MAX_CLOAKED; i++)
        if (g_cloaked[i] == h) {
            g_cloaked[i] = NULL;
            InterlockedDecrement(&g_cloakedCount);
            if (IsWindow(h)) SetCloak(h, FALSE);
            return;
        }
}

static void UncloakAll(BOOL onlyExpired) {
    if (g_cloakedCount <= 0) return;
    DWORD now = GetTickCount();
    for (int i = 0; i < MAX_CLOAKED; i++) {
        HWND h = g_cloaked[i];
        if (!h) continue;
        if (onlyExpired && now - g_cloakedAt[i] < CLOAK_TIMEOUT_MS) continue;
        g_cloaked[i] = NULL;
        InterlockedDecrement(&g_cloakedCount);
        if (IsWindow(h)) SetCloak(h, FALSE);
    }
}

static BOOL IsMinimizeCmd(int c) {
    return c == SW_MINIMIZE || c == SW_SHOWMINIMIZED || c == SW_FORCEMINIMIZE || c == SW_SHOWMINNOACTIVE;
}

static BOOL IsRestoreCmd(int c) {
    return c == SW_RESTORE || c == SW_SHOWNORMAL || c == SW_SHOW || c == SW_SHOWDEFAULT || c == SW_SHOWNA ||
           c == SW_SHOWNOACTIVATE || c == SW_SHOWMAXIMIZED;
}

// Asks GenieWin; returns its answer (0 = do nothing, 1 = handled) or 0 when it isn't there / busy.
static LRESULT Ask(UINT msg, HWND target, int cmd) {
    HWND sink = FindWindowW(NULL, SINK_TITLE);
    if (!sink) return 0;
    DWORD sinkPid = 0, myPid = GetCurrentProcessId();
    GetWindowThreadProcessId(sink, &sinkPid);
    if (sinkPid == myPid) return 0; // never for GenieWin's own windows
    DWORD_PTR result = 0;
    if (!SendMessageTimeoutW(sink, msg, (WPARAM)target, (LPARAM)cmd, SMTO_ABORTIFHUNG, 150, &result))
        return 0;
    return (LRESULT)result;
}

// A window that gets its own taskbar button: top-level, unowned (or WS_EX_APPWINDOW), not a tool
// window, with a caption or system menu, and big enough to be an app window.
static BOOL IsOpenCandidate(HWND h, int cx, int cy) {
    if (GetAncestor(h, GA_ROOT) != h) return FALSE;
    LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE), ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (st & WS_CHILD) return FALSE;
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return FALSE;
    if (GetWindow(h, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) return FALSE;
    if (!(st & (WS_CAPTION | WS_SYSMENU)) && !(ex & WS_EX_APPWINDOW)) return FALSE;
    RECT r;
    if (cx <= 0 || cy <= 0) {
        if (!GetWindowRect(h, &r)) return FALSE;
        cx = r.right - r.left;
        cy = r.bottom - r.top;
    }
    return cx >= 200 && cy >= 150;
}

// First show of an app window, seen *before* it becomes visible (WM_SHOWWINDOW from ShowWindow, or
// WM_WINDOWPOSCHANGING with SWP_SHOWWINDOW from SetWindowPos, which skips WM_SHOWWINDOW).
static void TryOpen(HWND h, int cx, int cy) {
    if (!h) return;
    if (IsWindowVisible(h) || IsIconic(h) || GetPropW(h, L"GenieWin.Shown")) return;
    if (!IsOpenCandidate(h, cx, cy)) return;
    SetPropW(h, L"GenieWin.Shown", (HANDLE)1);
    if (Ask(g_msgOpen, h, 0) == 1) {
        SetCloak(h, TRUE);
        TrackCloak(h);
    }
}

__declspec(dllexport) LRESULT CALLBACK CBTProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HCBT_MINMAX) {
        HWND h = (HWND)wParam;
        int cmd = (int)(lParam & 0xFFFF);
        InitMessages();
        if (h && GetAncestor(h, GA_ROOT) == h) {
            if (IsMinimizeCmd(cmd) && h != g_allowMin && !IsIconic(h)) {
                if (Ask(g_msgMin, h, cmd) == 1) return 1; // blocked; GenieWin will send GENIE_DOMIN
            } else if (IsRestoreCmd(cmd) && IsIconic(h)) {
                if (Ask(g_msgRestore, h, cmd) == 1) {
                    SetCloak(h, TRUE); // reappears invisible; GenieWin uncloaks when the genie lands
                    TrackCloak(h);
                }
            }
        }
    }
    return CallNextHookEx(NULL, code, wParam, lParam);
}

__declspec(dllexport) LRESULT CALLBACK CallWndProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && lParam) {
        const CWPSTRUCT* m = (const CWPSTRUCT*)lParam;
        InitMessages();
        if (m->message == g_msgDoMin && m->hwnd) {
            g_allowMin = m->hwnd;
            ShowWindow(m->hwnd, (int)m->wParam);
            g_allowMin = NULL;
        } else if (m->message == g_msgUncloak && m->hwnd) {
            Uncloak(m->hwnd);
        } else if (m->message == WM_SHOWWINDOW && m->wParam && m->lParam == 0) {
            TryOpen(m->hwnd, 0, 0);
        } else if (m->message == WM_WINDOWPOSCHANGING && m->lParam) {
            const WINDOWPOS* wp = (const WINDOWPOS*)m->lParam;
            if (wp->flags & SWP_SHOWWINDOW)
                TryOpen(m->hwnd, (wp->flags & SWP_NOSIZE) ? 0 : wp->cx, (wp->flags & SWP_NOSIZE) ? 0 : wp->cy);
        }
        UncloakAll(TRUE); // safety net: never leave a window cloaked for long
    }
    return CallNextHookEx(NULL, code, wParam, lParam);
}

// Games: never load into them. Anti-cheat systems (Vanguard, Easy Anti-Cheat, BattlEye, Hyperion,
// ...) treat a foreign DLL in the game process as a cheat and can block the game or the account,
// and a genie is not useful there anyway. Returning FALSE from DllMain makes Windows skip the hook
// for that process. Matched case-insensitively against the full exe path.
static const wchar_t* const kNoHookPaths[] = {
    L"\\steamapps\\common\\", L"\\epic games\\", L"\\riot games\\", L"\\riot vanguard\\",
    L"\\ea games\\", L"\\electronic arts\\", L"\\ubisoft game launcher\\games\\", L"\\xboxgames\\",
    L"\\battle.net\\", L"\\blizzard entertainment\\", L"\\rockstar games\\", L"\\gog galaxy\\games\\",
    L"\\riot client\\", L"\\easyanticheat", L"\\battleye", L"\\roblox\\", L"\\genshin impact",
};
static const wchar_t* const kNoHookExes[] = {
    L"valorant", L"league of legends", L"fortnite", L"r5apex", L"cs2.exe", L"csgo.exe", L"dota2.exe",
    L"rainbowsix", L"escapefromtarkov", L"tslgame", L"overwatch", L"gta5", L"gtav", L"rdr2",
    L"destiny2", L"rustclient", L"dayz", L"robloxplayer", L"cod.exe", L"modernwarfare", L"bf2042",
    L"eldenring", L"genshinimpact", L"starrail", L"zenlesszonezero", L"thefinals", L"deltaforce",
    L"easyanticheat", L"beservice", L"battleye", L"vgc.exe", L"faceit", L"esportal",
};

static BOOL IsExcludedProcess(void) {
    wchar_t path[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (n == 0 || n >= sizeof(path) / sizeof(path[0])) return FALSE;
    CharLowerBuffW(path, n);
    for (size_t i = 0; i < sizeof(kNoHookPaths) / sizeof(kNoHookPaths[0]); i++)
        if (wcsstr(path, kNoHookPaths[i])) return TRUE;
    const wchar_t* exe = wcsrchr(path, L'\\');
    exe = exe ? exe + 1 : path;
    for (size_t i = 0; i < sizeof(kNoHookExes) / sizeof(kNoHookExes[0]); i++)
        if (wcsstr(exe, kNoHookExes[i])) return TRUE;
    return FALSE;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst;
    if (reason == DLL_PROCESS_ATTACH)
    {
        if (IsExcludedProcess()) return FALSE; // games / anti-cheat: stay out completely
        DisableThreadLibraryCalls(inst);
    }
    // GenieWin unhooked or exited: make sure nothing stays invisible.
    else if (reason == DLL_PROCESS_DETACH && reserved == NULL) UncloakAll(FALSE);
    return TRUE;
}

