using System.IO;
using System.Windows.Media.Imaging;
using static GenieWin.Native;

namespace GenieWin;

/// <summary>
/// Pictures of app windows, kept small: every stored picture is PNG-compressed on a worker thread
/// (lossless, typically 10–20× smaller than raw pixels) and only decoded when it is needed for an
/// animation. Decoding takes ~10–30 ms and happens while the window is still invisible.
///
/// With the hook, a minimizing window is captured fresh at that moment, so the cache only has to
/// remember pictures of minimized windows (for the restore). Windows the hook can't see (32-bit
/// apps) are additionally captured about once a second while they are in the foreground, because
/// for those the minimize event arrives when the window is already gone.
/// </summary>
internal sealed class SnapshotCache : IDisposable
{
    private const int MaxEntries = 24;
    private const long MaxBytes = 48L * 1024 * 1024; // compressed

    private sealed class Entry
    {
        public required byte[] Png;
        public required RECT Bounds;
        public required DateTime TakenUtc;
        public bool Minimized;
    }

    private readonly object _gate = new();
    private readonly Dictionary<IntPtr, Entry> _entries = new();
    private readonly Queue<(IntPtr hwnd, Snapshot? picture)> _work = new(); // picture null = capture it
    private readonly AutoResetEvent _wake = new(false);
    private readonly Thread _thread;
    private volatile bool _stop;

    public SnapshotCache()
    {
        _thread = new Thread(Loop) { IsBackground = true, Name = "GenieWin capture", Priority = ThreadPriority.BelowNormal };
        _thread.Start();
    }

    /// <summary>Capture this (visible) window on the worker thread and keep it compressed.</summary>
    public void RequestWindow(IntPtr hwnd) => Enqueue(hwnd, null);

    /// <summary>Keep an already captured picture (compressed on the worker thread).</summary>
    public void Store(IntPtr hwnd, Snapshot picture) => Enqueue(hwnd, picture);

    private void Enqueue(IntPtr hwnd, Snapshot? picture)
    {
        lock (_gate)
        {
            if (picture == null && _work.Any(w => w.hwnd == hwnd && w.picture == null)) return;
            _work.Enqueue((hwnd, picture));
        }
        _wake.Set();
    }

    public bool Has(IntPtr hwnd)
    {
        lock (_gate) return _entries.ContainsKey(hwnd);
    }

    public DateTime? TakenUtc(IntPtr hwnd)
    {
        lock (_gate) return _entries.TryGetValue(hwnd, out var e) ? e.TakenUtc : null;
    }

    /// <summary>Decodes the stored picture (null if none). The caller owns the result.</summary>
    public Snapshot? GetWindow(IntPtr hwnd)
    {
        Entry? e;
        lock (_gate) _entries.TryGetValue(hwnd, out e);
        if (e == null) return null;
        try
        {
            using var ms = new MemoryStream(e.Png, writable: false);
            var dec = new PngBitmapDecoder(ms, BitmapCreateOptions.PreservePixelFormat, BitmapCacheOption.OnLoad);
            var bmp = dec.Frames[0];
            bmp.Freeze();
            return new Snapshot { Image = bmp, Bounds = e.Bounds, TakenUtc = e.TakenUtc };
        }
        catch (Exception ex)
        {
            Log.Write($"decode {hwnd:X} failed: {ex.Message}");
            return null;
        }
    }

    public void MarkMinimized(IntPtr hwnd)
    {
        lock (_gate) if (_entries.TryGetValue(hwnd, out var e)) e.Minimized = true;
    }

    public void MarkRestored(IntPtr hwnd)
    {
        lock (_gate) if (_entries.TryGetValue(hwnd, out var e)) e.Minimized = false;
    }

    /// <summary>Drops pictures of windows that no longer exist.</summary>
    public void Purge()
    {
        lock (_gate)
            foreach (var h in _entries.Keys.Where(h => !IsWindow(h)).ToList()) _entries.Remove(h);
    }

    public (int windows, long bytes) Stats()
    {
        lock (_gate) return (_entries.Count, _entries.Values.Sum(e => (long)e.Png.Length));
    }

    private void Loop()
    {
        while (!_stop)
        {
            _wake.WaitOne(TimeSpan.FromSeconds(5));
            while (!_stop)
            {
                (IntPtr hwnd, Snapshot? picture) job;
                lock (_gate)
                {
                    if (_work.Count == 0) break;
                    job = _work.Dequeue();
                }
                try
                {
                    var snap = job.picture ?? WindowCapture.CaptureWindow(job.hwnd);
                    if (snap != null) Keep(job.hwnd, snap, minimized: job.picture != null);
                }
                catch (Exception ex) { Log.Write($"capture {job.hwnd:X} failed: {ex.Message}"); }
            }
        }
    }

    private void Keep(IntPtr hwnd, Snapshot snap, bool minimized)
    {
        var enc = new PngBitmapEncoder { Interlace = PngInterlaceOption.Off };
        enc.Frames.Add(BitmapFrame.Create(snap.Image));
        using var ms = new MemoryStream();
        enc.Save(ms);
        var entry = new Entry { Png = ms.ToArray(), Bounds = snap.Bounds, TakenUtc = snap.TakenUtc, Minimized = minimized };

        lock (_gate)
        {
            if (_entries.TryGetValue(hwnd, out var old) && old.Minimized) entry.Minimized = true;
            _entries[hwnd] = entry;
            // evict the oldest, but keep pictures of minimized windows as long as possible
            while (_entries.Count > MaxEntries || _entries.Values.Sum(e => (long)e.Png.Length) > MaxBytes)
            {
                var victim = _entries.Where(kv => kv.Key != hwnd)
                    .OrderBy(kv => kv.Value.Minimized).ThenBy(kv => kv.Value.TakenUtc)
                    .Select(kv => kv.Key).FirstOrDefault();
                if (victim == IntPtr.Zero) break;
                _entries.Remove(victim);
            }
        }
        Memory.ReleaseSoon(); // the raw picture we just compressed
    }

    public void Dispose()
    {
        _stop = true;
        _wake.Set();
    }
}

/// <summary>
/// Raw pictures hold native (WIC) memory that is only released by finalizers. Managed pressure is
/// tiny, so the GC hardly runs on its own; after an animation or capture we ask for a collection
/// on a background thread (debounced), so that memory goes back right away.
/// </summary>
internal static class Memory
{
    private static int _pending;

    /// <summary>Animations on screen; a collection pauses all threads, so it waits for 0.</summary>
    public static int Active;

    public static void ReleaseSoon()
    {
        if (Interlocked.Exchange(ref _pending, 1) == 1) return;
        Task.Run(async () =>
        {
            await Task.Delay(400);
            while (Volatile.Read(ref Active) > 0) await Task.Delay(150); // never hitch an animation
            Interlocked.Exchange(ref _pending, 0);
            GC.Collect(2, GCCollectionMode.Forced, blocking: true, compacting: false);
            GC.WaitForPendingFinalizers();
            GC.Collect(2, GCCollectionMode.Forced, blocking: true, compacting: false);
        });
    }
}
