using System.Runtime.InteropServices;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using static GenieWin.Native;

namespace GenieWin;

/// <summary>A frozen picture of a window (or of the screen behind it) in physical pixels.</summary>
internal sealed class Snapshot
{
    public required BitmapSource Image { get; init; } // 96 dpi, so 1 image unit = 1 physical px
    public required RECT Bounds { get; init; }        // visible bounds on screen, physical px
    public DateTime TakenUtc { get; init; } = DateTime.UtcNow;
    /// <summary>Copied from the screen: exactly what the user sees (Mica/Acrylic transparency included).</summary>
    public bool Exact { get; init; }
    public long Bytes => (long)Image.PixelWidth * Image.PixelHeight * 4;
}

internal static class WindowCapture
{
    private static readonly uint OwnPid = (uint)Environment.ProcessId;
    private static readonly bool SelfElevated = IsProcessElevated(OwnPid) == true;

    /// <summary>
    /// Top-level, visible app window that we are allowed and able to capture.
    /// Skips our own process, tool windows, child/owned popups, cloaked (other virtual desktop / UWP
    /// suspended) windows and windows of elevated processes when we are not elevated.
    /// </summary>
    public static bool IsEligible(IntPtr hwnd, bool requireVisible, out string reason, bool ignoreCloak = false)
    {
        reason = "";
        if (hwnd == IntPtr.Zero || !IsWindow(hwnd)) { reason = "gone"; return false; }
        if (GetAncestor(hwnd, GA_ROOT) != hwnd) { reason = "not top-level"; return false; }

        long style = GetWindowLongPtr(hwnd, GWL_STYLE).ToInt64();
        long ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE).ToInt64();
        if ((style & WS_CHILD) != 0) { reason = "child"; return false; }
        if ((ex & WS_EX_TOOLWINDOW) != 0) { reason = "tool window"; return false; }
        if (requireVisible && !IsWindowVisible(hwnd)) { reason = "invisible"; return false; }

