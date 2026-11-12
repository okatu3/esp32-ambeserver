# Writes dstar_pc.ico: a dark rounded square, inside it a black panel with a grey rim, "D-STAR" and a glowing
# green "PC" over a yellow bar (the PTT colour). Sizes 16..256, drawn with GDI+ (System.Drawing).
# Run:  powershell -ExecutionPolicy Bypass -File make_icon.ps1   (the .ico is committed; run again only to
# change the design)
Add-Type -AssemblyName System.Drawing

function RoundRect([single]$x, [single]$y, [single]$w, [single]$h, [single]$r) {
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = 2 * $r
    $p.AddArc($x, $y, $d, $d, 180, 90)
    $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure()
    return ,$p
}

# Text as an outline path, centred on cx, letters $track apart; returns the path.
function TextPath([string]$text, [string]$face, [int]$style, [single]$em, [single]$cx, [single]$top, [single]$track) {
    $fam = New-Object System.Drawing.FontFamily($face)
    $fmt = [System.Drawing.StringFormat]::GenericTypographic
    $g0 = [System.Drawing.Graphics]::FromImage((New-Object System.Drawing.Bitmap 1, 1))
    $font = New-Object System.Drawing.Font($fam, $em, [System.Drawing.FontStyle]$style, [System.Drawing.GraphicsUnit]::Pixel)
    $widths = @()
    $total = 0.0
    foreach ($ch in $text.ToCharArray()) {
        $w = $g0.MeasureString([string]$ch, $font, 10000, $fmt).Width
        $widths += $w
        $total += $w + $track
    }
    $total -= $track
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $x = $cx - $total / 2
    $i = 0
    foreach ($ch in $text.ToCharArray()) {
        $p.AddString([string]$ch, $fam, $style, $em, (New-Object System.Drawing.PointF($x, $top)), $fmt)
        $x += $widths[$i] + $track
        $i++
    }
    $g0.Dispose()
    return ,$p
}

function Draw([int]$n) {
    $S = 1024                                   # master size, scaled down for smooth edges
    $bmp = New-Object System.Drawing.Bitmap($S, $S, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([System.Drawing.Color]::Transparent)
    $u = $S / 512.0
    $small = $n -le 32                          # small sizes: no "D-STAR" line, bigger letters, thicker rim

    $outer = RoundRect 0 0 $S $S (104 * $u)
    $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 22, 24, 28))), $outer)
    $inset = if ($small) { 34 } else { 50 }
    $rim = if ($small) { 22 } else { 12 }
    $panel = RoundRect ($inset * $u) ($inset * $u) ($S - 2 * $inset * $u) ($S - 2 * $inset * $u) (58 * $u)
    $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 5, 5, 6))), $panel)
    $g.DrawPath((New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 60, 63, 68)), ($rim * $u)), $panel)

    $green = [System.Drawing.Color]::FromArgb(255, 125, 252, 154)
    if (-not $small) {
        $t = TextPath 'D-STAR' 'Consolas' 0 (26 * $u) (256 * $u) (160 * $u) (9 * $u)
        $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 104, 200, 132))), $t)
    }
    $em = if ($small) { 250 } else { 106 }
    $top = if ($small) { 60 } else { 192 }
    $pc = TextPath 'PC' 'Segoe UI' 1 ($em * $u) (256 * $u) ($top * $u) (2 * $u)
    foreach ($w in 46, 34, 24, 14, 6) {         # glow: wide soft outlines under the letters
        $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(14, 125, 252, 154)), ($w * $u)
        $pen.LineJoin = 'Round'
        $g.DrawPath($pen, $pc)
    }
    $g.FillPath((New-Object System.Drawing.SolidBrush $green), $pc)

    $by = if ($small) { 372 } else { 346 }
    $bh = if ($small) { 30 } else { 13 }
    $bx = if ($small) { 112 } else { 136 }
    $bar = RoundRect ($bx * $u) ($by * $u) ((512 - 2 * $bx) * $u) ($bh * $u) ($bh * $u / 2)
    $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 242, 183, 5))), $bar)
    $g.Dispose()

    $out = New-Object System.Drawing.Bitmap($n, $n, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g2 = [System.Drawing.Graphics]::FromImage($out)
    $g2.InterpolationMode = 'HighQualityBicubic'
    $g2.PixelOffsetMode = 'HighQuality'
    $g2.CompositingQuality = 'HighQuality'
    $g2.DrawImage($bmp, (New-Object System.Drawing.Rectangle 0, 0, $n, $n), 0, 0, $S, $S, [System.Drawing.GraphicsUnit]::Pixel)
    $g2.Dispose()
    $bmp.Dispose()
    return $out
}

function BmpEntry([System.Drawing.Bitmap]$b) {
    $n = $b.Width
    $ms = New-Object System.IO.MemoryStream
    $w = New-Object System.IO.BinaryWriter $ms
    $w.Write([uint32]40); $w.Write([int32]$n); $w.Write([int32]($n * 2)); $w.Write([uint16]1); $w.Write([uint16]32)
    $w.Write([uint32]0); $w.Write([uint32]0); $w.Write([int32]0); $w.Write([int32]0); $w.Write([uint32]0); $w.Write([uint32]0)
    $rect = New-Object System.Drawing.Rectangle 0, 0, $n, $n
    $data = $b.LockBits($rect, 'ReadOnly', [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $row = New-Object byte[] ($n * 4)
    for ($y = $n - 1; $y -ge 0; $y--) {          # bottom-up BGRA
        [System.Runtime.InteropServices.Marshal]::Copy([IntPtr]($data.Scan0.ToInt64() + $y * $data.Stride), $row, 0, $n * 4)
        $w.Write($row)
    }
    $b.UnlockBits($data)
    $w.Write((New-Object byte[] (([math]::Floor(($n + 31) / 32) * 4) * $n)))   # AND mask (alpha is used instead)
    $w.Flush()
    return ,$ms.ToArray()
}

$sizes = 16, 24, 32, 48, 64, 128, 256
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$entries = @()
foreach ($n in $sizes) {
    $b = Draw $n
    if ($n -eq 256) { $b.Save((Join-Path $dir 'dstar_pc_icon.png'), [System.Drawing.Imaging.ImageFormat]::Png) }
    $entries += ,(BmpEntry $b)
    $b.Dispose()
}
$ms = New-Object System.IO.MemoryStream
$w = New-Object System.IO.BinaryWriter $ms
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $n = $sizes[$i]
    $w.Write([byte]($n % 256)); $w.Write([byte]($n % 256)); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$entries[$i].Length); $w.Write([uint32]$offset)
    $offset += $entries[$i].Length
}
foreach ($e in $entries) { $w.Write($e) }
$w.Flush()
$path = Join-Path $dir 'dstar_pc.ico'
[System.IO.File]::WriteAllBytes($path, $ms.ToArray())
"wrote $path $($ms.Length) bytes"
