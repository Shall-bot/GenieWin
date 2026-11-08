using System.Windows.Threading;
using static GenieWin.Native;

namespace GenieWin;

/// <summary>Hooks minimize/restore of all windows and drives the overlays.</summary>
internal sealed class GenieController : IDisposable
{
    private const int MaxConcurrent = 4;

    private readonly WinEventDelegate _proc; // must stay referenced while hooked
    private IntPtr _hook;
    private readonly SnapshotCache _cache = new();
    private readonly TaskbarLocator _taskbar = new();
    private readonly Dictionary<IntPtr, GenieJob> _active = new();
    private readonly Dictionary<string, MonitorOverlay> _overlays = new();
    private uint _eventTick;
    private readonly DispatcherTimer _tick;
    private readonly DispatcherTimer _focusDelay;
    private IntPtr _pendingFocus;
    private int _played, _skipped;

    // GenieHook.dll: lets us act before Windows minimizes/restores 64-bit app windows.
    private HookHost? _cbt;
    private readonly HashSet<IntPtr> _cloaked = new(); // reappeared cloaked, waiting for the genie

    public bool Enabled { get; private set; }

    public GenieController()
    {
        _proc = OnWinEvent;
        Microsoft.Win32.SystemEvents.DisplaySettingsChanged += (o, e) =>
            System.Windows.Application.Current?.Dispatcher.BeginInvoke(() => OnDisplaySettingsChanged(o, e));
        _tick = new DispatcherTimer(DispatcherPriority.Background) { Interval = TimeSpan.FromMilliseconds(1000) };
        _tick.Tick += (_, _) => OnTick();
        _focusDelay = new DispatcherTimer(DispatcherPriority.Background) { Interval = TimeSpan.FromMilliseconds(250) };
        _focusDelay.Tick += (_, _) =>
        {
            _focusDelay.Stop();
            CaptureIfEligible(_pendingFocus);
        };
    }

    public void SetEnabled(bool on)
    {
        if (on == Enabled) return;
        Enabled = on;
        if (on)
        {
            // FOREGROUND (0x03) … MINIMIZEEND (0x17) in one hook; the system events in between are rare.
            _hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, IntPtr.Zero, _proc, 0, 0,
                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            _tick.Start();
            _cbt ??= new HookHost { MinimizeRequested = OnHookMinimize, RestoreRequested = OnHookRestore, OpenRequested = OnHookOpen };
            _cbt.Install();
            _taskbar.RequestRefresh();
            CaptureIfEligible(GetForegroundWindow());
            Log.Write("enabled, hook=" + _hook);
        }
        else
        {
            if (_hook != IntPtr.Zero) UnhookWinEvent(_hook);
            _hook = IntPtr.Zero;
            _tick.Stop();
            _focusDelay.Stop();
            foreach (var o in _active.Values.ToList()) o.Abort();
            _active.Clear();
            foreach (var h in _cloaked.ToList()) _cbt?.Uncloak(h);
            _cloaked.Clear();
            _cbt?.Uninstall();
            WindowHider.RestoreAll();
            CloseOverlays();
            Log.Write("disabled");
        }
    }

