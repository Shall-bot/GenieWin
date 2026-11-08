using System.IO;
using System.Text.Json;

namespace GenieWin;

internal static class Paths
{
    public static readonly string Dir = System.IO.Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "GenieWin");
}

internal static class Log
{
    private static readonly object Gate = new();
    private static readonly string File = System.IO.Path.Combine(Paths.Dir, "genie.log");

    public static void Write(string msg)
    {
        try
        {
            lock (Gate)
            {
                Directory.CreateDirectory(Paths.Dir);
                var fi = new FileInfo(File);
                if (fi.Exists && fi.Length > 512 * 1024)
                {
                    System.IO.File.Delete(File + ".old");
                    System.IO.File.Move(File, File + ".old");
                }
                System.IO.File.AppendAllText(File, $"{DateTime.Now:HH:mm:ss.fff} {msg}{Environment.NewLine}");
            }
        }
        catch { }
    }
}

internal sealed class Settings
{
    public bool Enabled { get; set; } = true;
    public bool AnimationNoticeShown { get; set; }
    /// <summary>GenieWin turned off Windows' minimize animation (user clicked); uninstall restores it.</summary>
    public bool TurnedOffSystemAnimation { get; set; }

    private static readonly string File = System.IO.Path.Combine(Paths.Dir, "settings.json");

    public static Settings Load()
    {
        try
        {
            if (System.IO.File.Exists(File))
                return JsonSerializer.Deserialize<Settings>(System.IO.File.ReadAllText(File)) ?? new Settings();
        }
        catch { }
        return new Settings();
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(Paths.Dir);
            System.IO.File.WriteAllText(File, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }
}

/// <summary>
/// "Start with Windows": a per-user entry under HKCU\...\CurrentVersion\Run (no admin rights,
/// shows up in Task Manager › Startup apps, where it can also be turned off).
/// </summary>
internal static class AutoStart
{
    private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string Name = "GenieWin";

    private static string Command => $"\"{Environment.ProcessPath}\"";

    public static bool IsEnabled()
    {
        using var k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(RunKey);
        return k?.GetValue(Name) is string;
    }

    public static void Set(bool on, string? exe = null)
    {
        string command = exe != null ? $"\"{exe}\"" : Command;
        using var k = Microsoft.Win32.Registry.CurrentUser.CreateSubKey(RunKey);
        if (on) k.SetValue(Name, command);
        else k.DeleteValue(Name, throwOnMissingValue: false);
        Log.Write($"start with Windows: {(on ? "on → " + command : "off")}");
    }

    /// <summary>Keeps the entry pointing at this exe if GenieWin was moved.</summary>
    public static void Refresh()
    {
        using var k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(RunKey);
        if (k?.GetValue(Name) is string cmd && !string.Equals(cmd, Command, StringComparison.OrdinalIgnoreCase))
            Set(true);
    }
}
