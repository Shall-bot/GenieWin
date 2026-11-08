using System.Diagnostics;

namespace GenieWin;

/// <summary>
/// First-run note about Windows' own minimize animation (it plays alongside the genie otherwise).
/// "Turn it off for me" changes only that one setting, and only when the user clicks it; the
/// uninstaller turns it back on.
/// </summary>
internal sealed class NoticeWindow : GlassDialog
{
    public NoticeWindow(bool systemAnimationOn, bool reducedMotion, Settings settings)
        : base("Genie is ready", BodyText(systemAnimationOn, reducedMotion))
    {
        if (systemAnimationOn)
        {
            AddButton("Turn it off for me", primary: true, () =>
            {
                if (Native.SetSystemMinimizeAnimation(false))
                {
                    settings.TurnedOffSystemAnimation = true;
                    settings.Save();
                    Log.Write("system minimize animation turned off (user clicked)");
                    Close();
                }
                else SetStatus("Windows didn't accept the change. Use Performance Options instead.");
            });
            AddButton("Open Performance Options", primary: false, () =>
            {
                try { Process.Start(new ProcessStartInfo("SystemPropertiesPerformance.exe") { UseShellExecute = true }); }
                catch (Exception ex) { Log.Write("open performance options failed: " + ex.Message); }
            });
            AddButton("Not now", primary: false, Close);
        }
        else AddButton("Got it", primary: true, Close);
        KeyDown += (_, e) => { if (e.Key == System.Windows.Input.Key.Escape) Close(); };
    }

    private static string BodyText(bool systemAnimationOn, bool reducedMotion)
    {
        string body = systemAnimationOn
            ? "Windows still plays its own minimize animation, so you would see both. GenieWin can turn off " +
              "just that one effect (\"Animate windows when minimizing and maximizing\"); uninstalling GenieWin " +
              "turns it back on.\n\nOr do it yourself: Win + R → SystemPropertiesPerformance → Visual Effects."
            : "Windows' own minimize animation is already off, so only the genie plays.";
        if (reducedMotion)
            body += "\n\nAnimation effects are off in Settings › Accessibility (reduced motion), so GenieWin stays still until you turn them back on.";
        return body;
    }
}
