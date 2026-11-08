using System.Diagnostics;
using System.IO;
using System.Reflection;
using Microsoft.Win32;

namespace GenieWin;

/// <summary>
/// Self-installation for other PCs. The setup file (GenieWin-Setup-x64.exe / -arm64.exe) is GenieWin
/// itself, published as one self-contained file with the native DLLs embedded. Run from anywhere
/// else, it offers to install; installed, it runs normally.
///
/// Per-user, no admin rights: %LOCALAPPDATA%\Programs\GenieWin (Edge, Chrome, Explorer and Store
/// apps load the hook DLL from there; they refused it from %LOCALAPPDATA%\GenieWin), a Start menu
/// shortcut, "Start with Windows", and an uninstall entry in Settings › Apps (HKCU).
/// </summary>
internal static class Installer
{
    public const string QuitEventName = "GenieWin.Quit";
    private const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\GenieWin";

    public static string InstallDir => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "GenieWin");
    public static string InstalledExe => Path.Combine(InstallDir, "GenieWin.exe");
    private static string ShortcutPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.Programs), "GenieWin.lnk");

    public static string Version =>
        typeof(Installer).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion.Split('+')[0]
        ?? "0.0.0";

    /// <summary>Single-file build (the setup) running from somewhere other than the install folder.</summary>
#pragma warning disable IL3000 // empty Location is exactly how a single-file (setup) build is detected
    public static bool IsSetupRun =>
        string.IsNullOrEmpty(typeof(Installer).Assembly.Location) && // single-file publish
        !string.Equals(Path.GetFullPath(Environment.ProcessPath ?? ""), Path.GetFullPath(InstalledExe), StringComparison.OrdinalIgnoreCase);

#pragma warning restore IL3000

    public static bool IsInstalled => File.Exists(InstalledExe);

    /// <summary>
    /// The native DLLs ship inside the single-file exe. Write them next to the installed exe (or
    /// next to a portable copy) when missing or different.
    /// </summary>
    public static void ExtractNativeDlls(string dir)
    {
        foreach (var name in new[] { "GenieHook.dll", "GenieRender.dll" })
        {
            using var res = typeof(Installer).Assembly.GetManifestResourceStream("GenieWin.Native." + name);
            if (res == null) continue; // dev build: the DLLs are already copied as files
            string path = Path.Combine(dir, name);
            using var ms = new MemoryStream();
            res.CopyTo(ms);
            byte[] bytes = ms.ToArray();
            if (File.Exists(path) && new FileInfo(path).Length == bytes.Length && File.ReadAllBytes(path).AsSpan().SequenceEqual(bytes)) continue;
            try { File.WriteAllBytes(path, bytes); }
            catch (IOException)
            {
                // still loaded somewhere: move it aside (allowed for loaded files) and write the new one
                string old = path + ".old-" + Environment.TickCount64;
                File.Move(path, old);
                File.WriteAllBytes(path, bytes);
            }
        }
    }

    /// <summary>Asks a running GenieWin to quit (it listens on a named event) and waits for it.</summary>
    public static void StopRunning()
    {
        int me = Environment.ProcessId;
        var others = Process.GetProcessesByName("GenieWin").Where(p => p.Id != me).ToList();
        if (others.Count == 0) return;
        try
        {
            using var quit = EventWaitHandle.OpenExisting(QuitEventName);
            quit.Set();
        }
        catch { }
        foreach (var p in others)
        {
            try { if (!p.WaitForExit(5000)) p.Kill(); } catch { }
            p.Dispose();
        }
    }

    public static void Install(Action<string> progress)
    {
        progress("Closing GenieWin if it is running…");
        StopRunning();

        progress("Copying files…");
        Directory.CreateDirectory(InstallDir);
        string src = Environment.ProcessPath!;
        string exe = InstalledExe;
        if (File.Exists(exe))
        {
            try { File.Delete(exe); }
            catch { File.Move(exe, exe + ".old-" + Environment.TickCount64); }
        }
        File.Copy(src, exe);
        ExtractNativeDlls(InstallDir);
        foreach (var old in Directory.GetFiles(InstallDir, "*.old-*")) { try { File.Delete(old); } catch { } }

        progress("Adding Start menu entry and uninstaller…");
        CreateShortcut(ShortcutPath, exe);
        using (var k = Registry.CurrentUser.CreateSubKey(UninstallKey))
        {
            k.SetValue("DisplayName", "GenieWin");
            k.SetValue("DisplayVersion", Version);
            k.SetValue("Publisher", "GenieWin");
            k.SetValue("DisplayIcon", exe);
            k.SetValue("InstallLocation", InstallDir);
            k.SetValue("UninstallString", $"\"{exe}\" --uninstall");
            k.SetValue("QuietUninstallString", $"\"{exe}\" --uninstall --quiet");
            k.SetValue("NoModify", 1, RegistryValueKind.DWord);
            k.SetValue("NoRepair", 1, RegistryValueKind.DWord);
            k.SetValue("EstimatedSize", (int)(new FileInfo(exe).Length / 1024), RegistryValueKind.DWord);
        }
        AutoStart.Set(true, exe);
        Log.Write($"installed {Version} to {InstallDir}");
    }

    public static void Uninstall(Action<string> progress, Settings settings)
    {
        progress("Closing GenieWin…");
        StopRunning();

        if (settings.TurnedOffSystemAnimation)
        {
            Native.SetSystemMinimizeAnimation(true); // GenieWin turned it off, so put it back
            Log.Write("uninstall: Windows minimize animation turned back on");
        }

        progress("Removing Start menu entry, startup entry and uninstaller…");
        AutoStart.Set(false);
        try { File.Delete(ShortcutPath); } catch { }
        Registry.CurrentUser.DeleteSubKeyTree(UninstallKey, throwOnMissingSubKey: false);

        progress("Removing files…");
        // This exe is running and the hook DLL may still be loaded in other apps, so the folders are
        // removed by a helper once we exit, and again at the next sign-in for anything still locked.
        string dirs = $"\"{InstallDir}\" \"{Paths.Dir}\"";
        // wait until this uninstaller (which runs from the install folder) has exited, then delete
        string ps = $"Wait-Process -Id {Environment.ProcessId} -Timeout 120 -ErrorAction SilentlyContinue; " +
                    $"Start-Sleep -Milliseconds 500; Remove-Item -LiteralPath '{InstallDir}','{Paths.Dir}' -Recurse -Force -ErrorAction SilentlyContinue";
        Process.Start(new ProcessStartInfo("powershell.exe", $"-NoProfile -NonInteractive -WindowStyle Hidden -Command \"{ps}\"")
        { CreateNoWindow = true, UseShellExecute = false, WindowStyle = ProcessWindowStyle.Hidden });
        using (var k = Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\RunOnce"))
            k.SetValue("GenieWinCleanup", $"cmd.exe /c for %d in ({dirs}) do rmdir /s /q %d");
    }

    private static void CreateShortcut(string lnk, string target)
    {
        try
        {
            var t = Type.GetTypeFromProgID("WScript.Shell");
            if (t == null) return;
            dynamic shell = Activator.CreateInstance(t)!;
            dynamic s = shell.CreateShortcut(lnk);
            s.TargetPath = target;
            s.WorkingDirectory = Path.GetDirectoryName(target);
            s.Description = "Genie animation for minimizing and restoring windows";
            s.IconLocation = target + ",0";
            s.Save();
        }
        catch (Exception ex) { Log.Write("shortcut failed: " + ex.Message); }
    }
}
