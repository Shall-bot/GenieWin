# Draws GenieWin.ico (16-256 px): a light-blue genie funnel on a dark glass tile (no red).
param([string]$Out = "$PSScriptRoot\..\src\GenieWin\GenieWin.ico")
Add-Type -AssemblyName System.Drawing
$sizes = 16, 24, 32, 48, 64, 128, 256
$pngs = @()
foreach ($n in $sizes) {
  $bmp = New-Object System.Drawing.Bitmap $n, $n
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.SmoothingMode = 'AntiAlias'; $g.Clear([System.Drawing.Color]::Transparent)
  $s = $n / 32.0
  $tile = New-Object System.Drawing.Drawing2D.GraphicsPath
  $r = 8 * $s; $d = 2 * $r; $x = 1 * $s; $y = 1 * $s; $w = 30 * $s
  $tile.AddArc($x, $y, $d, $d, 180, 90); $tile.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
  $tile.AddArc($x + $w - $d, $y + $w - $d, $d, $d, 0, 90); $tile.AddArc($x, $y + $w - $d, $d, $d, 90, 90); $tile.CloseFigure()
  $bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.PointF 0, 0), (New-Object System.Drawing.PointF 0, $n), ([System.Drawing.Color]::FromArgb(255, 52, 58, 76)), ([System.Drawing.Color]::FromArgb(255, 26, 28, 38))
  $g.FillPath($bg, $tile)
  $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(90, 255, 255, 255)), ([Math]::Max(1, $s))
  $g.DrawPath($pen, $tile)
  $p = New-Object System.Drawing.Drawing2D.GraphicsPath
  $p.AddLine(7*$s, 7*$s, 25*$s, 7*$s)
  $p.AddBezier(25*$s, 7*$s, 25*$s, 17*$s, 18*$s, 18*$s, 17.5*$s, 26*$s)
  $p.AddLine(17.5*$s, 26*$s, 14.5*$s, 26*$s)
  $p.AddBezier(14.5*$s, 26*$s, 14*$s, 18*$s, 7*$s, 17*$s, 7*$s, 7*$s)
  $p.CloseFigure()
  $fill = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.PointF 0, (7*$s)), (New-Object System.Drawing.PointF 0, (26*$s + 1)), ([System.Drawing.Color]::FromArgb(255, 170, 200, 255)), ([System.Drawing.Color]::FromArgb(255, 120, 140, 240))
  $g.FillPath($fill, $p)
  $g.Dispose()
  $ms = New-Object System.IO.MemoryStream; $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
  $pngs += ,($ms.ToArray())
}
# ICO container with PNG-compressed entries
$fs = [System.IO.File]::Create((Resolve-Path -LiteralPath (Split-Path $Out)).Path + "\" + (Split-Path $Out -Leaf))
$bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
  $n = $sizes[$i]; $b = if ($n -ge 256) { 0 } else { $n }
  $bw.Write([byte]$b); $bw.Write([byte]$b); $bw.Write([byte]0); $bw.Write([byte]0)
  $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$offset)
  $offset += $pngs[$i].Length
}
foreach ($png in $pngs) { $bw.Write($png) }
$bw.Close()
"wrote $Out"
