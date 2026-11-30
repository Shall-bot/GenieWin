// Render thread, genie jobs and per-monitor GPU overlays (GenieRender.dll: D3D11 + DirectComposition).
// The genie math is PokéTray's: sine funnel s = (1 - cos(pi*k)) / 2 toward the target, flow t 0..0.74
// with EaseInOutCubic, fan starting at 0.36 + 0.30k over 0.34. Drawn as one continuous mesh.
#include "genie.h"
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <math.h>
#include <algorithm>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace {
// ---- GenieRender.dll
typedef HRESULT (*PInit)();
typedef void (*PShutdown)();
typedef void* (*POvCreate)(int, int, int, int, HRESULT*);
typedef void (*POvDestroy)(void*);
typedef void (*POvShow)(void*, int, HWND);
typedef void (*POvBegin)(void*);
typedef HRESULT (*POvDraw)(void*, void*, const float*, int, float);
typedef HRESULT (*POvPresent)(void*);
typedef void* (*PTexCreate)(const void*, int, int, int, HRESULT*);
typedef void (*PTexFree)(void*);
typedef HRESULT (*PDevStatus)();
struct Gpu {
    HMODULE dll = nullptr;
    PInit init; PShutdown shutdown; POvCreate ovCreate; POvDestroy ovDestroy; POvShow ovShow; POvBegin ovBegin;
    POvDraw ovDraw; POvPresent ovPresent; PTexCreate texCreate; PTexFree texFree; PDevStatus devStatus;
    bool ready = false; // device created
} gpu;

double Clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
double EaseInOutCubic(double x) { return x < 0.5 ? 4 * x * x * x : 1 - pow(-2 * x + 2, 3) / 2; }
double EaseOutCubic(double x) { return 1 - pow(1 - x, 3); }
double SmoothStep(double x) { return x * x * (3 - 2 * x); }

enum class Phase { Holding, Running, Landing, Landed };
struct Overlay;

struct Job {
    uint32_t id = 0;
    HWND target = nullptr;
    Overlay* ov = nullptr;
    void* tex = nullptr;
    // geometry, overlay pixels
    double left, top, w, h, regionTop, regionH, hidden, targetDx, mouthSx;
    bool contentAbove = true;
    std::vector<float> verts;
    // progress
    double t = 0, dur = kMinimizeMs;
    int dir = -1;
    Phase phase = Phase::Running;
    int extraFrames = 0;       // -1: waiting for the main thread to reveal the real window
    bool fadeIn = false;
    double fadeStart = -1;
    float opacity = 1;
    int notifyFrames = 0;      // post WM_GENIE_FRAMES once this many frames were presented
    int frames = 0;
    // stats
    uint32_t eventTick = 0;
    double startMs = -1, lastMs = -1, maxGap = 0;
    int late = 0;
    bool loggedFirst = false;
};

struct Overlay {
    RECT mon{};
    void* handle = nullptr;
    std::vector<Job*> jobs;
    bool shown = false, needsClear = false, restack = false;
};

CRITICAL_SECTION g_cs;                 // jobs, overlays, commands
std::vector<Overlay*> g_overlays;
std::vector<std::function<void()>> g_cmds;
HANDLE g_wake, g_thread;
DWORD g_threadId;
volatile LONG g_stop;
uint32_t g_nextId = 1;
ULONGLONG g_lastActive;                // last tick a genie was on screen
bool g_trimmed;

constexpr ULONGLONG kOverlayIdleMs = 8000;   // swap chains (~18 MB at 1920x1200)
constexpr ULONGLONG kDeviceIdleMs = 60000;   // the GPU device itself, then the RAM goes back

double NowMs() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart * 1000.0 / f.QuadPart;
}

// Runs fn on the render thread and waits.
void Invoke(const std::function<void()>& fn) {
    if (GetCurrentThreadId() == g_threadId) { fn(); return; }
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    EnterCriticalSection(&g_cs);
    g_cmds.push_back([&] { fn(); SetEvent(done); });
    LeaveCriticalSection(&g_cs);
    SetEvent(g_wake);
    WaitForSingleObject(done, INFINITE);
    CloseHandle(done);
}

Job* FindJob(uint32_t id) {
    for (auto* o : g_overlays)
        for (auto* j : o->jobs)
            if (j->id == id) return j;
    return nullptr;
}

