using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;

namespace GenieWin;

/// <summary>
/// macOS-style genie, lifted from PokéTray's DrawerWindow and made independent of the drawer.
///
/// The picture is cut into thin horizontal slices (2 device px) that span the region between the
/// content's far edge and the target. Each slice is a Rectangle filled with an ImageBrush whose
/// Viewbox selects exactly its band of the picture, so the GPU draws each pixel once. A sine funnel
/// s = (1 - cos(pi*k)) / 2 narrows the slices towards the target (k = 0 far edge, 1 target).
///
/// One progress value t (0 = inside the target, 1 = full picture) drives everything. It is
/// integrated from real frame time on CompositionTarget.Rendering, so reversing mid-way is seamless.
///  - Flow (t 0 to 0.74, EaseInOutCubic): the content slides through the funnel.
///  - Fan  (start 0.36 + 0.30k, duration 0.34): the funnel relaxes into the rectangle, starting at
///    the far edge and rolling towards the target.
/// </summary>
public sealed class GenieEngine
{
    private sealed class Slice
    {
        public Rectangle Rect = null!;
        public ImageBrush Brush = null!;
        public MatrixTransform Xf = null!;
        public double Y;         // slice top in layer coordinates
        public double K;         // 0 at the far edge, 1 at the target
        public double FunnelSx;  // width factor inside the funnel
        public double FunnelDx;  // horizontal drift towards the target
    }

    private readonly Canvas _layer;
    private readonly List<Slice> _slices = new();
    private BitmapSource? _image;
    private Rect _content;          // where the full picture sits (layer DIPs)
    private double _imgScaleY;      // image units per layer DIP (vertical)
    private double _stepDip;
    private double _hidden;         // flow offset at which the content is fully inside the target
    private int _dir;
    private double _durMs;
    private TimeSpan? _lastFrame;
    private Action? _done;

    public GenieEngine(Canvas layer)
    {
        _layer = layer;
        if (Environment.GetEnvironmentVariable("GENIEWIN_EDGE") == "aliased")
            RenderOptions.SetEdgeMode(_layer, EdgeMode.Aliased);
    }

    public double T { get; private set; }
    public bool Running { get; private set; }

    /// <summary>Fired after each applied frame with the current t (for cross-fades etc.).</summary>
    public event Action<double>? Frame;

    /// <param name="image">Picture of the content.</param>
    /// <param name="content">Rect of the full content in layer DIPs.</param>
    /// <param name="target">Point the funnel ends in (layer DIPs), above or below the content.</param>
    /// <param name="mouthWidth">Funnel width at the target (DIPs).</param>
    /// <param name="deviceScale">Device pixels per DIP (vertical), to snap slices to the pixel grid.</param>
    /// <param name="stepPx">Slice height in device px (2 = smooth curve).</param>
    public void Build(BitmapSource image, Rect content, Point target, double mouthWidth, double deviceScale, int stepPx = 2)
    {
        Clear();
        _image = image;
        _content = content;
        _imgScaleY = image.Height / content.Height; // image.Height is in image DIPs (96 dpi = px)

        bool contentAbove = target.Y >= content.Top + content.Height / 2; // target below → flow down
        double regionTop = contentAbove ? content.Top : Math.Min(target.Y, content.Top);
        double regionBottom = contentAbove ? Math.Max(target.Y, content.Bottom) : content.Bottom;
        double regionH = regionBottom - regionTop;

        // Keep the slice count reasonable for very tall regions (4K portrait etc.).
        double regionPx = regionH * deviceScale;
        stepPx = Math.Max(stepPx, (int)Math.Ceiling(regionPx / 700));
        _stepDip = stepPx / deviceScale;
        double regionTopSnapped = Math.Round(regionTop * deviceScale) / deviceScale;
        int n = (int)Math.Ceiling((regionH + (regionTop - regionTopSnapped)) / _stepDip);

        double contentTopInRegion = content.Top - regionTopSnapped;
        _hidden = contentAbove ? regionH - contentTopInRegion : -(contentTopInRegion + content.Height);

        double targetDx = target.X - (content.Left + content.Width / 2);
        double mouthSx = Math.Clamp(mouthWidth / content.Width, 0.01, 1);

        for (int i = 0; i < n; i++)
        {
            double k = (i + 0.5) / n;
            if (!contentAbove) k = 1 - k;
            double s = (1 - Math.Cos(Math.PI * k)) / 2;

            var brush = new ImageBrush(image)
            {
                Stretch = Stretch.Fill,
                ViewboxUnits = BrushMappingMode.Absolute,
                TileMode = TileMode.None
            };
            RenderOptions.SetBitmapScalingMode(brush,
                Environment.GetEnvironmentVariable("GENIEWIN_SCALE") == "nearest" ? BitmapScalingMode.NearestNeighbor : BitmapScalingMode.Linear);
            RenderOptions.SetCachingHint(brush, CachingHint.Cache);
            var xf = new MatrixTransform();
            var rect = new Rectangle
            {
                Width = content.Width,
                Height = _stepDip,
                Fill = brush,
                RenderTransform = xf,
                SnapsToDevicePixels = false,
                IsHitTestVisible = false
            };
            double y = regionTopSnapped + i * _stepDip;
            Canvas.SetLeft(rect, content.Left);
            Canvas.SetTop(rect, y);
            _layer.Children.Add(rect);

            _slices.Add(new Slice
            {
                Rect = rect,
                Brush = brush,
                Xf = xf,
                Y = y,
                K = k,
                FunnelSx = 1 + (mouthSx - 1) * s,
                FunnelDx = targetDx * s
            });
        }
    }

