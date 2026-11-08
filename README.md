# GenieWin (prototype)

A small tray app that plays a macOS-style **genie** animation when any app window is
minimized to its taskbar button, and the reverse when it is restored. It is separate from
PokéTray on purpose, so you can turn it off on its own. The genie engine is copied from
PokéTray's drawer (`GenieEngine.cs`).

## For other Windows 11 PCs: the setup file

```bash
powershell -ExecutionPolicy Bypass -File D:/Project/GenieWin/build-setup.ps1
```

This builds two self-contained installers into `dist\`; the .NET runtime is included, so the
other PC needs nothing else:

| File | For | Size |
|---|---|---|
| `GenieWin-Setup-x64.exe` | normal Intel/AMD PCs | ~66 MB |
| `GenieWin-Setup-arm64.exe` | ARM64 PCs (e.g. Snapdragon laptops) | ~62 MB |

On the other PC, double-click the setup file and click **Install**:

- It installs for that account only, with **no admin rights or UAC prompt**, into
  `%LOCALAPPDATA%\Programs\GenieWin`. It adds a Start menu entry and *Start with Windows*, plus
  an entry in **Settings › Apps › Installed apps**, which runs the uninstaller.
- Running a newer setup over an installed copy shows **Update**: it closes the running GenieWin
  first.
- On first start, if Windows' own minimize animation is on, GenieWin offers
  **Turn it off for me** (only that one effect, only on click). Uninstalling turns it back on.
- **Uninstall** removes the app, settings, logs, startup entry, Start menu entry and the
  Settings › Apps entry. A hook DLL that some app still has loaded is removed at the next
  sign-in (a one-time `RunOnce` cleanup).
- The native DLLs are embedded in the setup and written next to the installed exe. Rebuild them
  with `build-native.ps1` (Zig, both architectures).

Tested on this PC: install, update and uninstall from a setup in a temporary folder; the
installed copy hooked Explorer, Edge and Store Notepad and played the genie with 0–1 late
frames. **Not tested:** the ARM64 build (no ARM64 PC here) and a PC that has never had .NET.

Things another user may see:

- **SmartScreen ("Windows protected your PC")**, because the setup is not code-signed: click
  *More info → Run anyway*. Signing needs a code-signing certificate.
- **Antivirus** tools sometimes flag global window hooks (GenieHook.dll is one, like the
  reference project's).
- On **ARM64** PCs, x64 apps running under emulation are not hooked by the ARM64 build. They get
  the fallback path, which has about one frame of flicker at the start of a minimize.

## Install / update (this PC, from source)

```bash
powershell -ExecutionPolicy Bypass -File D:/Project/GenieWin/install.ps1
```

This publishes GenieWin into `D:\Project\GenieWin\publish`, stops a running copy, points
*Start with Windows* at `publish\GenieWin.exe`, and starts it. Run it again after code changes
to update the installed copy. `publish` is separate from `bin`, so cleaning or rebuilding never
breaks the installed app. It is also not under `AppData`, because Edge, Chrome and Explorer refuse
to load the hook DLL from there. Pass `-NoStartup` to leave the startup entry as it is.

For development builds:

```bash
"$LOCALAPPDATA/Microsoft/dotnet/dotnet.exe" build -c Release src/GenieWin/GenieWin.csproj
```

- No main window, only a tray icon (a light-blue funnel on a dark tile).
  - **Left-click** turns the genie on or off.
  - **Right-click** opens the menu: *Genie animations* (on/off), a status line, *Start with Windows*, *Setup help…*, *Quit*.
- **Start with Windows:** tray menu → *Start with Windows* (checkbox). It adds a per-user
  entry `GenieWin` under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` (no admin
  rights). It also appears in Task Manager → Startup apps, where it can be turned off too. If
  GenieWin is moved, the entry follows the new exe location the next time it starts. GenieWin
  never changes system settings by itself.
