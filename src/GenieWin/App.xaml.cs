using System.Drawing;
using System.Drawing.Drawing2D;
using System.Threading;
using System.Windows;
using WinForms = System.Windows.Forms;

namespace GenieWin;

public partial class App : System.Windows.Application
{
    private static Mutex? _single;
    private GenieController? _controller;
    private WinForms.NotifyIcon? _tray;
    private WinForms.ToolStripMenuItem? _enableItem, _statusItem, _startupItem;
    private Icon? _icon;
    private Settings _settings = new();

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        // WPF only draws the small notice window now; the genie has its own Direct3D 11 renderer
        // (GenieRender.dll). Keeping WPF in software mode avoids its ~100 MB Direct3D 9 device.
        System.Windows.Media.RenderOptions.ProcessRenderMode = System.Windows.Interop.RenderMode.SoftwareOnly;
        _single = new Mutex(true, "GenieWin.SingleInstance", out bool first);
        if (!first) { Shutdown(); return; }

        DispatcherUnhandledException += (_, ex) => { Log.Write("unhandled: " + ex.Exception); ex.Handled = true; };
        Log.Write($"start; system minimize animation={(Native.SystemMinimizeAnimationOn() ? "on" : "off")}, " +
                  $"client area animation={(Native.ClientAreaAnimationOn() ? "on" : "off")}");

        _settings = Settings.Load();
        try { AutoStart.Refresh(); } catch (Exception ex) { Log.Write("startup entry: " + ex.Message); }
        _controller = new GenieController();
        CreateTray();
        _controller.SetEnabled(_settings.Enabled);
        UpdateMenu();

