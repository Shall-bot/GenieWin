# GenieWin

A genie animation for Windows 11, inspired by the macOS "genie" effect. When you minimize a
window it pours into its taskbar button; when you restore it, or open an app, it flows back
out. It runs as a small tray app.

> **Status: v1.0.** A small native app: about a 1 MB download, and under 2 MB of memory while
> idle. It has been tested mainly on the author's PC, so see [Known issues](#known-issues).
> Reports are welcome in Issues.

## ⬇️ Download

| Your PC | Download |
|---|---|
| **Most PCs** (Intel / AMD) | **[GenieWin-Setup-x64.exe](https://github.com/Shall-bot/GenieWin/releases/latest/download/GenieWin-Setup-x64.exe)** |
| ARM PCs (e.g. Snapdragon) | [GenieWin-Setup-arm64.exe](https://github.com/Shall-bot/GenieWin/releases/latest/download/GenieWin-Setup-arm64.exe) (untested) |

Not sure which one? Pick **x64**. Then:

1. Open the downloaded file. If Windows says **"Windows protected your PC"**, click
   **More info → Run anyway** (the file isn't code-signed).
2. Click **Install**. No admin rights are needed.
3. Look for the light-blue funnel icon in the taskbar corner (maybe under **^**), and click
   **Turn it off for me** when it asks about Windows' own minimize animation.

Already using v0.1? Run the new setup and click **Update**. It replaces v0.1 in place.

📖 **Step-by-step guide: [English](docs/GUIDE.md) ·
[Bahasa Indonesia](docs/PANDUAN.md)** · All versions: [Releases](https://github.com/Shall-bot/GenieWin/releases)

## Features

- Genie animation on **minimize**, **restore** and **app launch**, into and out of each app's
  own taskbar button.
- **No flashes or gaps** for 64-bit apps. A small hook lets GenieWin act *before* Windows
  minimizes or shows a window, so the real window never pops up early.
- **Keeps the look of see-through windows** (Windows 11 Mica, e.g. File Explorer) by copying
  what is on screen.
- **GPU-rendered** (Direct3D 11 + DirectComposition), paced to your display's refresh rate.
- **Light:** native Win32 code with no runtime to install. It releases the GPU after a minute
  without animations, so it uses about 1.5 MB of memory while idle.
- Per-user install with **no admin rights**, *Start with Windows*, and a normal uninstaller in
  Settings › Apps.
- Respects **Settings › Accessibility › Animation effects**: when that is off (reduced motion),
  GenieWin doesn't animate.

## Requirements

- Windows 11, 64-bit (x64). An ARM64 build is included but **untested**.
- Nothing else.

## Install

See [Download](#️-download) above. GenieWin installs for your account only, into
`%LOCALAPPDATA%\Programs\GenieWin`, and starts right away. Its icon (a light-blue funnel) is in
the taskbar corner; it may be under the **^** arrow.

### Turn off Windows' own minimize animation

Otherwise Windows plays its own zoom animation and you see both. On first start GenieWin offers
**Turn it off for me**, which changes only that one effect, and only when you click it.
Uninstalling GenieWin turns it back on. To do it yourself: **Win + R →
`SystemPropertiesPerformance` → Visual Effects → uncheck "Animate windows when minimizing and
maximizing"**.

## Usage

- **Left-click** the tray icon: turn the genie on or off.
- **Right-click** it for the menu: *Genie animations*, *Start with Windows*, *Quit*, and
  *Turn off Windows' own minimize animation* while that animation is still on.
- *Start with Windows* is a normal startup entry, so you can also switch it in
  Task Manager › Startup apps.

## Uninstall

Settings › Apps › Installed apps › **GenieWin** › Uninstall. This removes the app, its settings,
its startup and Start menu entries, and turns Windows' minimize animation back on if GenieWin
turned it off.

## Safety and privacy

- **How it works:** GenieWin loads a small DLL (`GenieHook.dll`) into other apps' processes
  through a standard Windows hook (`SetWindowsHookEx`). That is how it can step in before
  Windows minimizes or shows a window. Some **antivirus** tools flag this technique; you may need
  to allow GenieWin.
- **Games are excluded.** The hook refuses to load into games and anti-cheat software, so that
  anti-cheat systems never see it. This covers anything under Steam, Epic, Riot, EA, Ubisoft,
  Battle.net, Rockstar, GOG or Xbox game folders, plus well-known titles such as Valorant,
  Fortnite, Apex, CS2, Roblox and Genshin Impact. Even so, **quit GenieWin before playing
  online games with kernel anti-cheat** if you want to be completely safe.
- **Admin (elevated) apps are not touched** unless you run GenieWin as admin.
- **Nothing leaves your PC.** GenieWin has no network code. Window pictures for the animation
  are kept in memory only. A local log is written to `%LOCALAPPDATA%\GenieWin\genie.log`.

## Known issues

- **Memory:** about 1.5 MB while idle. During an animation it briefly uses about 80 MB for the
  GPU, and gives that back about a minute later.
- **32-bit apps** aren't hooked, so they minimize and open the normal Windows way, without a
  genie.
- **ARM64:** untested. On ARM64 PCs, x64 apps running under emulation aren't animated.
- **Not tested yet:** multiple monitors with mixed DPI, auto-hide taskbar, AMD/NVIDIA GPUs and
  low-end PCs. Reports are very welcome.
- At most 4 genies play at once. **Win + M** minimizes everything, so only the first 4 windows
  animate and the rest minimize normally.

## Build from source

Requirements: [Zig](https://ziglang.org) 0.17. No Visual Studio is needed.

```powershell
# hook and renderer DLLs (optional: prebuilt copies are in src/GenieHook/<arch> and src/GenieRender/<arch>)
powershell -ExecutionPolicy Bypass -File build-native.ps1 -Zig C:\path\to\zig.exe

# the app -> out\x64\GenieWin.exe and dist\GenieWin-Setup-x64.exe (add -Arch arm64 for ARM)
powershell -ExecutionPolicy Bypass -File src\native\build.ps1 -Zig C:\path\to\zig.exe
```

`out\<arch>\GenieWin.exe` runs as a portable copy, because the DLLs sit next to it. The same exe
without the DLLs next to it is the setup. How it all works is described in
[docs/TECHNICAL.md](docs/TECHNICAL.md). The v0.1 app (C#, .NET 10) is still in `src/GenieWin`
for reference.

## Credits

- The hook approach (block the native minimize, cloak the window from inside its own process)
  is inspired by [ByteX420/Minimize-Effect-Windows](https://github.com/ByteX420/Minimize-Effect-Windows)
  (MIT). GenieWin's code is its own.
- The genie curve comes from the author's PokéTray desktop pet.

## License

[MIT](LICENSE)
