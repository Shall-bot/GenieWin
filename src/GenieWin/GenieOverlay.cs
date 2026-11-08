using System.Collections.Concurrent;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using static GenieWin.Native;

namespace GenieWin;

/// <summary>Calls into GenieRender.dll (Direct3D 11 + DirectComposition). Render thread only.</summary>
internal static class Gpu
{
    private const string Dll = "GenieRender.dll";
    [DllImport(Dll)] public static extern int gr_init();
    [DllImport(Dll)] public static extern void gr_shutdown();
    [DllImport(Dll)] public static extern IntPtr gr_overlay_create(int x, int y, int w, int h, out int hr);
    [DllImport(Dll)] public static extern void gr_overlay_destroy(IntPtr o);
    [DllImport(Dll)] public static extern void gr_overlay_show(IntPtr o, int show, IntPtr insertAfter);
    [DllImport(Dll)] public static extern void gr_overlay_begin(IntPtr o);
    [DllImport(Dll)] public static extern int gr_overlay_draw(IntPtr o, IntPtr tex, float[] verts, int count, float opacity);
    [DllImport(Dll)] public static extern int gr_overlay_present(IntPtr o);
    [DllImport(Dll)] public static extern int gr_overlay_shadow(IntPtr o, float x, float y, float w, float h,
        float radius, float sigma, float opacity, float offsetY);
    [DllImport(Dll)] public static extern IntPtr gr_texture_create(IntPtr pixels, int w, int h, int stride, out int hr);
    [DllImport(Dll)] public static extern void gr_texture_free(IntPtr t);
    [DllImport(Dll)] public static extern int gr_device_status();
    [DllImport("dwmapi.dll")] public static extern int DwmFlush();
}

/// <summary>
/// One render thread for all genies. It owns the GPU device and the overlay windows (and pumps
/// their messages), builds each genie's mesh from real elapsed time, presents, then waits for
/// the next DWM composition (DwmFlush), so frames are paced exactly to the display.
/// </summary>
internal static class RenderLoop
{
    private static readonly object Gate = new();
    private static readonly ConcurrentQueue<Action> Commands = new();
    private static readonly AutoResetEvent Wake = new(false);
    private static readonly List<MonitorOverlay> Overlays = new();
    private static Thread? _thread;
    private static System.Windows.Threading.Dispatcher? _ui;

    public static bool Ready { get; private set; }
    public static object Lock => Gate;

    public static bool Start()
    {
        if (_thread != null) return Ready;
        _ui = System.Windows.Application.Current.Dispatcher;
        var started = new ManualResetEventSlim();
        _thread = new Thread(() => Run(started)) { IsBackground = true, Name = "GenieWin render", Priority = ThreadPriority.AboveNormal };
        _thread.Start();
        started.Wait();
        return Ready;
    }

    /// <summary>Runs <paramref name="a"/> on the render thread and waits for it.</summary>
    public static void Invoke(Action a)
    {
        if (Thread.CurrentThread == _thread) { a(); return; }
        using var done = new ManualResetEventSlim();
        Exception? error = null;
        Commands.Enqueue(() => { try { a(); } catch (Exception ex) { error = ex; } finally { done.Set(); } });
        Wake.Set();
        done.Wait();
        if (error != null) throw error;
    }

    public static void Post(Action a)
    {
        Commands.Enqueue(a);
        Wake.Set();
    }

    public static void Kick() => Wake.Set();

    public static void UI(Action a) => _ui?.BeginInvoke(a);

    internal static void Register(MonitorOverlay o) { lock (Gate) Overlays.Add(o); }
    internal static void Unregister(MonitorOverlay o) { lock (Gate) Overlays.Remove(o); }