    public void Run(int dir, double durMs, Action? onDone)
    {
        _dir = dir;
        _durMs = durMs;
        _lastFrame = null;
        _done = onDone;
        Running = true;
        CompositionTarget.Rendering -= OnFrame;
        CompositionTarget.Rendering += OnFrame;
    }

    public void Stop()
    {
        CompositionTarget.Rendering -= OnFrame;
        Running = false;
        _done = null;
    }

    /// <summary>Removes all slices and drops every reference to the picture.</summary>
    public void Clear()
    {
        Stop();
        foreach (var sl in _slices) sl.Brush.ImageSource = null;
        _slices.Clear();
        _layer.Children.Clear();
        _image = null;
    }

    public void Apply(double t)
    {
        T = t;
        double flow = EaseInOutCubic(Clamp01(t / 0.74));
        double offset = _hidden * (1 - flow);
        double cx = _content.Width / 2;
        double imgW = _image?.Width ?? 0;

        foreach (var sl in _slices)
        {
            double start = 0.36 + 0.30 * sl.K;
            double fan = SmoothStep(EaseOutCubic(Clamp01((t - start) / 0.34)));
            double sx = sl.FunnelSx + (1 - sl.FunnelSx) * fan;
            double dx = sl.FunnelDx * (1 - fan);

            double contentY = sl.Y - _content.Top - offset;
            if (contentY + _stepDip <= 0 || contentY >= _content.Height)
            {
                if (sl.Rect.Visibility != Visibility.Hidden) sl.Rect.Visibility = Visibility.Hidden;
                continue;
            }
            if (sl.Rect.Visibility != Visibility.Visible) sl.Rect.Visibility = Visibility.Visible;

            sl.Brush.Viewbox = new Rect(0, contentY * _imgScaleY, imgW, _stepDip * _imgScaleY);
            sl.Xf.Matrix = new Matrix(sx, 0, 0, 1, cx * (1 - sx) + dx, 0);
        }
        Frame?.Invoke(t);
    }

    private void OnFrame(object? sender, EventArgs e)
    {
        if (e is not RenderingEventArgs re) return;
        if (_lastFrame == re.RenderingTime) return; // Rendering can fire more than once per frame

        if (_lastFrame is TimeSpan last)
        {
            double dt = (re.RenderingTime - last).TotalMilliseconds;
            dt = Math.Min(dt, 50); // a stalled frame should not skip the whole animation
            T = Clamp01(T + _dir * dt / _durMs);
        }
        _lastFrame = re.RenderingTime;
        Apply(T);

        if ((_dir > 0 && T >= 1) || (_dir < 0 && T <= 0))
        {
            CompositionTarget.Rendering -= OnFrame;
            Running = false;
            var done = _done;
            _done = null;
            done?.Invoke();
        }
    }

    public static double Clamp01(double x) => x < 0 ? 0 : x > 1 ? 1 : x;
    public static double EaseInOutCubic(double x) => x < 0.5 ? 4 * x * x * x : 1 - Math.Pow(-2 * x + 2, 3) / 2;
    public static double EaseOutCubic(double x) => 1 - Math.Pow(1 - x, 3);
    public static double SmoothStep(double x) => x * x * (3 - 2 * x);
}
