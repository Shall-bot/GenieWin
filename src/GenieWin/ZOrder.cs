using System.Runtime.InteropServices;
using static GenieWin.Native;
using System.Collections.Generic;

namespace GenieWin;

/// <summary>
/// Where the genie overlay goes in the always-on-top band. By default it is the newest topmost
/// window, i.e. above everything, which covered PokéTray's pet (a small topmost window that never
/// re-asserts its z-order) for the length of each animation.
///
/// Rule: directly below the lowest visible topmost PokéTray window (pet, timer, tray, Quick Look;
/// titles start with "PokéTray", process PokeTray.exe), and always above the taskbar, because the
/// genie's tail must stay visible where it enters the taskbar button. No PokéTray: very top.
/// </summary>
internal static class ZOrder
{
    private delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumProc proc, IntPtr lParam);

    private static uint _pokePid;

    /// <summary>
    /// The window to insert the overlay after, or IntPtr.Zero for the very top. May lift PokéTray's
    /// windows above the taskbar first (see class remarks).
    /// </summary>
    public static IntPtr InsertAfter()
    {
        uint pokePid = PokeTrayPid();
        if (pokePid == 0) return IntPtr.Zero;

        var poke = new List<IntPtr>(); // top → bottom
        bool belowTaskbar = false, pastTaskbar = false;
        EnumWindows((h, _) =>
        {
            // EnumWindows walks top-level windows from the top of the z-order down
            long ex = GetWindowLongPtr(h, GWL_EXSTYLE).ToInt64();
            if ((ex & WS_EX_TOPMOST) == 0) return false; // end of the topmost band
            if (!IsWindowVisible(h)) return true;
            if (ClassOf(h) == "Shell_TrayWnd") { pastTaskbar = true; return true; }
            GetWindowThreadProcessId(h, out uint pid);
            if (pid == pokePid) // any visible topmost window of the pet app (pet, note, tray, ...)
            {
                poke.Add(h);
                if (pastTaskbar) belowTaskbar = true;
            }
            return true;
        }, IntPtr.Zero);
        if (poke.Count == 0) return IntPtr.Zero;

        if (belowTaskbar)
        {
            // The taskbar moves itself to the top when clicked, ending up above PokéTray's windows.
            // The genie must stay above the taskbar (its tail enters the button) and below PokéTray,
            // which is only possible with PokéTray above the taskbar: lift its windows back to the
            // top of the topmost band, lowest first so their own order is kept.
            for (int i = poke.Count - 1; i >= 0; i--)
                SetWindowPos(poke[i], HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            Log.Write($"z-order: lifted {poke.Count} PokéTray window(s) above the taskbar");
        }
        return poke[^1]; // the lowest PokéTray window: the overlay goes right under it
    }

    private static uint PokeTrayPid()
    {
        if (_pokePid != 0)
        {
            try
            {
                using var p = System.Diagnostics.Process.GetProcessById((int)_pokePid);
                if (!p.HasExited && (p.ProcessName.Equals("Monstray", StringComparison.OrdinalIgnoreCase) ||
                                     p.ProcessName.Equals("PokeTray", StringComparison.OrdinalIgnoreCase))) return _pokePid;
            }
            catch { }
        }
        // the author's desktop pet: PokéTray, since renamed Monstray
        var procs = System.Diagnostics.Process.GetProcessesByName("Monstray");
        if (procs.Length == 0) procs = System.Diagnostics.Process.GetProcessesByName("PokeTray");
        _pokePid = procs.Length > 0 ? (uint)procs[0].Id : 0;
        foreach (var p in procs) p.Dispose();
        return _pokePid;
    }
}