// ---- GPU lifecycle (render thread)
bool EnsureDevice() {
    if (gpu.ready) return true;
    double t0 = NowMs();
    HRESULT hr = gpu.init();
    gpu.ready = SUCCEEDED(hr);
    LogF(gpu.ready ? L"render: GPU ready in %.0f ms" : L"render: GPU init failed 0x%08X", gpu.ready ? NowMs() - t0 : (double)(unsigned)hr);
    g_trimmed = false;
    return gpu.ready;
}

void DestroyOverlay(Overlay* o) {
    for (auto* j : o->jobs) { if (j->tex) gpu.texFree(j->tex); delete j; }
    o->jobs.clear();
    if (o->handle) gpu.ovDestroy(o->handle);
    delete o;
}

Overlay* OverlayFor(const RECT& mon) {
    for (auto* o : g_overlays)
        if (EqualRect(&o->mon, &mon)) return o;
    auto* o = new Overlay();
    o->mon = mon;
    HRESULT hr = 0;
    double t0 = NowMs();
    // one pixel row short of the monitor: a monitor-sized topmost window counts as "fullscreen app"
    // and switches on automatic Do not disturb
    o->handle = gpu.ovCreate(mon.left, mon.top, mon.right - mon.left, mon.bottom - mon.top - 1, &hr);
    if (!o->handle) { LogF(L"render: overlay failed 0x%08X", (unsigned)hr); delete o; return nullptr; }
    LogF(L"render: overlay ready in %.0f ms", NowMs() - t0);
    g_overlays.push_back(o);
    return o;
}

