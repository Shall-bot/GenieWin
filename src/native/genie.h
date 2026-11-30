// GenieWin native host (v1.0): shared declarations.
// Pure Win32 + C++ (built with Zig). Reuses GenieHook.dll (hook) and GenieRender.dll (GPU).
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <stdint.h>
#include <string>
#include <vector>
#include <functional>

// ---------------------------------------------------------------- log / settings (main.cpp)
void LogF(const wchar_t* fmt, ...);
std::wstring DataDir();          // %LOCALAPPDATA%\GenieWin
std::wstring ExeDir();           // folder of GenieWin.exe

struct Settings {
    bool enabled = true;
    bool turnedOffSystemAnimation = false; // GenieWin turned Windows' minimize animation off
    bool noticeShown = false;
    void Load();
    void Save() const;
};

// ---------------------------------------------------------------- pictures (capture.cpp)
// Premultiplied BGRA, top-down, 4 bytes per pixel, physical pixels.
struct Picture {
    int w = 0, h = 0;
    RECT bounds{};          // visible bounds on screen
    bool exact = false;     // copied from the screen (keeps Mica/Acrylic transparency)
    ULONGLONG taken = 0;    // GetTickCount64
    std::vector<uint8_t> px;
};

RECT VisibleBounds(HWND h);
bool IsEligible(HWND h, bool requireVisible, std::wstring* why, bool ignoreCloak = false);
bool CaptureFromScreen(HWND h, Picture& out, std::wstring* why);  // only if nothing overlaps it
bool CapturePrintWindow(HWND h, Picture& out);
std::wstring WindowTitle(HWND h);
std::wstring WindowClass(HWND h);

// ---------------------------------------------------------------- picture cache (cache.cpp)
// Pictures of minimized windows, QOI-compressed (lossless), for the restore genie.
void CacheStore(HWND h, const Picture& p);      // compresses on a worker thread
bool CacheGet(HWND h, Picture& out);            // decodes
void CacheForget(HWND h);
void CachePurge();                              // drop dead windows
size_t CacheBytes();

// ---------------------------------------------------------------- taskbar (taskbar.cpp)
void TaskbarInit();
void TaskbarShutdown();
void TaskbarRefreshAsync();                     // rescan buttons on a worker thread
RECT TaskbarLocate(HWND h, const RECT& windowBounds, std::wstring* source);

// ---------------------------------------------------------------- renderer + genies (anim.cpp)
// Durations (ms) and the soft hand-over fade.
constexpr double kMinimizeMs = 520, kRestoreMs = 560, kFadeMs = 90;

bool AnimStart();                                // render thread + GPU warm-up
void AnimShutdown();
// Starts a genie. dir -1 = into the target (minimize), +1 = out of it (restore / launch).
// hold: shown at its start pose but frozen until AnimRelease (hook minimize).
// Returns a job id (0 on failure). The main window receives WM_GENIE_LANDED(id, hwnd) when the
// genie reaches its end, and WM_GENIE_FRAMES(id) once `notifyFrames` frames were presented.
uint32_t AnimPlay(HWND target, const Picture& pic, const RECT& content, const RECT& taskbarTarget,
                  int dir, bool hold, bool fadeIn, uint32_t eventTick, int notifyFrames);
void AnimRelease(uint32_t id);
void AnimReverse(uint32_t id, int dir);
void AnimAbort(uint32_t id);
void AnimLandedAck(uint32_t id);                 // real window revealed: fade the genie out
bool AnimBusy();
void AnimIdleTick();                             // called ~1/s by the main thread

#define WM_GENIE_LANDED  (WM_APP + 10)   // wParam = job id, lParam = target hwnd
#define WM_GENIE_FRAMES  (WM_APP + 11)   // wParam = job id
#define WM_GENIE_MINDONE (WM_APP + 12)   // wParam = job id, lParam = 1 if minimized
#define WM_GENIE_TRAY    (WM_APP + 13)
#define WM_GENIE_OPENGO  (WM_APP + 14)   // wParam = hwnd (launch genie: try capture now)

extern HWND g_main;                      // main (message) window

// ---------------------------------------------------------------- dark dialog (ui.cpp)
struct DialogImpl;
class Dialog {
public:
    Dialog(const std::wstring& title, const std::wstring& body);
    ~Dialog();
    void SetButtons(const std::vector<std::wstring>& buttons, int primary, std::function<void(int)> onClick);
    void SetStatus(const std::wstring& s);
    void SetBody(const std::wstring& s);
    void Show(bool inTaskbar);
    void RunModal();            // until the dialog is closed
    void Close();
    bool IsOpen() const;
    HWND Hwnd() const;
private:
    DialogImpl* d;
};

// ---------------------------------------------------------------- install (install.cpp)
#define GENIEWIN_VERSION L"1.0.0"
std::wstring InstallDir();      // %LOCALAPPDATA%\Programs\GenieWin
bool IsSetupRun();              // run from elsewhere, without the DLLs next to it
bool ExtractNativeDlls(const std::wstring& dir);
int RunSetup();                 // install / update dialog
int RunUninstall(bool quiet);
bool SetSystemMinimizeAnimationOn(bool on);
bool SystemMinimizeAnimationIsOn();

// ---------------------------------------------------------------- QOI (qoi.cpp)
std::vector<uint8_t> QoiEncode(const uint8_t* bgra, int w, int h);
bool QoiDecode(const std::vector<uint8_t>& data, int w, int h, std::vector<uint8_t>& bgra);
