# GenieWin user guide

GenieWin adds a genie animation to Windows 11. When you minimize a window it pours into its
taskbar button, and when you restore it or open an app, it flows back out.
[Bahasa Indonesia](PANDUAN.md)

## 1. Download

1. Download the setup file:
   - **Most PCs (Intel / AMD):**
     [GenieWin-Setup-x64.exe](https://github.com/Shall-bot/GenieWin/releases/latest/download/GenieWin-Setup-x64.exe)
   - **ARM PCs (e.g. Snapdragon):**
     [GenieWin-Setup-arm64.exe](https://github.com/Shall-bot/GenieWin/releases/latest/download/GenieWin-Setup-arm64.exe)
     (not tested yet)
2. Not sure which one? Open **Settings › System › About** and look at **System type**:
   "x64-based processor" means x64, and "ARM-based processor" means arm64.
3. Your browser may ask whether to keep the file, because few people have downloaded it yet.
   Choose **Keep**. In Edge: **⋯ › Keep › Show more › Keep anyway**.

## 2. Install

1. Open the downloaded file, `GenieWin-Setup-x64.exe`.
2. Windows may show **"Windows protected your PC"**. That is because the file isn't code-signed,
   which costs money; it doesn't mean the file is harmful. Click **More info**, then **Run anyway**.
3. A small window appears. Click **Install**.
   - No admin rights are needed. It installs for your account only, into
     `%LOCALAPPDATA%\Programs\GenieWin`.
   - It adds GenieWin to the Start menu and to *Start with Windows*.
4. GenieWin starts right away. Its icon is a **light-blue funnel** in the taskbar corner, next to
   the clock. If you don't see it, click the **^** arrow; you can drag the icon onto the taskbar
   to keep it visible.

## 3. First start: turn off Windows' own animation

Windows has its own minimize animation. If it stays on, you see both at once. GenieWin asks once:

- Click **Turn it off for me**. This changes only that one effect, and uninstalling GenieWin turns
  it back on.
- Or do it yourself: press **Win + R**, type `SystemPropertiesPerformance`, press Enter, and on
  the **Visual Effects** tab uncheck **"Animate windows when minimizing and maximizing"**.

Don't use *Settings › Accessibility › Visual effects › Animation effects* for this. That switch
means "reduce motion", and GenieWin respects it by not animating at all.

## 4. Use it

There's nothing to learn: minimize, restore and open windows as usual.

- **Minimize** (the **–** button, a taskbar click, or Win + ↓): the window pours into its
  taskbar button.
- **Restore** (a taskbar button click or Alt + Tab): it flows back out.
- **Open an app:** its window flows out of its taskbar button.

The tray icon:

| Action | What it does |
|---|---|
| **Left-click** | Turns the genie on or off |
| **Right-click** | Menu: *Genie animations*, *Start with Windows*, *Quit*, and *Turn off Windows' own minimize animation* while that animation is still on |

## 5. Update

Download the newest setup file and run it. It shows **Update**: click it, and GenieWin closes
the running copy and installs the new one. This also updates v0.1 to v1.0; v1.0 starts with
the genie on, whatever v0.1 was set to.

## 6. Uninstall

**Settings › Apps › Installed apps › GenieWin › ⋯ › Uninstall**, then confirm. This removes the
app, its settings, the startup entry and the Start menu entry. It also turns Windows' own
minimize animation back on if GenieWin turned it off.

## Troubleshooting

| Problem | What to do |
|---|---|
| No genie at all | Check that the tray icon exists and that *Genie animations* is checked. Also check that *Settings › Accessibility › Visual effects › Animation effects* is **on**. |
| I see two animations | Turn off Windows' own animation (step 3). |
| My antivirus blocks or deletes it | GenieWin uses a standard Windows hook, which some antivirus tools flag. Allow it in your antivirus, or uninstall if you're not comfortable. |
| An app or game doesn't animate | Games and admin apps are skipped on purpose (see below). 32-bit apps aren't supported yet. |
| The genie goes to the middle of the taskbar | The app's taskbar button wasn't recognized. Please report the app's name in [Issues](https://github.com/Shall-bot/GenieWin/issues). |
| It doesn't start with Windows | Right-click the tray icon and make sure *Start with Windows* is checked, and that GenieWin is enabled in *Task Manager › Startup apps*. |

## Safety

- GenieWin loads a small helper (`GenieHook.dll`) into other apps through a standard Windows
  hook, so it can act before a window is minimized or shown.
- **Games are excluded.** The helper never loads into games or anti-cheat software (Steam, Epic,
  Riot, EA, Ubisoft, Battle.net, Rockstar, GOG and Xbox games, Valorant, Fortnite, Roblox and
  others). To be completely safe, quit GenieWin before playing online games with kernel
  anti-cheat.
- **Admin apps are not touched.**
- **Nothing leaves your PC.** GenieWin has no network code. Window pictures for the animation
  stay in memory.

## Report a problem

Open an [Issue](https://github.com/Shall-bot/GenieWin/issues) and include:
- your Windows version (*Settings › System › About*),
- your PC or processor and GPU,
- what happened, and with which app.

The log at `%LOCALAPPDATA%\GenieWin\genie.log` helps too.