// ---- z-order: under PokéTray's topmost windows, above the taskbar
struct ZScan { std::vector<HWND> poke; bool pastTaskbar = false, pokeBelowTaskbar = false; };
bool IsPokeTray(HWND w) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return false;
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    bool yes = false;
    if (QueryFullProcessImageNameW(hp, 0, buf, &n)) {
        // the author's desktop pet: PokéTray, since renamed Monstray
        const wchar_t* name = wcsrchr(buf, L'\\');
        yes = name && (_wcsicmp(name + 1, L"Monstray.exe") == 0 || _wcsicmp(name + 1, L"PokeTray.exe") == 0);
    }
    CloseHandle(hp);
    return yes;
}
BOOL CALLBACK ZProc(HWND w, LPARAM lp) {
    auto* z = (ZScan*)lp;
    if (!(GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST)) return FALSE; // end of the topmost band
    if (!IsWindowVisible(w)) return TRUE;
    if (WindowClass(w) == L"Shell_TrayWnd") { z->pastTaskbar = true; return TRUE; }
    if (IsPokeTray(w)) { // any visible topmost window of the pet app (pet, note, tray, ...)
        z->poke.push_back(w);
        if (z->pastTaskbar) z->pokeBelowTaskbar = true;
    }
    return TRUE;
}
HWND InsertAfter() {
    ZScan z;
    EnumWindows(ZProc, (LPARAM)&z);
    if (z.poke.empty()) return nullptr;
    if (z.pokeBelowTaskbar) // lift PokéTray above the taskbar again (lowest first keeps its own order)
        for (auto it = z.poke.rbegin(); it != z.poke.rend(); ++it)
            SetWindowPos(*it, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    return z.poke.back();
}

// ---- mesh
int BuildMesh(Job* j) {
    double flow = EaseInOutCubic(Clamp01(j->t / 0.74));
    double offset = j->hidden * (1 - flow);
    double y0 = j->top + offset; // where picture row 0 is at this pose
    double a = std::max(j->regionTop, y0), b = std::min(j->regionTop + j->regionH, y0 + j->h);
    if (b <= a) return 0;
    size_t n = 0;
    double y = a;
    while (n + 8 <= j->verts.size()) {
        double k = (y - j->regionTop) / j->regionH;
        if (!j->contentAbove) k = 1 - k;
        double s = (1 - cos(M_PI * k)) / 2;
        double funnelSx = 1 + (j->mouthSx - 1) * s;
        double funnelDx = j->targetDx * s;
        double fan = SmoothStep(EaseOutCubic(Clamp01((j->t - (0.36 + 0.30 * k)) / 0.34)));
        double sx = funnelSx + (1 - funnelSx) * fan;
        double dx = funnelDx * (1 - fan);
        double half = j->w / 2 * sx, cx = j->left + j->w / 2 + dx;
        float v = (float)((y - y0) / j->h);
        float* p = j->verts.data() + n;
        p[0] = (float)(cx - half); p[1] = (float)y; p[2] = 0; p[3] = v;
        p[4] = (float)(cx + half); p[5] = (float)y; p[6] = 1; p[7] = v;
        n += 8;
        if (y >= b) break;
        y = std::min(b, floor(y / 2) * 2 + 2); // 2 px rows
    }
    return (int)(n / 4);
}

// Advances one job (under g_cs). Returns vertex count; sets *done when it should be removed.
int Advance(Job* j, double dt, double now, bool* done) {
    *done = false;
    if (j->phase == Phase::Running) {
        if (j->startMs < 0) j->startMs = now;
        else {
            double gap = now - j->lastMs;
            if (gap > j->maxGap) j->maxGap = gap;
            if (gap > 13) j->late++;
            j->t = Clamp01(j->t + j->dir * dt / j->dur);
        }
        j->lastMs = now;
        if ((j->dir > 0 && j->t >= 1) || (j->dir < 0 && j->t <= 0)) {
            j->phase = Phase::Landing;
            j->extraFrames = -1;
            double ms = now - j->startMs;
            LogF(L"genie %s done: %d frames in %.0f ms (%.0f fps, longest gap %.1f ms, %d late)",
                 j->dir < 0 ? L"minimize" : L"restore", j->frames, ms, j->frames * 1000 / (ms > 1 ? ms : 1), j->maxGap, j->late);
            PostMessageW(g_main, WM_GENIE_LANDED, j->id, (LPARAM)j->target); // main reveals the real window
        }
    } else if (j->phase == Phase::Holding && j->fadeIn) {
        if (j->fadeStart < 0) j->fadeStart = now;
        j->opacity = (float)Clamp01((now - j->fadeStart) / kFadeMs);
        if (j->opacity >= 1) { j->fadeIn = false; j->fadeStart = -1; }
    } else if (j->phase == Phase::Landing && j->extraFrames >= 0) {
        // the real window is visible underneath: fade the last frame out (its transparency and shadow ease in)
        if (j->fadeStart < 0) j->fadeStart = now;
        j->opacity = (float)(1 - Clamp01((now - j->fadeStart) / kFadeMs));
        if (j->opacity <= 0) { j->phase = Phase::Landed; *done = true; return 0; }
    } else if (j->phase == Phase::Landed) { *done = true; return 0; }
    return BuildMesh(j);
}

void RenderOverlay(Overlay* o, double dt, double now) {
    gpu.ovBegin(o->handle);
    std::vector<Job*> drawn;
    EnterCriticalSection(&g_cs);
    for (size_t i = 0; i < o->jobs.size();) {
        Job* j = o->jobs[i];
        bool done;
        int count = Advance(j, dt, now, &done);
        if (done) {
            o->jobs.erase(o->jobs.begin() + i);
            if (j->tex) gpu.texFree(j->tex);
            delete j;
            if (o->jobs.empty()) o->needsClear = true;
            continue;
        }
        if (count >= 3 && j->opacity > 0.001f) gpu.ovDraw(o->handle, j->tex, j->verts.data(), count, j->opacity);
        drawn.push_back(j);
        i++;
    }
    LeaveCriticalSection(&g_cs);

    HRESULT hr = gpu.ovPresent(o->handle);
    if (FAILED(hr)) LogF(L"render: present failed 0x%08X (device 0x%08X)", (unsigned)hr, (unsigned)gpu.devStatus());

    EnterCriticalSection(&g_cs);
    for (auto* j : drawn) {
        j->frames++;
        if (!j->loggedFirst) {
            j->loggedFirst = true;
            LogF(L"  first frame %d ms after the event", (int)(GetTickCount() - j->eventTick));
        }
        if (j->notifyFrames > 0 && j->frames >= j->notifyFrames) {
            j->notifyFrames = 0;
            PostMessageW(g_main, WM_GENIE_FRAMES, j->id, 0);
        }
    }
    bool empty = o->jobs.empty();
    if (empty) o->needsClear = false; // the cleared frame has just been presented
    bool restack = o->restack;
    o->restack = false;
    LeaveCriticalSection(&g_cs);
    if (empty) {
        if (o->shown) { gpu.ovShow(o->handle, 0, nullptr); o->shown = false; }
    } else if (!o->shown || restack) {
        gpu.ovShow(o->handle, 1, InsertAfter()); // only once a frame exists
        o->shown = true;
    }
}

void IdleRelease() {
    ULONGLONG now = GetTickCount64();
    EnterCriticalSection(&g_cs);
    bool any = false;
    for (auto* o : g_overlays) if (!o->jobs.empty() || o->needsClear) any = true;
    if (any) { g_lastActive = now; LeaveCriticalSection(&g_cs); return; }
    if (!g_overlays.empty() && now - g_lastActive > kOverlayIdleMs) {
        for (auto* o : g_overlays) DestroyOverlay(o);
        g_overlays.clear();
        LogF(L"idle: overlays released");
    }
    LeaveCriticalSection(&g_cs);
    if (gpu.ready && now - g_lastActive > kDeviceIdleMs) {
        gpu.shutdown();
        gpu.ready = false;
        LogF(L"idle: GPU device released");
    }
    if (!gpu.ready && !g_trimmed && now - g_lastActive > kDeviceIdleMs) {
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); // hand the RAM back
        g_trimmed = true;
    }
}