        if (!ignoreCloak && DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, out int cloaked, 4) == 0 && cloaked != 0)
        { reason = "cloaked"; return false; }

        GetWindowThreadProcessId(hwnd, out uint pid);
        if (pid == OwnPid) { reason = "own process"; return false; }
        if (!SelfElevated)
        {
            var elevated = IsProcessElevated(pid);
            if (elevated != false) { reason = elevated == true ? "elevated" : "protected process"; return false; }
        }

        string cls = ClassOf(hwnd);
        if (cls is "Progman" or "WorkerW" or "Shell_TrayWnd" or "Shell_SecondaryTrayWnd")
        { reason = "shell"; return false; }
        return true;
    }

    public static RECT VisibleBounds(IntPtr hwnd)
    {
        if (DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, out RECT r, Marshal.SizeOf<RECT>()) == 0
            && r.Width > 0 && r.Height > 0)
            return r;
        GetWindowRect(hwnd, out r);
        return r;
    }

    /// <summary>
    /// PrintWindow(PW_RENDERFULLCONTENT) of a restored, on-screen window, cropped to its visible
    /// bounds (the invisible resize borders are dropped). Safe to call from a worker thread.
    /// </summary>
    public static Snapshot? CaptureWindow(IntPtr hwnd)
    {
        if (!IsWindow(hwnd) || IsIconic(hwnd) || !IsWindowVisible(hwnd)) return null;
        if (!GetWindowRect(hwnd, out var wr) || wr.Width < 40 || wr.Height < 30) return null;
        var vis = VisibleBounds(hwnd);

        int w = wr.Width, h = wr.Height;
        if (w > 8192 || h > 8192) return null;

        int cx = Math.Max(0, vis.Left - wr.Left), cy = Math.Max(0, vis.Top - wr.Top);
        int cw = Math.Min(vis.Width, w - cx), ch = Math.Min(vis.Height, h - cy);
        if (cw < 40 || ch < 30) return null;

        byte[]? pixels = RenderToBuffer(w, h, (memDc) => PrintWindow(hwnd, memDc, PW_RENDERFULLCONTENT), cx, cy, cw, ch);
        if (pixels == null || LooksBlank(pixels)) return null;

        // Windows 11 rounds the corners of normal (not maximized) windows; PrintWindow returns the
        // square bitmap, so cut the corners out to avoid dark nubs in the animation.
        if (!IsZoomed(hwnd) && Environment.OSVersion.Version.Build >= 22000)
        {
            uint dpi = 96;
            try
            {
                var mon = MonitorFromRect(ref vis, MONITOR_DEFAULTTONEAREST);
                GetDpiForMonitor(mon, 0, out dpi, out _);
            }
            catch { }
            RoundCorners(pixels, cw, ch, 8.0 * dpi / 96.0);
        }

        var bmp = BitmapSource.Create(cw, ch, 96, 96, PixelFormats.Pbgra32, null, pixels, cw * 4);
        bmp.Freeze();
        return new Snapshot { Image = bmp, Bounds = vis };
    }

    /// <summary>
    /// Exact copy of an uncovered window straight from the screen. PrintWindow renders see-through
    /// backgrounds (Windows 11 Mica/Acrylic, e.g. File Explorer) as solid, so a genie made from it
    /// jumps from solid to see-through when the real window takes over. A screen copy is the real
    /// look. Only used when no other visible window overlaps it (that would end up in the picture).
    /// </summary>
    public static Snapshot? CaptureFromScreen(IntPtr hwnd, out string why)
    {
        why = "";
        if (!IsWindow(hwnd) || IsIconic(hwnd) || !IsWindowVisible(hwnd)) { why = "not visible"; return null; }
        var vis = VisibleBounds(hwnd);
        if (vis.Width < 40 || vis.Height < 30) { why = "too small"; return null; }
        int vx = GetSystemMetrics(76), vy = GetSystemMetrics(77), vw = GetSystemMetrics(78), vh = GetSystemMetrics(79);
        if (vis.Left < vx || vis.Top < vy || vis.Right > vx + vw || vis.Bottom > vy + vh) { why = "partly off-screen"; return null; }
        if (IsCovered(hwnd, vis, out why)) return null;

        IntPtr screen = GetDC(IntPtr.Zero);
        byte[]? pixels;
        try
        {
            pixels = RenderToBuffer(vis.Width, vis.Height,
                memDc => BitBlt(memDc, 0, 0, vis.Width, vis.Height, screen, vis.Left, vis.Top, SRCCOPY | CAPTUREBLT),
                0, 0, vis.Width, vis.Height);
        }
        finally { ReleaseDC(IntPtr.Zero, screen); }
        if (pixels == null) { why = "screen copy failed"; return null; }

        if (!IsZoomed(hwnd) && Environment.OSVersion.Version.Build >= 22000)
        {
            uint dpi = 96;
            try { GetDpiForMonitor(MonitorFromRect(ref vis, MONITOR_DEFAULTTONEAREST), 0, out dpi, out _); } catch { }
            RoundCorners(pixels, vis.Width, vis.Height, 8.0 * dpi / 96.0); // the screen behind the corners
        }
        var bmp = BitmapSource.Create(vis.Width, vis.Height, 96, 96, PixelFormats.Pbgra32, null, pixels, vis.Width * 4);
        bmp.Freeze();
        return new Snapshot { Image = bmp, Bounds = vis, Exact = true };
    }

    private delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
    [System.Runtime.InteropServices.DllImport("user32.dll")] private static extern bool EnumWindows(EnumProc proc, IntPtr lParam);
    [System.Runtime.InteropServices.DllImport("user32.dll")] private static extern int GetSystemMetrics(int index);

    /// <summary>Does a visible window above <paramref name="hwnd"/> overlap <paramref name="r"/>?</summary>
    private static bool IsCovered(IntPtr hwnd, RECT r, out string why)
    {
        string found = "";
        EnumWindows((h, _) =>
        {
            if (h == hwnd) return false; // reached the window: everything above has been checked
            if (!IsWindowVisible(h) || IsIconic(h)) return true;
            if (DwmGetWindowAttribute(h, DWMWA_CLOAKED, out int cloaked, 4) == 0 && cloaked != 0) return true;
            string cls = ClassOf(h);
            long ex = GetWindowLongPtr(h, GWL_EXSTYLE).ToInt64();
            // click-through overlays (e.g. assistant overlays) are usually empty; our own genie is not
            if ((ex & WS_EX_TRANSPARENT) != 0 && cls != "GenieWinOverlay") return true;
            var b = VisibleBounds(h);
            if (b.Width <= 0 || b.Height <= 0) return true;
            if (b.Left < r.Right && b.Right > r.Left && b.Top < r.Bottom && b.Bottom > r.Top)
            {
                found = $"covered by [{cls}] '{TitleOf(h)}'";
                return false;
            }
            return true;
        }, IntPtr.Zero);
        why = found;
        return found.Length > 0;
    }

    private static unsafe byte[]? RenderToBuffer(int w, int h, Func<IntPtr, bool> draw, int cx, int cy, int cw, int ch)
    {
        IntPtr screen = GetDC(IntPtr.Zero);
        IntPtr memDc = CreateCompatibleDC(screen);
        ReleaseDC(IntPtr.Zero, screen);
        if (memDc == IntPtr.Zero) return null;

        var bi = new BITMAPINFOHEADER
        {
            biSize = Marshal.SizeOf<BITMAPINFOHEADER>(),
            biWidth = w,
            biHeight = -h, // top-down
            biPlanes = 1,
            biBitCount = 32
        };
        IntPtr dib = CreateDIBSection(memDc, ref bi, 0, out IntPtr bits, IntPtr.Zero, 0);
        if (dib == IntPtr.Zero) { DeleteDC(memDc); return null; }
        IntPtr old = SelectObject(memDc, dib);
        try
        {
            if (!draw(memDc)) return null;
            var result = new byte[cw * ch * 4];
            byte* src = (byte*)bits;
            fixed (byte* dst = result)
            {
                for (int y = 0; y < ch; y++)
                {
                    uint* s = (uint*)(src + ((long)(y + cy) * w + cx) * 4);
                    uint* d = (uint*)(dst + (long)y * cw * 4);
                    for (int x = 0; x < cw; x++) d[x] = s[x] | 0xFF000000u; // GDI alpha is undefined
                }
            }
            return result;
        }
        finally
        {
            SelectObject(memDc, old);
            DeleteObject(dib);
            DeleteDC(memDc);
        }
    }

    /// <summary>PrintWindow returns all black for windows it could not render (e.g. some games).</summary>
    private static bool LooksBlank(byte[] px)
    {
        int n = px.Length / 4;
        int step = Math.Max(1, n / 2048);
        for (int i = 0; i < n; i += step)
        {
            int o = i * 4;
            if ((px[o] | px[o + 1] | px[o + 2]) > 8) return false;
        }
        return true;
    }

    private static void RoundCorners(byte[] px, int w, int h, double r)
    {
        int ri = (int)Math.Ceiling(r);
        if (ri * 2 > w || ri * 2 > h) return;
        for (int y = 0; y < ri; y++)
        {
            for (int x = 0; x < ri; x++)
            {
                // coverage of this pixel relative to the circle centred at (r, r)
                double dx = r - (x + 0.5), dy = r - (y + 0.5);
                double a = Math.Clamp(r - Math.Sqrt(dx * dx + dy * dy) + 0.5, 0, 1);
                if (a >= 1) continue;
                Scale(px, (y * w + x) * 4, a);                       // top-left
                Scale(px, (y * w + (w - 1 - x)) * 4, a);             // top-right
                Scale(px, ((h - 1 - y) * w + x) * 4, a);             // bottom-left
                Scale(px, ((h - 1 - y) * w + (w - 1 - x)) * 4, a);   // bottom-right
            }
        }

        static void Scale(byte[] p, int o, double a) // premultiplied alpha
        {
            p[o] = (byte)(p[o] * a);
            p[o + 1] = (byte)(p[o + 1] * a);
            p[o + 2] = (byte)(p[o + 2] * a);
            p[o + 3] = (byte)(255 * a);
        }
    }
}

