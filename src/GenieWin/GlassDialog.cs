using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Effects;

namespace GenieWin;

/// <summary>Small dark-glass dialog (PokéTray style, no red): title, text, status line, buttons.</summary>
internal class GlassDialog : Window
{
    internal static readonly Brush Fg = new SolidColorBrush(Color.FromRgb(0xEC, 0xEE, 0xF4));
    internal static readonly Brush Dim = new SolidColorBrush(Color.FromRgb(0xA4, 0xAB, 0xBD));
    internal static readonly Brush Accent = new SolidColorBrush(Color.FromRgb(0x8F, 0xB4, 0xFF));

    private readonly TextBlock _body;
    private readonly TextBlock _status;
    private readonly StackPanel _buttons;

    public GlassDialog(string title, string body, bool showInTaskbar = false)
    {
        Title = "GenieWin";
        WindowStyle = WindowStyle.None;
        AllowsTransparency = true;
        Background = Brushes.Transparent;
        ResizeMode = ResizeMode.NoResize;
        SizeToContent = SizeToContent.WidthAndHeight;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        Topmost = !showInTaskbar;
        ShowInTaskbar = showInTaskbar;

        var stack = new StackPanel { Width = 420 };
        stack.Children.Add(new TextBlock
        {
            Text = title,
            FontSize = 18,
            FontWeight = FontWeights.SemiBold,
            Foreground = Fg,
            Margin = new Thickness(0, 0, 0, 10)
        });
        _body = new TextBlock { Text = body, TextWrapping = TextWrapping.Wrap, Foreground = Dim, FontSize = 13, LineHeight = 19 };
        stack.Children.Add(_body);
        _status = new TextBlock { TextWrapping = TextWrapping.Wrap, Foreground = Accent, FontSize = 12.5, Margin = new Thickness(0, 12, 0, 0), Visibility = Visibility.Collapsed };
        stack.Children.Add(_status);
        _buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 18, 0, 0) };
        stack.Children.Add(_buttons);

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
    }

    public string Body { set => _body.Text = value; }

    public void SetStatus(string? text)
    {
        _status.Text = text ?? "";
        _status.Visibility = string.IsNullOrEmpty(text) ? Visibility.Collapsed : Visibility.Visible;
    }

    public Button AddButton(string text, bool primary, Action onClick)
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
        b.Click += (_, _) => onClick();
        _buttons.Children.Add(b);
        return b;
    }

    public void ClearButtons() => _buttons.Children.Clear();
}