        if (!_settings.AnimationNoticeShown && Native.SystemMinimizeAnimationOn())
        {
            _settings.AnimationNoticeShown = true;
            _settings.Save();
            ShowNotice();
        }
    }

    private void ShowNotice() =>
        new NoticeWindow(Native.SystemMinimizeAnimationOn(), !Native.ClientAreaAnimationOn()).Show();

    private void CreateTray()
    {
        _icon = MakeIcon();
        var menu = new WinForms.ContextMenuStrip { Renderer = new DarkRenderer(), ShowImageMargin = false, ShowCheckMargin = true };
        menu.Font = new Font("Segoe UI", 9.5f);
        _enableItem = new WinForms.ToolStripMenuItem("Genie animations", null, (_, _) => Toggle());
        _statusItem = new WinForms.ToolStripMenuItem("") { Enabled = false };
        _startupItem = new WinForms.ToolStripMenuItem("Start with Windows", null, (_, _) =>
        {
            try { AutoStart.Set(!AutoStart.IsEnabled()); } catch (Exception ex) { Log.Write("startup entry: " + ex.Message); }
            UpdateMenu();
        });
        var help = new WinForms.ToolStripMenuItem("Setup help…", null, (_, _) => ShowNotice());
        var quit = new WinForms.ToolStripMenuItem("Quit", null, (_, _) => Quit());
        menu.Items.AddRange(new WinForms.ToolStripItem[] { _enableItem, _statusItem, _startupItem, help, new WinForms.ToolStripSeparator(), quit });
        menu.Opening += (_, _) => UpdateMenu();

        _tray = new WinForms.NotifyIcon { Icon = _icon, Text = "GenieWin", ContextMenuStrip = menu, Visible = true };
        _tray.MouseClick += (_, ev) => { if (ev.Button == WinForms.MouseButtons.Left) Toggle(); };
    }

    private void Toggle()
    {
        if (_controller == null) return;
        _settings.Enabled = !_controller.Enabled;
        _settings.Save();
        _controller.SetEnabled(_settings.Enabled);
        UpdateMenu();
    }

    private void UpdateMenu()
    {
        if (_enableItem == null || _statusItem == null || _controller == null || _tray == null) return;
        _enableItem.Checked = _controller.Enabled;
        if (_startupItem != null) _startupItem.Checked = AutoStart.IsEnabled();
        string status = !Native.ClientAreaAnimationOn() ? "Reduced motion is on: paused"
            : Native.SystemMinimizeAnimationOn() ? "Windows animation is also on"
            : "Windows animation is off ✓";
        _statusItem.Text = status;
        _tray.Text = _controller.Enabled ? "GenieWin: on" : "GenieWin: off";
    }

    private void Quit()
    {
        _controller?.Dispose();
        if (_tray != null) { _tray.Visible = false; _tray.Dispose(); }
        _icon?.Dispose();
        Log.Write("quit");
        Shutdown();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        if (_tray != null) _tray.Visible = false;
        base.OnExit(e);
    }

    /// <summary>Small funnel glyph on a dark glass tile (no red).</summary>
    private static Icon MakeIcon()
    {
        using var bmp = new Bitmap(32, 32);
        using (var g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.Clear(Color.Transparent);
            using var tile = RoundRect(new RectangleF(1, 1, 30, 30), 8);
            using var bg = new LinearGradientBrush(new PointF(0, 0), new PointF(0, 32), Color.FromArgb(255, 52, 58, 76), Color.FromArgb(255, 26, 28, 38));
            g.FillPath(bg, tile);
            using var edge = new Pen(Color.FromArgb(90, 255, 255, 255), 1);
            g.DrawPath(edge, tile);

            // genie: a wide window top narrowing into a small mouth at the bottom
            using var p = new GraphicsPath();
            p.AddLine(7, 7, 25, 7);
            p.AddBezier(25, 7, 25, 17, 18, 18, 17.5f, 26);
            p.AddLine(17.5f, 26, 14.5f, 26);
            p.AddBezier(14.5f, 26, 14, 18, 7, 17, 7, 7);
            p.CloseFigure();
            using var fill = new LinearGradientBrush(new PointF(0, 7), new PointF(0, 26), Color.FromArgb(255, 170, 200, 255), Color.FromArgb(255, 120, 140, 240));
            g.FillPath(fill, p);
        }
        IntPtr h = bmp.GetHicon();
        var icon = (Icon)Icon.FromHandle(h).Clone();
        DestroyIcon(h);
        return icon;
    }

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern bool DestroyIcon(IntPtr h);

    private static GraphicsPath RoundRect(RectangleF r, float rad)
    {
        var p = new GraphicsPath();
        float d = rad * 2;
        p.AddArc(r.Left, r.Top, d, d, 180, 90);
        p.AddArc(r.Right - d, r.Top, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        p.AddArc(r.Left, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }

    private sealed class DarkRenderer : WinForms.ToolStripProfessionalRenderer
    {
        public DarkRenderer() : base(new DarkColors()) { RoundedEdges = true; }

        protected override void OnRenderItemText(WinForms.ToolStripItemTextRenderEventArgs e)
        {
            e.TextColor = e.Item.Enabled ? Color.FromArgb(236, 238, 244) : Color.FromArgb(150, 156, 172);
            base.OnRenderItemText(e);
        }

        protected override void OnRenderItemCheck(WinForms.ToolStripItemImageRenderEventArgs e)
        {
            var r = e.ImageRectangle;
            e.Graphics.SmoothingMode = SmoothingMode.AntiAlias;
            using var pen = new Pen(Color.FromArgb(143, 180, 255), 2f);
            e.Graphics.DrawLines(pen, new[]
            {
                new PointF(r.Left + r.Width * 0.2f, r.Top + r.Height * 0.55f),
                new PointF(r.Left + r.Width * 0.42f, r.Top + r.Height * 0.75f),
                new PointF(r.Left + r.Width * 0.8f, r.Top + r.Height * 0.28f)
            });
        }
    }

    private sealed class DarkColors : WinForms.ProfessionalColorTable
    {
        private static readonly Color Bg = Color.FromArgb(32, 34, 44);
        private static readonly Color Hover = Color.FromArgb(52, 58, 78);
        private static readonly Color Line = Color.FromArgb(64, 68, 84);
        public override Color ToolStripDropDownBackground => Bg;
        public override Color ImageMarginGradientBegin => Bg;
        public override Color ImageMarginGradientMiddle => Bg;
        public override Color ImageMarginGradientEnd => Bg;
        public override Color MenuBorder => Line;
        public override Color MenuItemBorder => Hover;
        public override Color MenuItemSelected => Hover;
        public override Color MenuItemSelectedGradientBegin => Hover;
        public override Color MenuItemSelectedGradientEnd => Hover;
        public override Color SeparatorDark => Line;
        public override Color SeparatorLight => Bg;
        public override Color CheckBackground => Bg;
        public override Color CheckSelectedBackground => Hover;
        public override Color CheckPressedBackground => Hover;
    }
}