    private static void Run(ManualResetEventSlim started)
    {
        try
        {
            int hr = Gpu.gr_init();
            Ready = hr >= 0;
            Log.Write(Ready ? "render: Direct3D 11 + DirectComposition ready" : $"render: GPU init failed 0x{hr:X8}, no animations");
        }
        catch (Exception ex) { Log.Write("render: " + ex.Message); }
        started.Set();
        if (!Ready) return;

        var clock = Stopwatch.StartNew();
        double last = clock.Elapsed.TotalMilliseconds;
        var wait = new[] { Wake.SafeWaitHandle.DangerousGetHandle() };
        while (true)
        {
            while (Commands.TryDequeue(out var cmd))
            {
                try { cmd(); } catch (Exception ex) { Log.Write("render command failed: " + ex.Message); }
            }
            Pump();

            MonitorOverlay[] busy;
            lock (Gate) busy = Overlays.Where(o => o.HasWork).ToArray();
            if (busy.Length == 0)
            {
                MsgWaitForMultipleObjects(1, wait, false, 1000, 0x04FF /* QS_ALLINPUT */);
                last = clock.Elapsed.TotalMilliseconds;
                continue;
            }

            double now = clock.Elapsed.TotalMilliseconds;
            double dt = Math.Min(now - last, 50); // a stalled frame should not skip the animation
            last = now;
            foreach (var o in busy)
            {
                try { o.RenderFrame(dt, now); }
                catch (Exception ex) { Log.Write("render frame failed: " + ex.Message); }
            }
            Gpu.DwmFlush(); // wait for the compositor: one frame per display refresh
        }
    }

