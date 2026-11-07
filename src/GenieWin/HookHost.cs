using System.IO;
using System.Runtime.InteropServices;
using System.Windows.Interop;

namespace GenieWin;

/// <summary>
/// Installs GenieHook.dll (global WH_CBT + WH_CALLWNDPROC, 64-bit processes only) and owns the
/// hidden "sink" window the hook asks before a window is minimized or restored.
/// 32-bit apps aren't hooked; they keep the WinEvent-only path.
/// </summary>
internal sealed class HookHost : IDisposable
{
    public const string SinkTitle = "GenieWin.HookSink.v1";

    private static readonly uint MsgMinimize = RegisterWindowMessage("GenieWin.Minimize");
    private static readonly uint MsgRestore = RegisterWindowMessage("GenieWin.Restore");
    private static readonly uint MsgDoMinimize = RegisterWindowMessage("GenieWin.DoMinimize");
    private static readonly uint MsgUncloak = RegisterWindowMessage("GenieWin.Uncloak");
    private static readonly uint MsgOpen = RegisterWindowMessage("GenieWin.Open");

    private readonly HwndSource _sink;
    private IntPtr _module, _cbt, _cwp;

    /// <summary>(hwnd, showCmd) → true to take over the minimize (native one is blocked).</summary>
    public Func<IntPtr, int, bool>? MinimizeRequested;
    /// <summary>(hwnd, showCmd) → true to have the window reappear cloaked.</summary>
    public Func<IntPtr, int, bool>? RestoreRequested;
    /// <summary>(hwnd) → true to have a new app window appear cloaked (first show / launch).</summary>
    public Func<IntPtr, bool>? OpenRequested;

    public bool Installed => _cbt != IntPtr.Zero && _cwp != IntPtr.Zero;

    public HookHost()
    {
        var p = new HwndSourceParameters(SinkTitle)
        {
            Width = 0,
            Height = 0,
            WindowStyle = unchecked((int)0x80000000), // WS_POPUP, never shown
            ExtendedWindowStyle = 0x00000080 | 0x08000000 // WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE
        };
        _sink = new HwndSource(p);
        _sink.AddHook(SinkProc);
    }

    public bool Install()
    {
        if (Installed) return true;
        string src = Path.Combine(AppContext.BaseDirectory, "GenieHook.dll");
        if (!File.Exists(src)) { Log.Write("hook: GenieHook.dll not found, using WinEvents only"); return false; }
        // Apps keep the hook DLL loaded for a while after GenieWin quits, which locks the file.
        // Load a copy named after this build, so rebuilding never collides with a loaded one.
        var fi = new FileInfo(src);
        string dir = Path.Combine(AppContext.BaseDirectory, "hook");
        string dll = Path.Combine(dir, $"GenieHook-{fi.Length:x}-{fi.LastWriteTimeUtc.Ticks:x}.dll");
        try
        {
            Directory.CreateDirectory(dir);
            if (!File.Exists(dll)) File.Copy(src, dll);
            foreach (var old in Directory.GetFiles(dir, "GenieHook-*.dll"))
                if (!string.Equals(old, dll, StringComparison.OrdinalIgnoreCase)) try { File.Delete(old); } catch { /* still loaded somewhere */ }
        }
        catch (Exception ex) { Log.Write("hook: copy failed, loading in place: " + ex.Message); dll = src; }
        _module = LoadLibrary(dll);
        if (_module == IntPtr.Zero) { Log.Write($"hook: LoadLibrary failed ({Marshal.GetLastWin32Error()})"); return false; }
        var cbt = GetProcAddress(_module, "CBTProc");
        var cwp = GetProcAddress(_module, "CallWndProc");
        if (cbt == IntPtr.Zero || cwp == IntPtr.Zero) { Log.Write("hook: exports missing"); return false; }
        _cbt = SetWindowsHookEx(5 /* WH_CBT */, cbt, _module, 0);
        _cwp = SetWindowsHookEx(4 /* WH_CALLWNDPROC */, cwp, _module, 0);
        if (!Installed) { Log.Write($"hook: SetWindowsHookEx failed ({Marshal.GetLastWin32Error()})"); Uninstall(); return false; }
        Log.Write("hook: installed (64-bit apps get gap-free minimize/restore)");
        return true;
    }

    public void Uninstall()
    {
        if (_cbt != IntPtr.Zero) UnhookWindowsHookEx(_cbt);
        if (_cwp != IntPtr.Zero) UnhookWindowsHookEx(_cwp);
        _cbt = _cwp = IntPtr.Zero;
    }

    private IntPtr SinkProc(IntPtr hwnd, int msg, IntPtr wParam, IntPtr lParam, ref bool handled)
    {
        uint m = (uint)msg;
        if (m != MsgMinimize && m != MsgRestore && m != MsgOpen) return IntPtr.Zero;
        handled = true;
        try
        {
            var target = wParam;
            int cmd = (int)(lParam.ToInt64() & 0xFFFF);
            bool take = m == MsgMinimize ? MinimizeRequested?.Invoke(target, cmd) == true
                : m == MsgRestore ? RestoreRequested?.Invoke(target, cmd) == true
                : OpenRequested?.Invoke(target) == true;
            return take ? new IntPtr(1) : IntPtr.Zero;
        }
        catch (Exception ex)
        {
            Log.Write("hook request failed: " + ex.Message);
            return IntPtr.Zero; // let Windows do its normal thing
        }
    }

    /// <summary>Asks the window's own thread to minimize it now (the hook lets this one through).</summary>
    public Task<bool> DoMinimizeAsync(IntPtr hwnd, int cmd) => Task.Run(() =>
        SendMessageTimeout(hwnd, MsgDoMinimize, new IntPtr(cmd), IntPtr.Zero, 0x0002 /* SMTO_ABORTIFHUNG */, 1000, out _) != IntPtr.Zero);

    /// <summary>Makes a window that reappeared cloaked visible again (runs in its own process).</summary>
    public bool Uncloak(IntPtr hwnd) =>
        SendMessageTimeout(hwnd, MsgUncloak, IntPtr.Zero, IntPtr.Zero, 0x0002, 250, out _) != IntPtr.Zero;

    public void Dispose()
    {
        Uninstall();
        _sink.Dispose();
        if (_module != IntPtr.Zero) FreeLibrary(_module);
        _module = IntPtr.Zero;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern uint RegisterWindowMessage(string name);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] private static extern IntPtr LoadLibrary(string path);
    [DllImport("kernel32.dll")] private static extern bool FreeLibrary(IntPtr h);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi)] private static extern IntPtr GetProcAddress(IntPtr h, string name);
    [DllImport("user32.dll", SetLastError = true)] private static extern IntPtr SetWindowsHookEx(int id, IntPtr proc, IntPtr mod, uint thread);
    [DllImport("user32.dll")] private static extern bool UnhookWindowsHookEx(IntPtr h);
    [DllImport("user32.dll")]
    private static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr w, IntPtr l, uint flags, uint timeout, out IntPtr result);
}


