using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Effects;

namespace GenieWin;

/// <summary>Dark glass note explaining how to turn off Windows' own minimize animation.</summary>
internal sealed class NoticeWindow : Window
{
    private static readonly Brush Fg = new SolidColorBrush(Color.FromRgb(0xEC, 0xEE, 0xF4));
    private static readonly Brush Dim = new SolidColorBrush(Color.FromRgb(0xA4, 0xAB, 0xBD));
    private static readonly Brush Accent = new SolidColorBrush(Color.FromRgb(0x8F, 0xB4, 0xFF));

    public NoticeWindow(bool systemAnimationOn, bool reducedMotion)
    {
        Title = "GenieWin";
        WindowStyle = WindowStyle.None;
        AllowsTransparency = true;
        Background = Brushes.Transparent;
        ResizeMode = ResizeMode.NoResize;
        SizeToContent = SizeToContent.WidthAndHeight;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        Topmost = true;
        ShowInTaskbar = false;

        var stack = new StackPanel { Width = 420 };
        stack.Children.Add(new TextBlock
        {
            Text = "Genie is ready",
            FontSize = 18,
            FontWeight = FontWeights.SemiBold,
            Foreground = Fg,
            Margin = new Thickness(0, 0, 0, 10)
        });

        string body = systemAnimationOn
            ? "Windows still plays its own minimize animation, so you will see both. To leave only the genie, " +
              "turn off \"Animate windows when minimizing and maximizing\":\n\n" +
              "Win + R → SystemPropertiesPerformance → Visual Effects.\n\n" +
              "Settings › Accessibility › Visual effects › Animation effects also turns it off, " +
              "but that switch means \"reduce motion\", and GenieWin respects it by not animating at all."
            : "Windows' own minimize animation is already off.";
        if (reducedMotion)
            body += "\n\nAnimation effects are currently off (reduced motion), so GenieWin stays still until you turn them back on.";
        stack.Children.Add(new TextBlock { Text = body, TextWrapping = TextWrapping.Wrap, Foreground = Dim, FontSize = 13, LineHeight = 19 });

        var buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 18, 0, 0) };
        if (systemAnimationOn)
        {
            var open = MakeButton("Open Performance Options", primary: false);
            open.Click += (_, _) =>
            {
                // Only opens the dialog; the user decides what to change there.
                try { Process.Start(new ProcessStartInfo("SystemPropertiesPerformance.exe") { UseShellExecute = true }); }
                catch (Exception ex) { Log.Write("open performance options failed: " + ex.Message); }
            };
            buttons.Children.Add(open);
        }
        var ok = MakeButton("Got it", primary: true);
        ok.Click += (_, _) => Close();
        buttons.Children.Add(ok);
        stack.Children.Add(buttons);

        var card = new Border
        {
            CornerRadius = new CornerRadius(14),
            Padding = new Thickness(22, 20, 22, 18),
            Margin = new Thickness(18),
            Background = new LinearGradientBrush(Color.FromArgb(0xF2, 0x24, 0x27, 0x33), Color.FromArgb(0xF2, 0x18, 0x1A, 0x22), 90),
            BorderBrush = new SolidColorBrush(Color.FromArgb(0x40, 0xFF, 0xFF, 0xFF)),
            BorderThickness = new Thickness(1),
            Effect = new DropShadowEffect { BlurRadius = 24, ShadowDepth = 4, Opacity = 0.45, Color = Colors.Black },
            Child = stack
        };
        card.MouseLeftButtonDown += (_, e) => { if (e.ButtonState == MouseButtonState.Pressed) DragMove(); };
        Content = card;
        KeyDown += (_, e) => { if (e.Key == Key.Escape) Close(); };
    }

    private static Button MakeButton(string text, bool primary)
    {
        var bg = primary ? Color.FromArgb(0xFF, 0x3A, 0x55, 0x8C) : Color.FromArgb(0x30, 0xFF, 0xFF, 0xFF);
        var template = new ControlTemplate(typeof(Button));
        var border = new FrameworkElementFactory(typeof(Border));
        border.SetValue(Border.CornerRadiusProperty, new CornerRadius(8));
        border.SetValue(Border.BackgroundProperty, new TemplateBindingExtension(Control.BackgroundProperty));
        border.SetValue(Border.PaddingProperty, new Thickness(14, 7, 14, 7));
        var cp = new FrameworkElementFactory(typeof(ContentPresenter));
        cp.SetValue(ContentPresenter.HorizontalAlignmentProperty, HorizontalAlignment.Center);
        border.AppendChild(cp);
        template.VisualTree = border;
        var b = new Button
        {
            Content = text,
            Template = template,
            Background = new SolidColorBrush(bg),
            Foreground = primary ? Brushes.White : Accent,
            FontSize = 13,
            Margin = new Thickness(8, 0, 0, 0),
            Cursor = Cursors.Hand
        };
        return b;
    }
}
