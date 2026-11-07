using System.Diagnostics;
using System.IO;
using System.Windows.Automation;
using static GenieWin.Native;

namespace GenieWin;

/// <summary>
/// Finds the taskbar button of a window through UI Automation on Shell_TrayWnd /
/// Shell_SecondaryTrayWnd. UIA calls into Explorer can take tens of milliseconds, so the button list
/// is refreshed on a background MTA thread and lookups only read the cached list.
/// </summary>
internal sealed class TaskbarLocator : IDisposable
{
    private sealed record Button(string AutomationId, string Name, RECT Rect);

    private readonly object _gate = new();
    private List<Button> _buttons = new();
    private readonly AutoResetEvent _wake = new(false);
    private readonly Thread _thread;
    private volatile bool _stop;
    private DateTime _lastRefresh = DateTime.MinValue;

    public TaskbarLocator()
    {
        _thread = new Thread(Loop) { IsBackground = true, Name = "GenieWin taskbar UIA" };
        _thread.SetApartmentState(ApartmentState.MTA);
        _thread.Start();
    }

    public void RequestRefresh() => _wake.Set();

    private void Loop()
    {
        while (!_stop)
        {
            _wake.WaitOne(TimeSpan.FromSeconds(15));
            if (_stop) break;
            // throttle, but never drop a request: wait out the rest of the interval instead
            double since = (DateTime.UtcNow - _lastRefresh).TotalMilliseconds;
            if (since < 800) Thread.Sleep(TimeSpan.FromMilliseconds(800 - since));
            if (_stop) break;
            _lastRefresh = DateTime.UtcNow;
            try
            {
                var list = Scan();
                // a scan can come back empty while Explorer rebuilds the taskbar; keep the old list then
                if (list.Count > 0) lock (_gate) _buttons = list;
            }
            catch (Exception ex) { Log.Write("taskbar scan failed: " + ex.Message); }
        }
    }

