// Feasibility spike for a native GenieWin host (no .NET, no WPF/WinForms).
// Measures, in this process:
//   1. idle private working set of a native tray app (tray icon + hidden window, no GPU)
//   2. cold GPU warm-up time: gr_init + overlay (swap chain) + shader compile
//   3. peak memory while a full-screen-sized picture is uploaded and frames are presented
//   4. memory after the GPU is released again (gr_overlay_destroy + gr_shutdown)
//   5. a second cold warm-up (driver caches warm) and the release once more
// Results go to spike-result.txt next to the exe.
//
// Build: zig c++ -O2 -target x86_64-windows-gnu spike.cpp -o spike.exe -luser32 -lshell32 -lpsapi -ldwmapi -Wl,--subsystem,windows
#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef HRESULT (*PInit)();
typedef void (*PShutdown)();
typedef void* (*POverlayCreate)(int, int, int, int, HRESULT*);
typedef void (*POverlayDestroy)(void*);
typedef void (*POverlayShow)(void*, int, HWND);
typedef void (*POverlayBegin)(void*);
typedef HRESULT (*POverlayDraw)(void*, void*, const float*, int, float);
typedef HRESULT (*POverlayPresent)(void*);
typedef void* (*PTexCreate)(const void*, int, int, int, HRESULT*);
typedef void (*PTexFree)(void*);

static FILE* g_out;
// PROCESS_MEMORY_COUNTERS_EX2 (Windows 10 1809+), not in MinGW's headers
struct PmcEx2 {
    DWORD cb, PageFaultCount;
    SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
        QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage,
        PrivateWorkingSetSize;
    ULONG64 SharedCommitUsage;
};
static double Pws() { // = the "Memory" column in Task Manager
    PmcEx2 c = {};
    c.cb = sizeof(c);
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&c, sizeof(c));
    return c.PrivateWorkingSetSize / 1048576.0;
}
static double Commit() {
    PROCESS_MEMORY_COUNTERS_EX c = {};
    c.cb = sizeof(c);
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&c, sizeof(c));
    return c.PrivateUsage / 1048576.0;
}
static double Now() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}
static void Report(const char* label) {
    fprintf(g_out, "%-44s private WS %6.1f MB   commit %6.1f MB\n", label, Pws(), Commit());
    fflush(g_out);
}
static void PumpFor(int ms) {
    double end = Now() + ms;
    MSG m;
    while (Now() < end) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(10);
    }
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, L'\\');
    wcscpy(slash + 1, L"spike-result.txt");
    g_out = _wfopen(path, L"w");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // --- native tray app, no GPU ---
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = inst;
    wc.lpszClassName = L"GenieSpike";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"GenieSpike", L"GenieSpike", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP;
    nid.hIcon = LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION);
    wcscpy(nid.szTip, L"GenieWin native spike");
    Shell_NotifyIconW(NIM_ADD, &nid);
    PumpFor(1500);
    Report("1a. idle native tray app (no GPU), untrimmed");
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); // like an idle app after start-up
    PumpFor(1500);
    Report("1b. idle native tray app (no GPU), trimmed");

    HMODULE gr = LoadLibraryW(L"GenieRender.dll");
    if (!gr) { fprintf(g_out, "GenieRender.dll not found\n"); return 1; }
    auto init = (PInit)GetProcAddress(gr, "gr_init");
    auto shutdown = (PShutdown)GetProcAddress(gr, "gr_shutdown");
    auto ocreate = (POverlayCreate)GetProcAddress(gr, "gr_overlay_create");
    auto odestroy = (POverlayDestroy)GetProcAddress(gr, "gr_overlay_destroy");
    auto oshow = (POverlayShow)GetProcAddress(gr, "gr_overlay_show");
    auto obegin = (POverlayBegin)GetProcAddress(gr, "gr_overlay_begin");
    auto odraw = (POverlayDraw)GetProcAddress(gr, "gr_overlay_draw");
    auto opresent = (POverlayPresent)GetProcAddress(gr, "gr_overlay_present");
    auto tcreate = (PTexCreate)GetProcAddress(gr, "gr_texture_create");
    auto tfree = (PTexFree)GetProcAddress(gr, "gr_texture_free");
    Report("   + GenieRender.dll loaded (not initialised)");

    int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
    int pw = mw, ph = mh - 60; // a maximized window's picture
    unsigned char* pixels = (unsigned char*)malloc((size_t)pw * ph * 4);
    for (int i = 0; i < pw * ph; i++) { pixels[i * 4] = (unsigned char)i; pixels[i * 4 + 1] = (unsigned char)(i >> 8); pixels[i * 4 + 2] = 128; pixels[i * 4 + 3] = 255; }

    for (int round = 1; round <= 2; round++) {
        fprintf(g_out, "\n--- round %d ---\n", round);
        double t0 = Now();
        HRESULT hr = init();
        double t1 = Now();
        void* ov = ocreate(0, 0, mw, mh - 1, &hr);
        double t2 = Now();
        fprintf(g_out, "cold warm-up: GPU device + shaders %.1f ms, overlay swap chain %.1f ms, total %.1f ms (hr=0x%08lX)\n",
                t1 - t0, t2 - t1, t2 - t0, (unsigned long)hr);
        Report("2. GPU warm (device + overlay), no picture");

        double t3 = Now();
        void* tex = tcreate(pixels, pw, ph, pw * 4, &hr);
        double t4 = Now();
        fprintf(g_out, "picture upload %dx%d with mips: %.1f ms\n", pw, ph, t4 - t3);

        // a full-screen quad strip, ~60 frames paced by DWM, like one genie
        float verts[16] = {0, 0, 0, 0, (float)pw, 0, 1, 0, 0, (float)ph, 0, 1, (float)pw, (float)ph, 1, 1};
        double worst = 0, last = Now();
        for (int f = 0; f < 60; f++) {
            obegin(ov);
            odraw(ov, tex, verts, 4, 0.0f); // fully transparent: nothing visible on screen
            opresent(ov);
            if (f == 0) oshow(ov, 1, nullptr);
            DwmFlush();
            double n = Now();
            if (f > 0 && n - last > worst) worst = n - last;
            last = n;
        }
        fprintf(g_out, "60 frames presented, longest frame gap %.1f ms\n", worst);
        Report("3. during animation (device + overlay + picture)");

        tfree(tex);
        oshow(ov, 0, nullptr);
        odestroy(ov);
        shutdown();
        PumpFor(1000);
        Report("4a. after GPU released, untrimmed");
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        PumpFor(1000);
        Report("4b. after GPU released, trimmed");
    }

    free(pixels);
    Shell_NotifyIconW(NIM_DELETE, &nid);
    fclose(g_out);
    return 0;
}