    private static void Pump()
    {
        while (PeekMessage(out var msg, IntPtr.Zero, 0, 0, 1 /* PM_REMOVE */))
        {
            TranslateMessage(ref msg);
            DispatchMessage(ref msg);
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MSG { public IntPtr hwnd; public uint message; public IntPtr wParam, lParam; public uint time; public POINT pt; public uint priv; }
    [DllImport("user32.dll")] private static extern bool PeekMessage(out MSG m, IntPtr h, uint min, uint max, uint remove);
    [DllImport("user32.dll")] private static extern bool TranslateMessage(ref MSG m);
    [DllImport("user32.dll")] private static extern IntPtr DispatchMessage(ref MSG m);
    [DllImport("user32.dll")] private static extern uint MsgWaitForMultipleObjects(uint n, IntPtr[] handles, bool all, uint ms, uint mask);
}

/// <summary>
/// One genie: a picture on the GPU, its geometry, and its progress t (0 = inside the target,
/// 1 = full window). The math is PokéTray's genie, drawn as one continuous mesh instead of 2 px
/// slices (smoother funnel edges):
///  - sine funnel s = (1 - cos(pi*k)) / 2 towards the target (k = 0 far edge, 1 target)
///  - flow (t 0 to 0.74, EaseInOutCubic): the content slides through the funnel
///  - fan (start 0.36 + 0.30k, duration 0.34): the funnel relaxes into the rectangle
/// State is guarded by <see cref="RenderLoop.Lock"/>; the render thread advances it.
/// </summary>
internal sealed class GenieJob
{
    public const double MinimizeMs = 520;
    public const double RestoreMs = 560;
    /// <summary>Soft hand-over between the genie and the real window (it may differ in transparency or shadow).</summary>
    public const double FadeMs = 90;
    private const double StepPx = 2; // mesh row spacing (physical px)

    private enum Phase { Holding, Running, Landing, Landed }

    private readonly MonitorOverlay _owner;
    private IntPtr _texture;
    private double _t, _durMs;
    private int _dir;
    private Phase _phase;
    private int _extraFrames;
    private Action? _onFinished;
    private readonly List<(int frames, TaskCompletionSource tcs)> _frameWaiters = new();

    // geometry (overlay pixels)
    private double _left, _top, _w, _h, _regionTop, _regionH, _hidden, _targetDx, _mouthSx;
    private bool _contentAbove;
    private float[] _verts = Array.Empty<float>();
    private bool _shadow;
    private double _scale = 1;
    private bool _fadeIn;
    private double _fadeStart = -1;
    private float _opacity = 1;
    internal float Opacity => _opacity;

    // statistics
    public uint EventTick;
    private int _frames;
    private double _startMs = -1, _lastFrameMs = -1, _maxGap;
    private int _late;
    private bool _loggedFirst;

    public int Direction { get { lock (RenderLoop.Lock) return _dir; } }
    public bool Finished { get; private set; }
    internal bool Done => _phase == Phase.Landed;
    internal IntPtr Texture => _texture;

    internal GenieJob(MonitorOverlay owner) => _owner = owner;

    internal bool Build(Snapshot picture, Rect content, Point target, double mouth, int dir, bool hold, bool shadow, double scale, bool fadeIn, Action onFinished)
    {
        _shadow = shadow;
        _fadeIn = hold && fadeIn;
        _opacity = _fadeIn ? 0 : 1;
        _scale = scale;
        _texture = Upload(picture.Image);
        if (_texture == IntPtr.Zero) return false;
        _onFinished = onFinished;
        _left = content.X; _top = content.Y; _w = content.Width; _h = content.Height;
        _contentAbove = target.Y >= content.Top + content.Height / 2; // target below: flow down
        double regionTop = _contentAbove ? content.Top : Math.Min(target.Y, content.Top);
        double regionBottom = _contentAbove ? Math.Max(target.Y, content.Bottom) : content.Bottom;
        _regionTop = regionTop;
        _regionH = Math.Max(1, regionBottom - regionTop);
        double contentTopInRegion = content.Top - regionTop;
        _hidden = _contentAbove ? _regionH - contentTopInRegion : -(contentTopInRegion + content.Height);
        _targetDx = target.X - (content.Left + content.Width / 2);
        _mouthSx = Math.Clamp(mouth / content.Width, 0.01, 1);
        _verts = new float[((int)(_regionH / StepPx) + 4) * 8];

        _dir = dir;
        _durMs = dir < 0 ? MinimizeMs : RestoreMs;
        _t = dir < 0 ? 1 : 0;
        _phase = hold ? Phase.Holding : Phase.Running;
        return true;
    }

    /// <summary>Starts a held animation (the real window has now been minimized underneath).</summary>
    public void Release()
    {
        lock (RenderLoop.Lock) if (_phase == Phase.Holding) _phase = Phase.Running;
        RenderLoop.Kick();
    }

    /// <summary>Turns a running animation around (e.g. restore clicked while it was still minimizing).</summary>
    public void Reverse(int dir)
    {
        lock (RenderLoop.Lock)
        {
            if (Finished || _phase >= Phase.Landing || dir == _dir) return;
            _dir = dir;
            _durMs = dir < 0 ? MinimizeMs : RestoreMs;
            _phase = Phase.Running;
        }
        RenderLoop.Kick();
    }

    /// <summary>Immediate teardown (disable / quit / failure). Runs the finish callback.</summary>
    public void Abort()
    {
        Action? cb;
        lock (RenderLoop.Lock)
        {
            if (Finished) return;
            Finished = true;
            _phase = Phase.Landed;
            cb = _onFinished;
            _onFinished = null;
        }
        cb?.Invoke();
        _owner.Remove(this);
    }

    /// <summary>Completes once <paramref name="n"/> frames of this genie have been presented.</summary>
    public Task WaitFramesAsync(int n)
    {
        var tcs = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        lock (RenderLoop.Lock)
        {
            if (Finished) tcs.TrySetResult();
            else _frameWaiters.Add((_frames + n, tcs));
        }
        RenderLoop.Kick();
        return tcs.Task;
    }

    /// <summary>Render thread, under the lock: advance and build this frame's mesh. Returns vertex count.</summary>
    internal int Advance(double dt, double nowMs, out float[] verts)
    {
        verts = _verts;
        if (_phase == Phase.Running)
        {
            if (_startMs < 0) _startMs = nowMs;
            else
            {
                double gap = nowMs - _lastFrameMs;
                _maxGap = Math.Max(_maxGap, gap);
                if (gap > 13) _late++; // a 120 Hz frame is 8.3 ms
                _t = GenieEngine.Clamp01(_t + _dir * dt / _durMs);
            }
            _lastFrameMs = nowMs;
            if ((_dir > 0 && _t >= 1) || (_dir < 0 && _t <= 0))
            {
                _phase = Phase.Landing;
                _extraFrames = -1; // until the UI callback has run
                var cb = _onFinished;
                _onFinished = null;
                LogDone(nowMs);
                // Reveal the real window first (UI thread). This last frame stays up until that has
                // happened plus one more composed frame, so there is never a gap.
                RenderLoop.UI(() =>
                {
                    try { cb?.Invoke(); }
                    finally
                    {
                        lock (RenderLoop.Lock) _extraFrames = 1;
                        RenderLoop.Kick();
                    }
                });
            }
        }
        else if (_phase == Phase.Holding && _fadeIn)
        {
            // fade in over the still-visible real window before it is minimized underneath
            if (_fadeStart < 0) _fadeStart = nowMs;
            _opacity = (float)GenieEngine.Clamp01((nowMs - _fadeStart) / FadeMs);
            if (_opacity >= 1) { _fadeIn = false; _fadeStart = -1; }
        }
        else if (_phase == Phase.Landing && _extraFrames >= 0)
        {
            // The real window is visible underneath now: fade the last frame out so its own
            // transparency (Mica) and shadow ease in instead of popping.
            if (_fadeStart < 0) _fadeStart = nowMs;
            _opacity = (float)(1 - GenieEngine.Clamp01((nowMs - _fadeStart) / FadeMs));
            if (_opacity <= 0)
            {
                _phase = Phase.Landed;
                Finished = true;
                return 0;
            }
        }
        return BuildMesh(_t);
    }

    /// <summary>
    /// Soft Windows-11-like shadow around the window's final rectangle. Like PokéTray's tray shadow,
    /// it fades in over the last stretch of the pose (t 0.72 to 1), so the real window's own
    /// shadow takes over without a pop on restore, and fades out instead of vanishing on minimize.
    /// </summary>
    internal bool ShadowParams(out float x, out float y, out float w, out float h, out float radius,
                               out float sigma, out float opacity, out float offsetY)
    {
        x = (float)_left; y = (float)_top; w = (float)_w; h = (float)_h;
        radius = (float)(8 * _scale);
        sigma = (float)(9 * _scale);
        offsetY = (float)(3 * _scale);
        opacity = _shadow ? (float)(0.30 * GenieEngine.SmoothStep(GenieEngine.Clamp01((_t - 0.72) / 0.28))) : 0f;
        return opacity > 0.001f;
    }

    /// <summary>Render thread, under the lock.</summary>
    internal void Presented()
    {
        _frames++;
        if (!_loggedFirst)
        {
            _loggedFirst = true;
            Log.Write($"  first frame {unchecked(Environment.TickCount - (int)EventTick)} ms after the event");
        }
        for (int i = _frameWaiters.Count - 1; i >= 0; i--)
            if (_frames >= _frameWaiters[i].frames) { _frameWaiters[i].tcs.TrySetResult(); _frameWaiters.RemoveAt(i); }
    }

    /// <summary>Render thread.</summary>
    internal void Free()
    {
        lock (RenderLoop.Lock)
        {
            foreach (var w in _frameWaiters) w.tcs.TrySetResult();
            _frameWaiters.Clear();
        }
        if (_texture != IntPtr.Zero) Gpu.gr_texture_free(_texture);
        _texture = IntPtr.Zero;
    }

    private void LogDone(double nowMs)
    {
        double ms = nowMs - _startMs;
        Log.Write($"genie {(_dir < 0 ? "minimize" : "restore")} done: {_frames} frames in {ms:0} ms " +
                  $"({_frames * 1000 / Math.Max(1, ms):0} fps, longest gap {_maxGap:0.0} ms, {_late} late)");
    }

    private int BuildMesh(double t)
    {
        double flow = GenieEngine.EaseInOutCubic(GenieEngine.Clamp01(t / 0.74));
        double offset = _hidden * (1 - flow);
        double y0 = _top + offset;  // where content row 0 is at this pose
        double a = Math.Max(_regionTop, y0), b = Math.Min(_regionTop + _regionH, y0 + _h);
        if (b <= a) return 0;

        int n = 0;
        double y = a;
        while (n + 8 <= _verts.Length)
        {
            double k = (y - _regionTop) / _regionH;
            if (!_contentAbove) k = 1 - k;
            double s = (1 - Math.Cos(Math.PI * k)) / 2;
            double funnelSx = 1 + (_mouthSx - 1) * s;
            double funnelDx = _targetDx * s;
            double fan = GenieEngine.SmoothStep(GenieEngine.EaseOutCubic(GenieEngine.Clamp01((t - (0.36 + 0.30 * k)) / 0.34)));
            double sx = funnelSx + (1 - funnelSx) * fan;
            double dx = funnelDx * (1 - fan);
            double half = _w / 2 * sx;
            double cx = _left + _w / 2 + dx;
            float v = (float)((y - y0) / _h);
            _verts[n++] = (float)(cx - half); _verts[n++] = (float)y; _verts[n++] = 0; _verts[n++] = v;
            _verts[n++] = (float)(cx + half); _verts[n++] = (float)y; _verts[n++] = 1; _verts[n++] = v;
            if (y >= b) break;
            y = Math.Min(b, Math.Floor(y / StepPx) * StepPx + StepPx);
        }
        return n / 4;
    }

    /// <summary>Uploads the picture as a premultiplied BGRA GPU texture (D3D11 device calls are thread-safe).</summary>
    private static unsafe IntPtr Upload(BitmapSource src)
    {
        if (src.Format != PixelFormats.Pbgra32)
        {
            var conv = new FormatConvertedBitmap(src, PixelFormats.Pbgra32, null, 0);
            conv.Freeze();
            src = conv;
        }
        int w = src.PixelWidth, h = src.PixelHeight, stride = w * 4;
        // native staging memory, freed right away (a pooled 9 MB array would stay in the pool)
        nuint size = (nuint)stride * (nuint)h;
        void* buf = NativeMemory.Alloc(size);
        try
        {
            src.CopyPixels(Int32Rect.Empty, (IntPtr)buf, (int)size, stride);
            var tex = IntPtr.Zero;
            int hr = 0;
            IntPtr p = (IntPtr)buf;
            // the mip chain is built with the device context, which belongs to the render thread
            RenderLoop.Invoke(() => tex = Gpu.gr_texture_create(p, w, h, stride, out hr));
            if (tex == IntPtr.Zero) Log.Write($"render: texture upload failed 0x{hr:X8}");
            return tex;
        }
        finally { NativeMemory.Free(buf); }
    }
}

/// <summary>
/// A click-through, topmost GPU overlay for one monitor. It covers the monitor minus its bottom
/// pixel row, so Windows never mistakes it for a fullscreen app (that switched on automatic
/// Do not disturb). Hidden while idle, and shown only after its first frame has been presented.
/// </summary>
internal sealed class MonitorOverlay
{
    private IntPtr _overlay;
    private readonly List<GenieJob> _jobs = new();
    private bool _shown, _needsClear, _restack;

    public RECT Monitor { get; }
    public bool Busy { get { lock (RenderLoop.Lock) return _jobs.Count > 0; } }
    internal bool HasWork { get { lock (RenderLoop.Lock) return _jobs.Count > 0 || _needsClear; } }

    public MonitorOverlay(RECT monitor) => Monitor = monitor;

    /// <summary>Creates the window and swap chain on the render thread (once).</summary>
    public void Prepare()
    {
        if (_overlay != IntPtr.Zero || !RenderLoop.Start()) return;
        var sw = Stopwatch.StartNew();
        RenderLoop.Invoke(() =>
        {
            _overlay = Gpu.gr_overlay_create(Monitor.Left, Monitor.Top, Monitor.Width, Monitor.Height - 1, out int hr);
            if (_overlay == IntPtr.Zero) Log.Write($"render: overlay create failed 0x{hr:X8}");
        });
        Log.Write($"render: overlay for {Monitor} ready in {sw.Elapsed.TotalMilliseconds:0} ms");
        if (_overlay != IntPtr.Zero) RenderLoop.Register(this);
    }

    private Point Local(double x, double y) => new(x - Monitor.Left, y - Monitor.Top);

    public GenieJob? Play(Snapshot picture, RECT contentPx, RECT targetPx, int dir, Snapshot? backdrop, uint eventTick, bool hold, bool shadow, bool fadeIn, Action onFinished)
    {
        Prepare();
        if (_overlay == IntPtr.Zero) return null;
        var job = new GenieJob(this) { EventTick = eventTick };
        var tl = Local(contentPx.Left, contentPx.Top);
        var content = new Rect(tl.X, tl.Y, contentPx.Width, contentPx.Height);
        var tgt = Local(targetPx.Left + targetPx.Width / 2.0, targetPx.Top + targetPx.Height / 2.0);
        double scale = 1;
        try
        {
            var mon = MonitorFromRect(ref contentPx, MONITOR_DEFAULTTONEAREST);
            GetDpiForMonitor(mon, 0, out uint dpi, out _);
            scale = dpi / 96.0;
        }
        catch { }
        double mouth = Math.Clamp(targetPx.Width * 0.7, 24 * scale, 72 * scale);
        if (!job.Build(picture, content, tgt, mouth, dir, hold, shadow, scale, fadeIn, onFinished)) return null;
        lock (RenderLoop.Lock) { _jobs.Add(job); _restack = true; } // re-check z-order for every new genie
        RenderLoop.Kick();
        return job;
    }

    internal void Remove(GenieJob job)
    {
        bool removed;
        lock (RenderLoop.Lock)
        {
            removed = _jobs.Remove(job);
            if (removed && _jobs.Count == 0) _needsClear = true;
        }
        if (removed) RenderLoop.Post(job.Free);
        RenderLoop.Kick();
    }

    /// <summary>Render thread: one frame with every genie on this monitor.</summary>
    internal void RenderFrame(double dt, double nowMs)
    {
        GenieJob[] jobs;
        lock (RenderLoop.Lock) jobs = _jobs.ToArray();

        Gpu.gr_overlay_begin(_overlay);
        var drawn = new List<GenieJob>(jobs.Length);
        foreach (var j in jobs)
        {
            int count;
            float[] verts;
            bool done;
            lock (RenderLoop.Lock)
            {
                count = j.Advance(dt, nowMs, out verts);
                done = j.Done;
                if (done) { _jobs.Remove(j); if (_jobs.Count == 0) _needsClear = true; }
            }
            if (done) { j.Free(); continue; }
            bool hasShadow;
            float sx, sy, sw, sh, sr, ss, so, soy;
            lock (RenderLoop.Lock) hasShadow = j.ShadowParams(out sx, out sy, out sw, out sh, out sr, out ss, out so, out soy);
            if (hasShadow) Gpu.gr_overlay_shadow(_overlay, sx, sy, sw, sh, sr, ss, so, soy);
            float opacity;
            lock (RenderLoop.Lock) opacity = j.Opacity;
            if (count >= 3 && opacity > 0.001f) Gpu.gr_overlay_draw(_overlay, j.Texture, verts, count, opacity);
            drawn.Add(j);
        }
        int hr = Gpu.gr_overlay_present(_overlay);
        if (hr < 0) Log.Write($"render: present failed 0x{hr:X8} (device 0x{Gpu.gr_device_status():X8})");

        bool empty;
        lock (RenderLoop.Lock)
        {
            foreach (var j in drawn) j.Presented();
            empty = _jobs.Count == 0;
            if (empty) _needsClear = false; // the cleared frame has just been presented
        }
        if (empty) { if (_shown) { Gpu.gr_overlay_show(_overlay, 0, IntPtr.Zero); _shown = false; } }
        else if (!_shown || _restack)
        {
            _restack = false;
            // only once a frame exists; and under PokéTray's always-on-top windows (see ZOrder)
            var after = ZOrder.InsertAfter();
            Gpu.gr_overlay_show(_overlay, 1, after);
            _shown = true;
            if (after != IntPtr.Zero) Log.Write($"render: overlay shown under '{TitleOf(after)}'");
        }
    }

    public void AbortAll()
    {
        GenieJob[] jobs;
        lock (RenderLoop.Lock) jobs = _jobs.ToArray();
        foreach (var j in jobs) j.Abort();
    }

    /// <summary>Destroys the window and swap chain (their GPU memory goes back).</summary>
    public void Close()
    {
        AbortAll();
        if (_overlay == IntPtr.Zero) return;
        RenderLoop.Unregister(this);
        var o = _overlay;
        _overlay = IntPtr.Zero;
        RenderLoop.Invoke(() => Gpu.gr_overlay_destroy(o));
    }
}