    private static List<Button> Scan()
    {
        var list = new List<Button>();
        var trays = AutomationElement.RootElement.FindAll(TreeScope.Children,
            new OrCondition(
                new PropertyCondition(AutomationElement.ClassNameProperty, "Shell_TrayWnd"),
                new PropertyCondition(AutomationElement.ClassNameProperty, "Shell_SecondaryTrayWnd")));
        var cond = new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Button);
        foreach (AutomationElement tray in trays)
        {
            foreach (AutomationElement b in tray.FindAll(TreeScope.Descendants, cond))
            {
                var c = b.Current;
                if (!c.AutomationId.StartsWith("Appid:", StringComparison.OrdinalIgnoreCase)) continue;
                var r = c.BoundingRectangle;
                if (r.IsEmpty || r.Width < 4) continue;
                list.Add(new Button(c.AutomationId.Substring(6).Trim(), c.Name ?? "", new RECT
                {
                    Left = (int)r.Left, Top = (int)r.Top, Right = (int)r.Right, Bottom = (int)r.Bottom
                }));
            }
        }
        return list;
    }

    /// <summary>
    /// Taskbar button rect for <paramref name="hwnd"/> (physical px), or a fallback point in the
    /// middle of the taskbar of the window's monitor. <paramref name="source"/> says which one.
    /// </summary>
    public RECT Locate(IntPtr hwnd, RECT windowBounds, out string source)
    {
        List<Button> buttons;
        lock (_gate) buttons = _buttons;

        var mon = MonitorFromRect(ref windowBounds, MONITOR_DEFAULTTONEAREST);
        var mi = new MONITORINFO { cbSize = System.Runtime.InteropServices.Marshal.SizeOf<MONITORINFO>() };
        GetMonitorInfo(mon, ref mi);

        if (buttons.Count > 0)
        {
            var best = Match(hwnd, buttons, mi.rcMonitor);
            if (best != null) { source = "taskbar button " + best.AutomationId; return best.Rect; }
        }

        RequestRefresh(); // the button may be new; be ready for next time
        source = "taskbar centre (fallback)";
        return FallbackTarget(mi);
    }

    private static RECT FallbackTarget(MONITORINFO mi)
    {
        RECT m = mi.rcMonitor, w = mi.rcWork;
        int cx = (m.Left + m.Right) / 2, cy = (m.Top + m.Bottom) / 2;
        RECT At(int x, int y) => new() { Left = x - 24, Top = y - 24, Right = x + 24, Bottom = y + 24 };
        if (w.Bottom < m.Bottom) return At(cx, (w.Bottom + m.Bottom) / 2);
        if (w.Top > m.Top) return At(cx, (m.Top + w.Top) / 2);
        if (w.Left > m.Left) return At((m.Left + w.Left) / 2, cy);
        if (w.Right < m.Right) return At((w.Right + m.Right) / 2, cy);
        return At(cx, m.Bottom - 8); // auto-hide taskbar: bottom edge of the monitor
    }

    private static Button? Match(IntPtr hwnd, List<Button> buttons, RECT monitor)
    {
        GetWindowThreadProcessId(hwnd, out uint pid);
        var (exe, procAumid) = ProcessIdentity(pid);
        string? winAumid = WindowAumid(hwnd);
        string exeName = exe != null ? System.IO.Path.GetFileName(exe) : "";
        string title = TitleOf(hwnd);
        string? desc = null, product = null;
        try
        {
            if (exe != null)
            {
                var vi = FileVersionInfo.GetVersionInfo(exe);
                desc = vi.FileDescription;
                product = vi.ProductName;
            }
        }
        catch { }

        // "GitHub Desktop - 1 running window pinned" → "GitHub Desktop"
        static string AppName(string buttonName)
        {
            string n = buttonName;
            int cut = n.IndexOf(" - ", StringComparison.Ordinal);
            int running = n.IndexOf(" running window", StringComparison.Ordinal);
            if (running > 0 && cut > 0)
            {
                // the app name is everything before the last " - " that precedes "N running window"
                cut = n.LastIndexOf(" - ", running, StringComparison.Ordinal);
                n = n.Substring(0, cut);
            }
            else if (n.EndsWith(" pinned", StringComparison.Ordinal)) n = n[..^7];
            return n.Trim();
        }

        int Score(Button b)
        {
            string id = b.AutomationId;
            int s = 0;
            if (winAumid != null && id.Equals(winAumid, StringComparison.OrdinalIgnoreCase)) s = 100;
            else if (procAumid != null && id.Equals(procAumid, StringComparison.OrdinalIgnoreCase)) s = 90;
            else if (exeName.Length > 0 && id.EndsWith("\\" + exeName, StringComparison.OrdinalIgnoreCase)) s = 80;
            else if (exeName.Equals("explorer.exe", StringComparison.OrdinalIgnoreCase)
                     && id.Equals("Microsoft.Windows.Explorer", StringComparison.OrdinalIgnoreCase)) s = 80;
            else if (!string.IsNullOrWhiteSpace(desc) && desc != "Electron" && AppName(b.Name).Equals(desc, StringComparison.OrdinalIgnoreCase)) s = 50;
            else if (!string.IsNullOrWhiteSpace(product) && product != "Electron" && AppName(b.Name).Equals(product, StringComparison.OrdinalIgnoreCase)) s = 50;
            else if (title.Length > 0 && AppName(b.Name) is { Length: > 2 } an
                     && (title.Equals(an, StringComparison.OrdinalIgnoreCase)
                         || title.EndsWith(" - " + an, StringComparison.OrdinalIgnoreCase)
                         || title.EndsWith(" — " + an, StringComparison.OrdinalIgnoreCase))) s = 40;
            else if (exeName.Length > 0 && id.Equals(System.IO.Path.GetFileNameWithoutExtension(exeName), StringComparison.OrdinalIgnoreCase)) s = 50;
            if (s == 0) return 0;
            // "Never combine" taskbars show one button per window, named after its title
            if (title.Length > 0 && b.Name.Contains(title, StringComparison.OrdinalIgnoreCase)) s += 10;
            // prefer the taskbar on the window's own monitor
            int bx = (b.Rect.Left + b.Rect.Right) / 2, by = (b.Rect.Top + b.Rect.Bottom) / 2;
            if (bx >= monitor.Left && bx < monitor.Right && by >= monitor.Top && by < monitor.Bottom) s += 5;
            return s;
        }

        Button? best = null;
        int bestScore = 0;
        foreach (var b in buttons)
        {
            int sc = Score(b);
            if (sc > bestScore) { best = b; bestScore = sc; }
        }
        return best;
    }

    public void Dispose()
    {
        _stop = true;
        _wake.Set();
    }
}