DWORD WINAPI RenderThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    EnsureDevice(); // warm-up: the first device in a process costs ~1.5 s (driver load)
    g_lastActive = GetTickCount64();
    double last = NowMs();
    while (!g_stop) {
        std::vector<std::function<void()>> cmds;
        EnterCriticalSection(&g_cs);
        cmds.swap(g_cmds);
        LeaveCriticalSection(&g_cs);
        for (auto& c : cmds) c();
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }

        std::vector<Overlay*> busy;
        EnterCriticalSection(&g_cs);
        for (auto* o : g_overlays) if (!o->jobs.empty() || o->needsClear) busy.push_back(o);
        LeaveCriticalSection(&g_cs);
        if (busy.empty()) {
            MsgWaitForMultipleObjects(1, &g_wake, FALSE, 1000, QS_ALLINPUT);
            IdleRelease();
            last = NowMs();
            continue;
        }
        g_lastActive = GetTickCount64();
        double now = NowMs();
        double dt = std::min(now - last, 50.0); // a stalled frame must not skip the animation
        last = now;
        for (auto* o : busy) RenderOverlay(o, dt, now);
        DwmFlush(); // one frame per display refresh
    }
    return 0;
}
} // namespace

bool AnimStart() {
    InitializeCriticalSection(&g_cs);
    std::wstring path = ExeDir() + L"\\GenieRender.dll";
    gpu.dll = LoadLibraryW(path.c_str());
    if (!gpu.dll) { LogF(L"render: GenieRender.dll not found (%s)", path.c_str()); return false; }
#define LOADFN(f, n) gpu.f = (decltype(gpu.f))GetProcAddress(gpu.dll, n)
    LOADFN(init, "gr_init"); LOADFN(shutdown, "gr_shutdown"); LOADFN(ovCreate, "gr_overlay_create");
    LOADFN(ovDestroy, "gr_overlay_destroy"); LOADFN(ovShow, "gr_overlay_show"); LOADFN(ovBegin, "gr_overlay_begin");
    LOADFN(ovDraw, "gr_overlay_draw"); LOADFN(ovPresent, "gr_overlay_present"); LOADFN(texCreate, "gr_texture_create");
    LOADFN(texFree, "gr_texture_free"); LOADFN(devStatus, "gr_device_status");
#undef LOADFN
    if (!gpu.init || !gpu.ovCreate || !gpu.texCreate || !gpu.ovShow) { LogF(L"render: GenieRender.dll exports missing"); return false; }
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, RenderThread, nullptr, 0, &g_threadId);
    return g_thread != nullptr;
}

void AnimShutdown() {
    if (!g_thread) return;
    Invoke([] {
        for (auto* o : g_overlays) DestroyOverlay(o);
        g_overlays.clear();
        if (gpu.ready) gpu.shutdown();
        gpu.ready = false;
    });
    InterlockedExchange(&g_stop, 1);
    SetEvent(g_wake);
    WaitForSingleObject(g_thread, 2000);
}