    /// <summary>
    /// Background capture, only for windows the hook can't see (32-bit apps): for those the
    /// minimize event arrives when the window is already gone, so we need a recent picture.
    /// Hooked windows are captured at the moment they minimize, which costs no memory meanwhile.
    /// </summary>
    private void CaptureIfEligible(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero || IsIconic(hwnd)) return;
        if (IsHooked(hwnd)) return;
        if (!WindowCapture.IsEligible(hwnd, requireVisible: true, out _)) return;
        _cache.RequestWindow(hwnd);
    }

    private readonly Dictionary<uint, bool> _is64 = new();

    /// <summary>True when GenieHook.dll handles this window (hook installed and a 64-bit process).</summary>
    private bool IsHooked(IntPtr hwnd)
    {
        if (_cbt?.Installed != true) return false;
        GetWindowThreadProcessId(hwnd, out uint pid);
        if (!_is64.TryGetValue(pid, out bool is64))
        {
            is64 = !Is32BitProcess(pid);
            if (_is64.Count > 256) _is64.Clear();
            _is64[pid] = is64;
        }
        return is64;
    }

    private int _tickCount;
    private void OnTick()
    {
        _tickCount++;
        if (_active.Count == 0) CaptureIfEligible(GetForegroundWindow());
                ReleaseIdleOverlays();
        if (_tickCount % 3 == 0) _taskbar.RequestRefresh(); // buttons move when apps open or close
        if (_tickCount % 10 == 0)
        {
            _cache.Purge();
            var (w, bytes) = _cache.Stats();
            if (_tickCount % 60 == 0)
                Log.Write($"cache: {w} windows, {bytes / 1048576.0:0.0} MB compressed; played {_played}, skipped {_skipped}; " +
                          $"managed {GC.GetTotalMemory(false) / 1048576.0:0.0} MB");
        }
    }

    private void OnWinEvent(IntPtr hook, uint ev, IntPtr hwnd, int idObject, int idChild, uint thread, uint time)
    {
        if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || hwnd == IntPtr.Zero) return;
        _eventTick = time;
        try
        {
            switch (ev)
            {
                case EVENT_SYSTEM_FOREGROUND:
                    _pendingFocus = hwnd;
                    _focusDelay.Stop();
                    _focusDelay.Start();
                    _taskbar.RequestRefresh();
                    break;
                case EVENT_SYSTEM_MOVESIZEEND:
                    CaptureIfEligible(hwnd);
                    break;
                case EVENT_SYSTEM_MINIMIZESTART:
                    OnMinimize(hwnd);
                    break;
                case EVENT_SYSTEM_MINIMIZEEND:
                    OnRestore(hwnd);
                    break;
            }
        }
        catch (Exception ex) { Log.Write($"event {ev:X} failed: {ex}"); }
    }

    private static bool ReducedMotion => !ClientAreaAnimationOn();

    // ---- hook path (64-bit apps): we hear about minimize/restore before Windows acts ----

    /// <summary>
    /// Called from the window's own thread (blocked in SendMessageTimeout, 150 ms budget), so it
    /// must answer fast. Returning true blocks the native minimize; we then capture the window
    /// while it is still fully visible, put the genie on screen over it, and only then minimize it.
    /// </summary>
    private bool OnHookMinimize(IntPtr hwnd, int cmd)
    {
        if (!Enabled || ReducedMotion || _active.ContainsKey(hwnd) || _active.Count >= MaxConcurrent) return false;
        if (!WindowCapture.IsEligible(hwnd, requireVisible: true, out _)) return false;
        _eventTick = (uint)Environment.TickCount;
        System.Windows.Application.Current.Dispatcher.BeginInvoke(() => HookMinimize(hwnd, cmd), DispatcherPriority.Send);
        return true;
    }

    private async void HookMinimize(IntPtr hwnd, int cmd)
    {
        GenieJob? job = null;
        try
        {
            // Prefer an exact copy from the screen (keeps see-through Mica/Acrylic); PrintWindow otherwise.
            var snap = WindowCapture.CaptureFromScreen(hwnd, out string why) ?? WindowCapture.CaptureWindow(hwnd) ?? _cache.GetWindow(hwnd);
            if (snap != null)
            {
                var target = _taskbar.Locate(hwnd, snap.Bounds, out string src);
                Log.Write($"minimize (hook) {hwnd:X} '{TitleOf(hwnd)}' from {snap.Bounds} picture={(snap.Exact ? "screen" : "PrintWindow, " + why)} → {src} {target}");
                _cache.Store(hwnd, snap); // compressed in the background, for the restore
                _cache.MarkMinimized(hwnd);
                // An exact picture covers the window invisibly. A PrintWindow one may look different
                // (e.g. solid instead of see-through), so it fades in over the window first.
                job = Play(hwnd, snap, snap.Bounds, target, -1, hold: true, fadeIn: !snap.Exact);
                // the genie (showing the window exactly where it is) must be on screen first
                if (job != null)
                {
                    await job.WaitFramesAsync(3);
                    if (!snap.Exact) await Task.Delay((int)GenieJob.FadeMs);
                }
            }
            else Log.Write($"minimize (hook) {hwnd:X}: no picture, minimizing without genie");
        }
        catch (Exception ex) { Log.Write("hook minimize failed: " + ex.Message); }

        // Always minimize, whatever happened above: we blocked the native minimize.
        bool ok = _cbt != null && await _cbt.DoMinimizeAsync(hwnd, cmd);
        if (job == null) return;
        if (ok || IsIconic(hwnd)) job.Release();
        else { Log.Write($"minimize (hook) {hwnd:X}: window did not minimize"); job.Abort(); }
    }

    /// <summary>Returning true makes the window reappear cloaked (invisible) until the genie lands.</summary>
    private bool OnHookRestore(IntPtr hwnd, int cmd)
    {
        if (!Enabled || ReducedMotion) return false;
        if (!_active.ContainsKey(hwnd))
        {
            if (_active.Count >= MaxConcurrent) return false;
            if (!WindowCapture.IsEligible(hwnd, requireVisible: false, out _)) return false;
        }
        _cloaked.Add(hwnd);
        _eventTick = (uint)Environment.TickCount;
        // Safety net: if MINIMIZEEND never comes, don't leave the window invisible.
        var t = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(1500) };
        t.Tick += (_, _) =>
        {
            t.Stop();
            if (_cloaked.Contains(hwnd) && !_active.ContainsKey(hwnd)) { _cloaked.Remove(hwnd); _cbt?.Uncloak(hwnd); }
        };
        t.Start();
        return true;
    }

    /// <summary>
    /// A new app window is about to be shown for the first time (app launch). Returning true makes it
    /// appear cloaked; once it has painted we capture it and fly the genie out of its taskbar button.
    /// </summary>
    private bool OnHookOpen(IntPtr hwnd)
    {
        if (!Enabled || ReducedMotion || _active.ContainsKey(hwnd) || _active.Count >= MaxConcurrent) return false;
        if (!WindowCapture.IsEligible(hwnd, requireVisible: false, out string why))
        {
            Log.Write($"open {hwnd:X} [{ClassOf(hwnd)}] '{TitleOf(hwnd)}': not animated ({why})");
            return false;
        }
        _cloaked.Add(hwnd);
        _eventTick = (uint)Environment.TickCount;
        _taskbar.RequestRefresh(); // its button is probably brand new
        System.Windows.Application.Current.Dispatcher.BeginInvoke(() => HookOpen(hwnd), DispatcherPriority.Normal);
        return true;
    }

    private async void HookOpen(IntPtr hwnd)
    {
        try
        {
            // Give the app time to paint its first frame (it is invisible meanwhile).
            Snapshot? snap = null;
            int waited = 0;
            await Task.Delay(200); waited += 200;
            while (waited <= 900)
            {
                if (!IsWindow(hwnd) || !_cloaked.Contains(hwnd)) return;
                if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) snap = WindowCapture.CaptureWindow(hwnd);
                if (snap != null) break;
                await Task.Delay(80); waited += 80;
            }
            if (snap == null || !_cloaked.Contains(hwnd)) { Reveal(hwnd); Log.Write($"open {hwnd:X}: no picture, shown without genie"); return; }

            var bounds = WindowCapture.VisibleBounds(hwnd);
            var mon = MonitorFromRect(ref bounds, MONITOR_DEFAULTTONEAREST);
            var mi = new MONITORINFO { cbSize = System.Runtime.InteropServices.Marshal.SizeOf<MONITORINFO>() };
            GetMonitorInfo(mon, ref mi);
            if (bounds.Width >= mi.rcMonitor.Width && bounds.Height >= mi.rcMonitor.Height)
            { Reveal(hwnd); Skip(hwnd, "open", "fullscreen"); return; }

            var target = _taskbar.Locate(hwnd, bounds, out string src);
            if (src.Contains("fallback"))
            {
                // a just-launched app's taskbar button may not be scanned yet; the window is still
                // invisible, so wait for the refresh and look again
                await Task.Delay(150);
                target = _taskbar.Locate(hwnd, bounds, out src);
            }
            Log.Write($"open {hwnd:X} '{TitleOf(hwnd)}' [{ClassOf(hwnd)}] to {bounds} after {waited} ms ← {src}");
            _eventTick = (uint)Environment.TickCount;
            var job = Play(hwnd, snap, bounds, target, +1);
            if (job == null) Reveal(hwnd);
        }
        catch (Exception ex)
        {
            Log.Write("open failed: " + ex.Message);
            Reveal(hwnd);
        }
    }

    private static Task NextFrames(int n)
    {
        var tcs = new TaskCompletionSource();
        TimeSpan? last = null;
        int seen = 0;
        void OnRender(object? s, EventArgs e)
        {
            if (e is System.Windows.Media.RenderingEventArgs re)
            {
                if (last == re.RenderingTime) return;
                last = re.RenderingTime;
            }
            if (++seen < n) return;
            System.Windows.Media.CompositionTarget.Rendering -= OnRender;
            tcs.TrySetResult();
        }
        System.Windows.Media.CompositionTarget.Rendering += OnRender;
        return tcs.Task;
    }

    private void OnMinimize(IntPtr hwnd)
    {
        _cache.MarkMinimized(hwnd);
        if (_active.TryGetValue(hwnd, out var running)) { running.Reverse(-1); return; }

        if (!WindowCapture.IsEligible(hwnd, requireVisible: false, out string why)) { Skip(hwnd, "minimize", why); return; }
        if (ReducedMotion) { Skip(hwnd, "minimize", "reduced motion"); return; }
        if (_active.Count >= MaxConcurrent) { Skip(hwnd, "minimize", "too many at once"); return; }
        var snap = _cache.GetWindow(hwnd);
        if (snap == null) { Skip(hwnd, "minimize", "no picture yet"); return; }

        var target = _taskbar.Locate(hwnd, snap.Bounds, out string src);
        Log.Write($"minimize {hwnd:X} '{TitleOf(hwnd)}' iconic={IsIconic(hwnd)} from {snap.Bounds} " +
                  $"(picture {(DateTime.UtcNow - snap.TakenUtc).TotalMilliseconds:0} ms old) → {src} {target}");
        Play(hwnd, snap, snap.Bounds, target, -1, null);
    }

    private void OnRestore(IntPtr hwnd)
    {
        _cache.MarkRestored(hwnd);
        if (_active.TryGetValue(hwnd, out var running))
        {
            // still minimizing: hide the window again and fly the genie back out
            if (!_cloaked.Contains(hwnd)) WindowHider.Hide(hwnd);
            running.Reverse(+1);
            return;
        }

        if (!WindowCapture.IsEligible(hwnd, requireVisible: false, out string why, ignoreCloak: _cloaked.Contains(hwnd))) { Reveal(hwnd); Skip(hwnd, "restore", why); return; }
        if (ReducedMotion) { Reveal(hwnd); Skip(hwnd, "restore", "reduced motion"); return; }
        if (_active.Count >= MaxConcurrent) { Reveal(hwnd); Skip(hwnd, "restore", "too many at once"); return; }

        // First thing: make the real window transparent, before Windows composes it on screen.
        // It stays invisible until the genie has landed exactly where it is.
        bool cloaked = _cloaked.Contains(hwnd); // the hook already made it invisible in-process
        bool hidden = cloaked || WindowHider.Hide(hwnd);

        var now = WindowCapture.VisibleBounds(hwnd);
        var snap = _cache.GetWindow(hwnd);
        string pic = snap != null ? $"cached {(DateTime.UtcNow - snap.TakenUtc).TotalMilliseconds:0} ms old" : "";
        if (snap == null && hidden)
        {
            // Never captured (e.g. minimized before GenieWin started): the window is restored but
            // invisible, so it can be captured right now.
            snap = WindowCapture.CaptureWindow(hwnd);
            pic = "captured now";
        }
        if (snap == null) { Reveal(hwnd); Skip(hwnd, "restore", "no picture"); return; }

        // The window may come back at a different size (e.g. restored to maximized); stretch to it.
        var content = (!IsIconic(hwnd) && now.Width > 40 && now.Height > 30) ? now : snap.Bounds;
        var target = _taskbar.Locate(hwnd, content, out string src);
        Log.Write($"restore {hwnd:X} '{TitleOf(hwnd)}' to {content} picture {pic}, window hidden={(cloaked ? "cloaked" : hidden.ToString())} ← {src}");
        Play(hwnd, snap, content, target, +1, null);
        if (!_active.ContainsKey(hwnd)) Reveal(hwnd); // not played after all
        // refresh the picture once the window has repainted
        _pendingFocus = hwnd;
        _focusDelay.Stop();
        _focusDelay.Start();
    }

    /// <summary>Makes a hidden window visible again, whichever way it was hidden.</summary>
    private void Reveal(IntPtr hwnd)
    {
        if (_cloaked.Remove(hwnd)) _cbt?.Uncloak(hwnd);
        else WindowHider.Show(hwnd);
    }

    private void Skip(IntPtr hwnd, string what, string why)
    {
        _skipped++;
        Log.Write($"skip {what} {hwnd:X} '{TitleOf(hwnd)}' [{ClassOf(hwnd)}]: {why}");
    }

    private GenieJob? Play(IntPtr hwnd, Snapshot snap, RECT content, RECT target, int dir, Snapshot? backdrop = null, bool hold = false, bool fadeIn = false)
    {
        // Overlay = window ∪ target, clipped to the window's monitor.
        var mon = MonitorFromRect(ref content, MONITOR_DEFAULTTONEAREST);
        var mi = new MONITORINFO { cbSize = System.Runtime.InteropServices.Marshal.SizeOf<MONITORINFO>() };
        GetMonitorInfo(mon, ref mi);
        var m = mi.rcMonitor;
        var b = new RECT
        {
            Left = Math.Max(m.Left, Math.Min(content.Left, target.Left) - 8),
            Top = Math.Max(m.Top, Math.Min(content.Top, target.Top) - 8),
            Right = Math.Min(m.Right, Math.Max(content.Right, target.Right) + 8),
            Bottom = Math.Min(m.Bottom, Math.Max(content.Bottom, target.Bottom) + 8)
        };
        // keep the target on this monitor (taskbar of another monitor → this monitor's edge)
        target.Left = Math.Clamp(target.Left, b.Left, b.Right - 1);
        target.Right = Math.Clamp(target.Right, b.Left + 1, b.Right);
        target.Top = Math.Clamp(target.Top, b.Top, b.Bottom - 1);
        target.Bottom = Math.Clamp(target.Bottom, b.Top + 1, b.Bottom);
        if (b.Width < 10 || b.Height < 10) { Skip(hwnd, "play", "off-screen"); return null; }

        var overlay = OverlayFor(m);
        _played++;
        GenieJob? job = null;
        Interlocked.Increment(ref Memory.Active);
        _lastAnimation = DateTime.UtcNow;
        // no genie shadow (turned off at the user's request; the renderer still supports one)
        const bool shadow = false;
        job = overlay.Play(snap, content, target, dir, backdrop, _eventTick, hold, shadow, fadeIn, () =>
        {
            Reveal(hwnd); // the genie has landed on the window (or it is minimized again)
            if (_active.TryGetValue(hwnd, out var j) && j == job) _active.Remove(hwnd);
            Interlocked.Decrement(ref Memory.Active);
            _lastAnimation = DateTime.UtcNow;
            Memory.ReleaseSoon(); // free the picture now rather than whenever the GC runs
        });
        if (job == null)
        {
            Interlocked.Decrement(ref Memory.Active);
            Skip(hwnd, "play", "renderer unavailable");
            return null;
        }
        if (!job.Finished) _active[hwnd] = job;
        return job;
    }

    // ---- persistent overlays, one per monitor ----

    private static string Key(RECT r) => $"{r.Left},{r.Top},{r.Width},{r.Height}";

    private MonitorOverlay OverlayFor(RECT monitor)
    {
        if (!_overlays.TryGetValue(Key(monitor), out var o))
        {
            o = new MonitorOverlay(monitor);
            o.Prepare();
            _overlays[Key(monitor)] = o;
        }
        return o;
    }

    private DateTime _lastAnimation = DateTime.UtcNow;
    private const int IdleReleaseSeconds = 8;

    /// <summary>
    /// Each overlay holds a monitor-sized swap chain (two buffers, ~18 MB at 1920×1200). After a
    /// quiet spell they are destroyed and the memory goes back; the next genie recreates them in a
    /// few milliseconds (logged as "overlay ... ready in N ms").
    /// </summary>
    private void ReleaseIdleOverlays()
    {
        if (_active.Count > 0) { _lastAnimation = DateTime.UtcNow; return; }
        if (_overlays.Count == 0 || (DateTime.UtcNow - _lastAnimation).TotalSeconds < IdleReleaseSeconds) return;
        CloseOverlays();
        Memory.ReleaseSoon();
        Log.Write("idle: overlays released");
    }

    private void PrepareOverlays()
    {
        foreach (var scr in System.Windows.Forms.Screen.AllScreens)
        {
            var b = scr.Bounds; // physical px (per-monitor DPI aware process)
            OverlayFor(new RECT { Left = b.Left, Top = b.Top, Right = b.Right, Bottom = b.Bottom });
        }
    }

    private void CloseOverlays()
    {
        foreach (var o in _overlays.Values) { o.AbortAll(); o.Close(); }
        _overlays.Clear();
    }

    private void OnDisplaySettingsChanged(object? sender, EventArgs e)
    {
        if (!Enabled) return;
        foreach (var j in _active.Values.ToList()) j.Abort();
        _active.Clear();
        CloseOverlays(); // recreated on the next animation
        Log.Write("displays changed: overlays rebuilt");
    }

    public void Dispose()
    {
        SetEnabled(false);
        _cbt?.Dispose();
        _cache.Dispose();
        _taskbar.Dispose();
    }
}

