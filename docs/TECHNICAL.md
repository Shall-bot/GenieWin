# GenieWin: how it works

GenieWin has three parts:

| Part | What it does |
|---|---|
| `GenieWin.exe` (C#, .NET 10) | Tray app: decides when to animate, captures windows, finds taskbar buttons, installs and uninstalls itself |
| `GenieHook.dll` (`src/GenieHook/hook.c`) | Global `WH_CBT` + `WH_CALLWNDPROC` hook, loaded into other 64-bit apps |
| `GenieRender.dll` (`src/GenieRender/render.cpp`) | Direct3D 11 + DirectComposition renderer for the genie overlay |

Both DLLs are built with Zig (`build-native.ps1`, x64 and arm64), so no Visual Studio is needed.

## Why a hook

Windows has no public API to replace the DWM minimize animation, and its WinEvents
(`EVENT_SYSTEM_MINIMIZESTART`/`END`) arrive *after* the window is already gone or already shown.
An overlay that reacts to them is always at least one frame late: you see the window vanish or
pop up before the genie covers it. The hook runs inside the app's own thread and acts first.
The approach is inspired by
[ByteX420/Minimize-Effect-Windows](https://github.com/ByteX420/Minimize-Effect-Windows) (MIT).

### Minimize (`HCBT_MINMAX`, minimize command)

1. The hook asks GenieWin through a hidden "sink" window (`SendMessageTimeout`, 150 ms budget).
2. If GenieWin takes it, the hook **blocks** the native minimize.
3. GenieWin captures the still-visible window (see *Capture*), puts the genie on screen exactly
   over it, and waits until three frames have been presented.
4. GenieWin sends `GenieWin.DoMinimize` to the window. The hook's `CallWndProc` minimizes it for
   real, and the genie starts moving. There is no visible gap at any point.

### Restore (`HCBT_MINMAX`, restore command on an iconic window)

The hook asks GenieWin. If GenieWin takes it, the window is **cloaked** (`DWMWA_CLOAK`; this only
works from inside the window's own process) and reappears invisible. The genie flies out; when
it lands, GenieWin sends `GenieWin.Uncloak` and fades its last frame out over 90 ms on top of
the real window.

### App launch (first show)

The hook sees an app window's first show before it becomes visible (`WM_SHOWWINDOW`, or
`WM_WINDOWPOSCHANGING` with `SWP_SHOWWINDOW` for apps such as Edge and Explorer). It cloaks the
window. GenieWin waits about 200 ms for the first paint, captures it, and flies the genie out of
the app's taskbar button. Only unowned windows with a caption or system menu and at least
200×150 px are animated, and fullscreen windows are skipped.

### Safety

- If GenieWin doesn't answer within 150 ms, Windows does its normal thing.
- A cloaked window is uncloaked by GenieWin's 1.5 s timer, by the hook after 3 s, and when the
  hook unloads.
- **Games:** `DllMain` returns `FALSE` (so Windows doesn't load the hook) for processes under
  game-store folders (Steam, Epic, Riot, EA, Ubisoft, Battle.net, Rockstar, GOG, Xbox) and for
  well-known anti-cheat games and services. See `kNoHookPaths` and `kNoHookExes` in `hook.c`.
- **Load location:** GenieWin loads a per-build copy of the hook from `hook\` next to its exe,
  so a rebuilt DLL never collides with one still loaded in other apps.

### Fallback (32-bit apps, or no hook)

`SetWinEventHook` for minimize/restore. Pictures come from a background capture of the
foreground window (about once a second), because the window is already iconic when the event
arrives. On restore the window is hidden with `WS_EX_LAYERED` + alpha 0 until the genie lands.
About one frame of flicker remains at the start of a minimize.

## Capture

- **Screen copy first:** if no other visible window overlaps it, the window is copied straight
  from the screen (`BitBlt`). This keeps Windows 11 see-through backgrounds (Mica/Acrylic), which
  `PrintWindow` renders as solid.
- **Otherwise** `PrintWindow(PW_RENDERFULLCONTENT)`, and the genie fades in over 90 ms before the
  window is minimized underneath.
- Pictures are cropped to the DWM visible bounds, and the Windows 11 corners are rounded.
- Pictures of minimized windows are kept PNG-compressed in memory (`SnapshotCache`) for the
  restore. Nothing is written to disk.

## Taskbar target

UI Automation reads the buttons on `Shell_TrayWnd` / `Shell_SecondaryTrayWnd`, whose
AutomationId is `Appid: <AppUserModelID>`. This runs on a background MTA thread and is refreshed
every few seconds. A window is matched by window AUMID, then package AUMID, exe path, file
description or product name, then the app name in the window title (Electron apps). A button on
the window's own monitor is preferred. Without a match, the genie aims at the middle of the
taskbar.

## Rendering

- One click-through, topmost overlay per monitor (`WS_EX_TRANSPARENT | WS_EX_LAYERED |
  WS_EX_NOREDIRECTIONBITMAP`), with a premultiplied-alpha flip-model swap chain composited by
  DirectComposition. Nothing is copied back to the CPU.
- The overlay leaves out the monitor's bottom pixel row: a topmost window the size of the monitor
  makes Windows think a fullscreen app runs and switches on automatic Do not disturb.
- It sits below the author's PokéTray windows and above the taskbar (`ZOrder.cs`).
- A render thread builds the mesh from real elapsed time, presents, and waits for the next DWM
  frame (`DwmFlush`).
- The genie math: a sine funnel `s = (1 - cos(pi*k)) / 2` toward the target. The flow runs from
  t 0 to 0.74 with EaseInOutCubic, and the fan starts at `0.36 + 0.30k` and lasts 0.34. Minimize
  takes 520 ms and restore 560 ms. It is drawn as one continuous mesh with 2 px rows.
- The picture is mip-mapped and sampled anisotropically (no shimmer when the funnel squeezes
  text), and the mesh edges are anti-aliased in the pixel shader. There is no shadow; the
  renderer can draw one (`gr_overlay_shadow`), but it is switched off.
- The overlay swap chain is released after 8 s idle and recreated in about 5 ms.

Measured on an Intel iGPU at 1920×1200, 144 Hz: 0–1 late frames per animation and the longest
frame gap under 10 ms, for normal and maximized windows.

## Memory

Task Manager shows about 20 MB right after start and 60–110 MB after long use. Most of that is
.NET, WPF/WinForms and the Direct3D device.

A native host (no .NET) was prototyped in `spike/spike.cpp`. It reuses `GenieRender.dll` as-is:

| | Native spike |
|---|---|
| Idle, no GPU | 1.1 MB |
| GPU warm-up, first time per process | 1.5 s (driver load) |
| GPU warm-up after that | 31 ms |
| Upload 1920×1140 picture with mips | 1.4–2.1 ms |
| Longest frame gap | 7.5 ms |
| During an animation | ~55 MB |
| exe size | 222 KB |

This is the plan for v1.0. The GPU is warmed up while the mouse is over title-bar buttons or the
taskbar, and released when idle.

## Install and uninstall (`Installer.cs`)

The release setup is GenieWin itself, published as one self-contained file with both DLLs
embedded as resources. Run from anywhere other than the install folder, it offers to install:

- Per user, no admin rights, into `%LOCALAPPDATA%\Programs\GenieWin`, with a Start menu
  shortcut, `HKCU\...\Run\GenieWin`, and an uninstall entry under
  `HKCU\...\Uninstall\GenieWin`.
- Running a newer setup signals the running copy to quit (named event `GenieWin.Quit`) and
  updates it.
- `--uninstall` removes everything. It turns Windows' minimize animation back on if GenieWin
  turned it off, and deletes the folders after it exits. A hook DLL still loaded in some app is
  removed at the next sign-in through `RunOnce`.

Note for development: a terminal inside a packaged (MSIX) app, such as the Claude desktop app,
has its HKCU and AppData writes virtualized into that app's private copy, so Windows never sees
them. `install.ps1` therefore writes the startup entry and starts GenieWin through a short-lived
scheduled task.

## Source files

| File | Role |
|---|---|
| `App.xaml.cs` | Start-up routing (setup, uninstall, normal), tray icon and menu |
| `GenieController.cs` | Hook and WinEvent flows, eligibility, starting and reversing animations |
| `HookHost.cs` | Installs the hook, hosts the sink window, sends DoMinimize/Uncloak |
| `GenieOverlay.cs` | Render loop, `GenieJob` (mesh and timing), per-monitor `MonitorOverlay` |
| `GenieEngine.cs` | Easing helpers (the WPF slice engine class in it is legacy and unused) |
| `WindowCapture.cs` | Screen copy, `PrintWindow`, eligibility checks |
| `SnapshotCache.cs` | PNG-compressed pictures, background capture, prompt memory release |
| `TaskbarLocator.cs` | UI Automation taskbar button lookup |
| `ZOrder.cs` | Overlay stacking under PokéTray and above the taskbar |
| `WindowHider.cs` | Layered-alpha hiding for the fallback path |
| `Installer.cs`, `GlassDialog.cs`, `NoticeWindow.cs` | Setup, uninstall, first-run note |
| `Native.cs`, `Support.cs` | Win32 interop, log, settings, *Start with Windows* |
