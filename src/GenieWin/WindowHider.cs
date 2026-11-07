using System.Runtime.InteropServices;
using static GenieWin.Native;

namespace GenieWin;

/// <summary>
/// Makes another app's window fully transparent for the length of a restore genie, then puts it
/// back exactly as it was. This hides the real window (and its shadow) while the genie is still
/// flying, so nothing appears early and no backdrop is needed.
///
/// It uses WS_EX_LAYERED + SetLayeredWindowAttributes(alpha 0), which works across processes of
/// the same integrity level (DWM cloaking does not: E_ACCESSDENIED). A window is never left
/// hidden: every exit path (animation end, reverse, disable, quit, crash) calls RestoreAll.
/// </summary>
internal static class WindowHider
{
    private sealed record State(long ExStyle, bool HadLayered, uint Key, byte Alpha, uint Flags);

    private static readonly Dictionary<IntPtr, State> Hidden = new();

    // Windows we made layered and leave layered (at full opacity) after the genie: removing the
    // style again forces the app to repaint from scratch, and many paint white first (a visible
    // white flash). The original style is put back only when GenieWin quits or is disabled.
    private static readonly Dictionary<IntPtr, long> AddedLayered = new();

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetLayeredWindowAttributes(IntPtr h, uint key, byte alpha, uint flags);
    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool GetLayeredWindowAttributes(IntPtr h, out uint key, out byte alpha, out uint flags);
    [DllImport("user32.dll")]
    private static extern bool RedrawWindow(IntPtr h, IntPtr rect, IntPtr rgn, uint flags);

    private const uint LWA_ALPHA = 0x2;
    private const uint RDW_INVALIDATE = 0x1, RDW_ERASE = 0x4, RDW_ALLCHILDREN = 0x80, RDW_FRAME = 0x400;

    static WindowHider()
    {
        AppDomain.CurrentDomain.ProcessExit += (_, _) => RestoreAll();
        AppDomain.CurrentDomain.UnhandledException += (_, _) => RestoreAll();
    }

    public static bool IsHidden(IntPtr hwnd) => Hidden.ContainsKey(hwnd);

    /// <summary>Returns false when the window can't be hidden (e.g. it draws itself with UpdateLayeredWindow).</summary>
    public static bool Hide(IntPtr hwnd)
    {
        if (Hidden.ContainsKey(hwnd)) return true;
        long ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE).ToInt64();
        bool hadLayered = (ex & WS_EX_LAYERED) != 0;
        uint key = 0, flags = 0;
        byte alpha = 255;
        if (hadLayered && !GetLayeredWindowAttributes(hwnd, out key, out alpha, out flags))
            return false; // UpdateLayeredWindow window: leave it alone

        if (!hadLayered)
        {
            AddedLayered[hwnd] = ex;
            SetWindowLongPtr(hwnd, GWL_EXSTYLE, new IntPtr(ex | WS_EX_LAYERED));
        }
        if (!SetLayeredWindowAttributes(hwnd, key, 0, LWA_ALPHA | (flags & ~LWA_ALPHA)))
        {
            if (!hadLayered) { SetWindowLongPtr(hwnd, GWL_EXSTYLE, new IntPtr(ex)); AddedLayered.Remove(hwnd); }
            return false;
        }
        Hidden[hwnd] = new State(ex, hadLayered, key, alpha, flags);
        return true;
    }

    /// <summary>Back to the window's own opacity. The layered style we added stays (see AddedLayered).</summary>
    public static void Show(IntPtr hwnd)
    {
        if (!Hidden.Remove(hwnd, out var st)) return;
        if (!IsWindow(hwnd)) { AddedLayered.Remove(hwnd); return; }
        if (AddedLayered.ContainsKey(hwnd))
            SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        else
            SetLayeredWindowAttributes(hwnd, st.Key, st.Alpha, st.Flags == 0 ? LWA_ALPHA : st.Flags);
    }

    /// <summary>Removes the layered style we added (only on quit/disable; may cause one repaint).</summary>
    private static void Unlayer(IntPtr hwnd, long originalEx)
    {
        if (!IsWindow(hwnd)) return;
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        long ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE).ToInt64();
        SetWindowLongPtr(hwnd, GWL_EXSTYLE, new IntPtr(ex & ~WS_EX_LAYERED));
        RedrawWindow(hwnd, IntPtr.Zero, IntPtr.Zero, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
    }

    public static void RestoreAll()
    {
        foreach (var h in Hidden.Keys.ToList())
        {
            try { Show(h); } catch { }
        }
        foreach (var (h, ex) in AddedLayered.ToList())
        {
            try { Unlayer(h, ex); } catch { }
        }
        AddedLayered.Clear();
    }
}