- Settings and a log are kept in `%LOCALAPPDATA%\GenieWin\` (`settings.json`, `genie.log`).

### Turn off Windows' own minimize animation (do it yourself)

Otherwise Windows plays its own zoom animation and you see both. On first start, if that
animation is on, GenieWin shows a one-time note (you can reopen it with *Setup help…*):

> Win + R → `SystemPropertiesPerformance` → Visual Effects → uncheck
> **"Animate windows when minimizing and maximizing"**.

Use that checkbox, not *Settings › Accessibility › Visual effects › Animation effects*.
That switch is Windows' "reduce motion" setting, and GenieWin respects it by not animating
at all. The *Open Performance Options* button only opens the dialog. You make the change there.

## How it works

### Gap-free path (64-bit apps): GenieHook.dll

`src/GenieHook/hook.c` is a small global `WH_CBT` + `WH_CALLWNDPROC` hook. The approach comes
from [ByteX420/Minimize-Effect-Windows](https://github.com/ByteX420/Minimize-Effect-Windows) (MIT).
It lets GenieWin act *before* Windows minimizes or restores a window:

- **Minimize:** on `HCBT_MINMAX` the hook asks GenieWin (150 ms budget). If GenieWin takes it,
  the native minimize is blocked. GenieWin captures the still-visible window, puts the genie on
  screen exactly over it, waits two frames, then asks the window's own thread to minimize. The
  genie only starts moving after that, so there is no gap.
- **Restore:** the hook asks GenieWin before an iconic window is restored. If yes, the window is
  cloaked (`DWMWA_CLOAK`, which only works from inside its own process) and reappears invisible.
  GenieWin uncloaks it when the genie lands, and keeps the genie up for one more frame, so
  there is no gap there either.
- **App launch (first open):** the hook also sees an app window's *first* show before it
  becomes visible (`WM_SHOWWINDOW`, or `WM_WINDOWPOSCHANGING` with `SWP_SHOWWINDOW` for apps such
  as Edge and Explorer that show windows with `SetWindowPos`). It cloaks the window. GenieWin
  waits ~200 ms for the first paint, captures the still-invisible window, and flies the genie out
  of its taskbar button. Only unowned windows with a caption or system menu, at least 200×150,
  are animated, which skips menus, tooltips and dialogs. Fullscreen windows (games) are skipped.
- **Safety:** if GenieWin doesn't answer, Windows does its normal thing. A cloaked window is
  uncloaked by GenieWin's 1.5 s safety timer, by the hook after 3 s, and when the hook unloads.
- **Load location matters:** GenieWin loads a per-build copy from `hook\` next to
  `GenieWin.exe`. Loaded from `%LOCALAPPDATA%`, Edge, Chrome and Explorer silently refused it.
- **Build:** `src/GenieHook/build.ps1` and `src/GenieRender/build.ps1`, which uses Zig at `D:\Tools\zig`. The DLL is copied
  next to `GenieWin.exe`. It stays loaded in apps until they process their next message after
  GenieWin quits, so close GenieWin before rebuilding the DLL.

### Fallback path (32-bit apps, or if the DLL is missing)

1. `SetWinEventHook` (out of context, skips its own process) listens for
   `EVENT_SYSTEM_FOREGROUND`, `MOVESIZEEND`, `MINIMIZESTART` and `MINIMIZEEND`.
2. **Pictures come from a cache.** When `MINIMIZESTART` arrives the window is already iconic, so
   it can't be captured at that point (confirmed in the log: `iconic=True`). GenieWin captures the
   foreground window with `PrintWindow(PW_RENDERFULLCONTENT)` on a worker thread: 250 ms after it
   gains focus, after a move or resize, and about once a second after that. Each picture is
   cropped to the DWM visible bounds and the Windows 11 corners are rounded off. The cache keeps
   up to 8 windows and 160 MB. Pictures of minimized windows are kept, because the restore needs them.
3. **Target.** UI Automation reads the buttons on `Shell_TrayWnd` and `Shell_SecondaryTrayWnd`
   (their AutomationId is `Appid: <AppUserModelID>`). The list is refreshed on a background MTA
   thread. A window is matched to a button by its window AUMID, then its package AUMID, then the
   exe path, then the file description or product name, then the app name in the window title
   (needed for Electron apps such as GitHub Desktop, whose exe calls itself "Electron"), preferring a button on the window's own monitor. If
   nothing matches, the target is the centre of the taskbar on the window's monitor.
4. **Overlay.** There is one transparent, click-through (`WS_EX_TRANSPARENT | WS_EX_LAYERED`),
   no-activate, topmost WPF window per monitor. It is created at start-up and parked at 1×1 px
   while idle, so it never covers fullscreen apps. An animation only grows it to the monitor
   and adds slices. Creating a window for each animation used to cost about 120 ms; the animation
   is now ready about 15 ms after the event (average 14 ms, worst 32 ms over 107 animations).
   `GenieEngine` cuts the picture into 2 device-px slices, each an `ImageBrush` with its own
   viewbox, and bends them along a sine funnel. One progress value is integrated per frame on
   `CompositionTarget.Rendering`. Minimize takes 520 ms and restore 560 ms. A restore that
   arrives during a minimize turns the running animation around.
5. **Hidden window during restore.** The moment `MINIMIZEEND` arrives, GenieWin makes the real
   window fully transparent (`WS_EX_LAYERED` + alpha 0; DWM cloaking isn't allowed across
   processes). The genie flies out, and when it lands exactly on the window, the window is
   restored to its original style and alpha. So nothing (window, shadow, white first paint)
   shows early. Every exit path puts windows back: animation end, reversal, disable, quit,
   unhandled error and process exit. If the window has no cached picture yet (for example it
   was minimized before GenieWin started), it is captured right then, while invisible.
   Windows that draw themselves with `UpdateLayeredWindow` can't be hidden, so they appear
   under the genie.

## What works (tested on this PC: Windows 11 26200, one 1920×1200 monitor, taskbar at the bottom)

| App | Minimize | Restore | Target |
| --- | --- | --- | --- |
| Notepad (Store app) | ✓ | ✓ | its taskbar button (package AUMID) |
| File Explorer | ✓ | ✓ | its button (`Microsoft.Windows.Explorer`) |
| Microsoft Edge | ✓ | ✓ | its button (`MSEdge`) |

The log shows 87–118 fps (average 111), which is the monitor's refresh rate. A leak run of
165 minimize/restore cycles on Edge (345 animations, none skipped) left GDI objects flat at 23,
USER objects at 36→39 and handles at 626→653. Private memory stays bounded at about 200–270 MB. Replaced pictures hold native memory that is
only freed by finalizers, so the cache forces a collection after ~190 MB of churn.

**Not tested:** the look with Windows' own animation turned off (it is still on here), multiple
monitors or mixed DPI, an auto-hide taskbar, elevated apps, and games.

## Rendering and memory

The genie is drawn by **`GenieRender.dll`** (`src/GenieRender/render.cpp`, built with Zig). It is a
Direct3D 11 renderer whose output goes to a DirectComposition swap chain in a click-through,
topmost overlay window. DWM composites it directly: there is no per-frame copy back to the CPU,
and frames are paced with `DwmFlush` on a dedicated render thread. The genie math is still
PokéTray's (sine funnel, flow 0–0.74 with EaseInOutCubic, fan from 0.36 + 0.30k over 0.34), but
it is drawn as one continuous mesh instead of 2 px slices.

Measured on this PC (Intel GPU, 1920×1200, 144 Hz panel):

| | WPF layered window (before) | GenieRender (now) |
|---|---|---|
| Late frames per animation | 12–19 (hitches 17–36 ms) | **0–1** (longest gap < 10 ms) |
| Maximized windows | 82–108 fps | **~144 fps** (every refresh) |
| Task Manager, idle | 21–41 MB | **~19 MB** right after start |
| Task Manager, in use | 150–270 MB | **60–78 MB** |
| Task Manager, idle after use | 150 MB | **~59 MB** (the D3D11 device stays loaded) |

How the memory stays low:

- WPF only draws the small notice window, in software mode, so its ~100 MB Direct3D 9 device is
  never created. The D3D11 device costs about 15 MB.
- The overlay swap chain (~18 MB) is destroyed after 8 s idle. Recreating it takes about 5 ms.
- 64-bit (hooked) apps are not captured in the background. They are captured at the moment they
  minimize.
- Pictures of minimized windows are kept as PNG (lossless, 10–20× smaller) and decoded on
  restore while the window is still invisible.
- Upload buffers use native memory that is freed right away. Pictures are released right after
  each animation (a GC runs only when no animation is playing). The runtime uses non-concurrent
  GC, `GCConserveMemory` and invariant globalization.

## Known limits

- **Close and open (launch) can't be animated.** On close the window is already gone when
  any event arrives. On launch it hasn't painted yet. Only minimize and restore are handled.
- **Windows' own animation can't be replaced**, only turned off by you (see above). No public
  API lets an app hook into DWM's animations.
- **Animation polish:** the picture is mip-mapped and sampled anisotropically (no shimmer when
  the funnel squeezes text), and the mesh edges are anti-aliased in the shader. The genie has
  no shadow. The renderer can draw one (`gr_overlay_shadow`), but it is switched off in
  `GenieController.Play`.
- **See-through windows (Mica/Acrylic, e.g. File Explorer):** `PrintWindow` renders their
  background as solid, so the genie used to jump from solid to see-through when the real window
  took over. On minimize, GenieWin now copies an uncovered window straight from the screen
  (`picture=screen` in the log), so the genie is exactly what was visible. If another window
  overlaps it (e.g. PokéTray's pet), it falls back to `PrintWindow` and the genie fades in over
  ~90 ms instead of cutting in.
- **Hand-over:** at the end of a restore or launch, the last genie frame fades out over ~90 ms
  with the real window already underneath. The window's own transparency and its Windows
  shadow then ease in instead of popping.
- **32-bit apps** aren't hooked (that would need a 32-bit DLL and helper). They use the fallback
  path, where about one frame of flicker remains at the start of minimize.
- **The hook DLL is loaded into every 64-bit app** while GenieWin runs, like the reference
  project. Some antivirus tools flag global hooks. Elevated apps aren't hooked.
- **The overlay never covers the whole monitor** (the bottom pixel row is left out). A topmost
  window the size of the monitor makes Windows think a fullscreen app is running, which turns on
  automatic Do not disturb and makes the bell next to the clock flicker.
  `SHQueryUserNotificationState` used to report "busy" during animations; it now stays at
  "accepts notifications".
- **With Windows' own animation on, it never looks seamless**: Windows' zoom and the genie play
  at the same time.
- **Stale picture.** The minimize picture can be up to ~1 s old.
- **Minimize needs a cached picture.** A window minimized without ever being focused (or with
  Win + M) gets no minimize genie. Restore no longer needs one.
- **App launch** is animated for 64-bit apps only (it needs the hook). It starts ~200 ms after
  the window would normally appear, because the genie needs the app's first painted frame.
- **If GenieWin is killed from Task Manager mid-restore** (a 0.5 s window), that app window can
  stay transparent. Minimizing and restoring it with GenieWin running, or restarting the app,
  brings it back. At most 4 genies play at once.
- **Elevated (admin) apps, protected processes, tool windows and cloaked windows are skipped**,
  unless GenieWin itself runs elevated. You can't run it elevated from the tray.
- **Fullscreen games and DirectX exclusive-fullscreen apps:** PrintWindow often returns black.
  Black pictures are detected and skipped, so these get no genie. Borderless-windowed games
  may work.
- **Multi-monitor:** the overlay stays on the window's monitor. If the matching button is on
  another monitor's taskbar, the target is clamped to the window's monitor edge. Mixed-DPI
  setups have **not** been tested.
- **Auto-hide taskbar:** the button rect from UIA may be off-screen while the taskbar is hidden.
  The genie then aims at the bottom edge of the monitor. Not tested.
- **Left, right or top taskbars** (Windows 10): the funnel is vertical only, so it bends toward
  the button but doesn't enter the taskbar from the side.
- **Cost:** about one PrintWindow of the foreground window per second. Some apps may flicker
  when captured. Not seen with Notepad, Explorer or Edge.
- **Reduced motion:** when Windows' *Animation effects* is off, GenieWin doesn't animate at all.

## Files

- `src/GenieWin/GenieEngine.cs`: reusable genie (slices, funnel, per-frame progress)
- `src/GenieWin/GenieOverlay.cs`: the click-through overlay window for one animation
- `src/GenieWin/GenieController.cs`: event hook, eligibility, start, reverse and clean-up of animations
- `src/GenieWin/SnapshotCache.cs`, `WindowCapture.cs`: worker-thread capture and cache
- `src/GenieWin/TaskbarLocator.cs`: UIA taskbar button lookup
- `src/GenieWin/App.xaml.cs`, `NoticeWindow.cs`: tray icon, menu, one-time note
