# Draws the Nexus/GitHub cover image (1920x1080) with System.Drawing. No game assets are used.
param([string]$Out = (Join-Path $PSScriptRoot '..\assets\cover.png'))
Add-Type -AssemblyName System.Drawing
$W = 1920; $H = 1080
$bmp = New-Object System.Drawing.Bitmap $W, $H
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'; $g.InterpolationMode = 'HighQualityBicubic'

function RoundRect($x, $y, $w, $h, $r) {
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $r * 2
    $p.AddArc($x, $y, $d, $d, 180, 90); $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90); $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure(); return $p
}

# background: near-black with a warm ember glow low in the frame
$bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush ([System.Drawing.Point]::new(0, 0)), ([System.Drawing.Point]::new(0, $H)), ([System.Drawing.Color]::FromArgb(255, 12, 11, 10)), ([System.Drawing.Color]::FromArgb(255, 30, 22, 16))
$g.FillRectangle($bg, 0, 0, $W, $H)
$glow = New-Object System.Drawing.Drawing2D.GraphicsPath
$glow.AddEllipse(-200, 520, $W + 400, 900)
$pg = New-Object System.Drawing.Drawing2D.PathGradientBrush $glow
$pg.CenterColor = [System.Drawing.Color]::FromArgb(150, 214, 104, 28)
$pg.SurroundColors = @([System.Drawing.Color]::FromArgb(0, 214, 104, 28))
$g.FillPath($pg, $glow)

# keycaps: Alt + F4
$keyFill = New-Object System.Drawing.Drawing2D.LinearGradientBrush ([System.Drawing.Point]::new(0, 250)), ([System.Drawing.Point]::new(0, 520)), ([System.Drawing.Color]::FromArgb(255, 58, 52, 46)), ([System.Drawing.Color]::FromArgb(255, 30, 27, 24))
$edge = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 226, 150, 70)), 4
$shadow = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(110, 0, 0, 0))
$keyFont = New-Object System.Drawing.Font 'Georgia', 92, ([System.Drawing.FontStyle]::Bold), ([System.Drawing.GraphicsUnit]::Pixel)
$plusFont = New-Object System.Drawing.Font 'Georgia', 110, ([System.Drawing.FontStyle]::Regular), ([System.Drawing.GraphicsUnit]::Pixel)
$ember = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 240, 168, 84))
$sf = New-Object System.Drawing.StringFormat; $sf.Alignment = 'Center'; $sf.LineAlignment = 'Center'

$keys = @(@{ t = 'Alt'; x = 440; w = 360 }, @{ t = 'F4'; x = 1000; w = 360 })
foreach ($k in $keys) {
    $g.FillPath($shadow, (RoundRect ($k.x + 8) 276 $k.w 250 36))
    $path = RoundRect $k.x 262 $k.w 250 36
    $g.FillPath($keyFill, $path); $g.DrawPath($edge, $path)
    $g.DrawString($k.t, $keyFont, $ember, ([System.Drawing.RectangleF]::new($k.x, 262, $k.w, 250)), $sf)
}
$g.DrawString('+', $plusFont, (New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 200, 190, 175))), ([System.Drawing.RectangleF]::new(800, 262, 200, 250)), $sf)

# title
$title = New-Object System.Drawing.Font 'Georgia', 112, ([System.Drawing.FontStyle]::Bold), ([System.Drawing.GraphicsUnit]::Pixel)
$sub = New-Object System.Drawing.Font 'Georgia', 64, ([System.Drawing.FontStyle]::Italic), ([System.Drawing.GraphicsUnit]::Pixel)
$small = New-Object System.Drawing.Font 'Segoe UI Semibold', 40, ([System.Drawing.FontStyle]::Regular), ([System.Drawing.GraphicsUnit]::Pixel)
$white = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 244, 238, 228))
$dim = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 190, 176, 156))
$full = [System.Drawing.RectangleF]::new(0, 590, $W, 140); $g.DrawString('ALT-F4 QUIT', $title, $white, $full, $sf)
$g.DrawString('(with saving)', $sub, $ember, ([System.Drawing.RectangleF]::new(0, 715, $W, 90)), $sf)

# status line: what it does
$g.DrawString('Alt+F4 saves first. Verified. Then it closes.', $small, $dim, ([System.Drawing.RectangleF]::new(0, 850, $W, 60)), $sf)
$g.DrawString('DARK SOULS REMASTERED  -  DLL MOD', $small, (New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 150, 138, 120))), ([System.Drawing.RectangleF]::new(0, 940, $W, 60)), $sf)

New-Item -ItemType Directory (Split-Path $Out) -Force | Out-Null
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose(); $bmp.Dispose()
"wrote $Out"