uint32_t AnimPlay(HWND target, const Picture& pic, const RECT& content, const RECT& tb, int dir, bool hold, bool fadeIn,
                  uint32_t eventTick, int notifyFrames) {
    HMONITOR hm = MonitorFromRect(&content, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(hm, &mi);
    UINT dpix = 96, dpiy = 96;
    GetDpiForMonitor(hm, MDT_EFFECTIVE_DPI, &dpix, &dpiy);
    double scale = dpix / 96.0;
    RECT mon = mi.rcMonitor;

    // keep the target on this monitor (a button on another monitor's taskbar -> this monitor's edge)
    double tx = std::clamp((tb.left + tb.right) / 2.0, (double)mon.left, (double)mon.right - 1);
    double ty = std::clamp((tb.top + tb.bottom) / 2.0, (double)mon.top, (double)mon.bottom - 2);
    double mouth = std::clamp((tb.right - tb.left) * 0.7, 24 * scale, 72 * scale);

    uint32_t id = 0;
    Invoke([&] {
        if (!EnsureDevice()) return;
        Overlay* o = OverlayFor(mon);
        if (!o) return;
        HRESULT hr = 0;
        void* tex = gpu.texCreate(pic.px.data(), pic.w, pic.h, pic.w * 4, &hr);
        if (!tex) { LogF(L"render: texture upload failed 0x%08X", (unsigned)hr); return; }
        Job* j = new Job();
        j->target = target;
        j->ov = o;
        j->tex = tex;
        j->left = content.left - mon.left; j->top = content.top - mon.top;
        j->w = content.right - content.left; j->h = content.bottom - content.top;
        double cxl = tx - mon.left, cyl = ty - mon.top;
        j->contentAbove = cyl >= j->top + j->h / 2; // target below: flow down
        double regionTop = j->contentAbove ? j->top : std::min(cyl, j->top);
        double regionBottom = j->contentAbove ? std::max(cyl, j->top + j->h) : j->top + j->h;
        j->regionTop = regionTop;
        j->regionH = std::max(1.0, regionBottom - regionTop);
        double contentTopInRegion = j->top - regionTop;
        j->hidden = j->contentAbove ? j->regionH - contentTopInRegion : -(contentTopInRegion + j->h);
        j->targetDx = cxl - (j->left + j->w / 2);
        j->mouthSx = std::clamp(mouth / j->w, 0.01, 1.0);
        j->verts.resize(((size_t)(j->regionH / 2) + 4) * 8);
        j->dir = dir;
        j->dur = dir < 0 ? kMinimizeMs : kRestoreMs;
        j->t = dir < 0 ? 1 : 0;
        j->phase = hold ? Phase::Holding : Phase::Running;
        j->fadeIn = hold && fadeIn;
        j->opacity = j->fadeIn ? 0.f : 1.f;
        j->eventTick = eventTick;
        j->notifyFrames = notifyFrames;
        EnterCriticalSection(&g_cs);
        j->id = g_nextId++;
        o->jobs.push_back(j);
        o->restack = true; // re-check z-order for every new genie
        LeaveCriticalSection(&g_cs);
        id = j->id;
    });
    SetEvent(g_wake);
    return id;
}

void AnimRelease(uint32_t id) {
    EnterCriticalSection(&g_cs);
    if (Job* j = FindJob(id)) if (j->phase == Phase::Holding) { j->phase = Phase::Running; j->opacity = 1; }
    LeaveCriticalSection(&g_cs);
    SetEvent(g_wake);
}

void AnimReverse(uint32_t id, int dir) {
    EnterCriticalSection(&g_cs);
    if (Job* j = FindJob(id))
        if (j->phase == Phase::Running && j->dir != dir) { j->dir = dir; j->dur = dir < 0 ? kMinimizeMs : kRestoreMs; }
    LeaveCriticalSection(&g_cs);
    SetEvent(g_wake);
}

void AnimAbort(uint32_t id) {
    EnterCriticalSection(&g_cs);
    if (Job* j = FindJob(id)) j->phase = Phase::Landed;
    LeaveCriticalSection(&g_cs);
    SetEvent(g_wake);
}

void AnimLandedAck(uint32_t id) {
    EnterCriticalSection(&g_cs);
    if (Job* j = FindJob(id)) if (j->phase == Phase::Landing) { j->extraFrames = 0; j->fadeStart = -1; }
    LeaveCriticalSection(&g_cs);
    SetEvent(g_wake);
}

bool AnimBusy() {
    bool any = false;
    EnterCriticalSection(&g_cs);
    for (auto* o : g_overlays) if (!o->jobs.empty()) any = true;
    LeaveCriticalSection(&g_cs);
    return any;
}

void AnimIdleTick() { SetEvent(g_wake); }
