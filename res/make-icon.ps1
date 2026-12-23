# Gera icon.ico no mesmo desenho do icone da bandeja.
Add-Type -AssemblyName System.Drawing
$sizes = 16, 24, 32, 48, 64, 256
$pngs = foreach ($n in $sizes) {
    $bmp = New-Object Drawing.Bitmap $n, $n; $g = [Drawing.Graphics]::FromImage($bmp); $g.SmoothingMode = 'AntiAlias'; $k = $n / 32.0
    $p = New-Object Drawing.Drawing2D.GraphicsPath; $d = 16 * $k
    $p.AddArc($k, $k, $d, $d, 180, 90); $p.AddArc(31 * $k - $d, $k, $d, $d, 270, 90); $p.AddArc(31 * $k - $d, 31 * $k - $d, $d, $d, 0, 90); $p.AddArc($k, 31 * $k - $d, $d, $d, 90, 90); $p.CloseFigure()
    $g.FillPath((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(28, 30, 38))), $p)
    $c = [Drawing.Color]::FromArgb(0x47, 0xB5, 0xC4); $pen = New-Object Drawing.Pen $c, (3.2 * $k); $pen.StartCap = 'Round'
    $g.DrawArc($pen, 7 * $k, 7 * $k, 18 * $k, 18 * $k, -60, 300)
    $g.FillPolygon((New-Object Drawing.SolidBrush $c), [Drawing.PointF[]]@((New-Object Drawing.PointF (13.5 * $k), (11.5 * $k)), (New-Object Drawing.PointF (13.5 * $k), (20.5 * $k)), (New-Object Drawing.PointF (20.5 * $k), (16 * $k))))
    $g.Dispose(); $ms = New-Object IO.MemoryStream; $bmp.Save($ms, [Drawing.Imaging.ImageFormat]::Png); , $ms.ToArray()
}
$out = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $out
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count); $offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) { $n = $sizes[$i]; $d = $pngs[$i]; $w.Write([byte]($n % 256)); $w.Write([byte]($n % 256)); $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$d.Length); $w.Write([uint32]$offset); $offset += $d.Length }
foreach ($d in $pngs) { $w.Write($d) }
[IO.File]::WriteAllBytes((Join-Path $PSScriptRoot 'icon.ico'), $out.ToArray())
