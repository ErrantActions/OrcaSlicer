# Regenerate the original Errant3D E3 artwork with Windows' built-in rasterizer.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = Split-Path $PSScriptRoot -Parent
$images = Join-Path $root 'resources\images'
$utf8 = [System.Text.UTF8Encoding]::new($false)
$accent = '#F97316'
$background = '#172033'
$monogram = 'M20 24H46V34H30V45H43V55H30V66H46V76H20Z M54 24H80V76H54V66H70V55H57V45H70V34H54Z'
$glyphs = @{
    E = '11111/10000/10000/11110/10000/10000/11111'
    R = '11110/10001/10001/11110/10100/10010/10001'
    A = '01110/10001/10001/11111/10001/10001/10001'
    N = '10001/11001/11001/10101/10011/10011/10001'
    T = '11111/00100/00100/00100/00100/00100/00100'
    '3' = '11110/00001/00001/01110/00001/00001/11110'
    D = '11110/10001/10001/10001/10001/10001/11110'
}

function Wordmark([int]$x, [int]$y, [int]$unit, [string]$color) {
    $rects = [System.Text.StringBuilder]::new()
    foreach ($letter in 'ERRANT3D'.ToCharArray()) {
        $rows = $glyphs[[string]$letter].Split('/')
        for ($row = 0; $row -lt 7; $row++) {
            for ($col = 0; $col -lt 5; $col++) {
                if ($rows[$row][$col] -eq '1') {
                    [void]$rects.Append("<rect x=`"$($x + $col * $unit)`" y=`"$($y + $row * $unit)`" width=`"$unit`" height=`"$unit`" fill=`"$color`"/>")
                }
            }
        }
        $x += 6 * $unit
    }
    return $rects.ToString()
}

function Write-Svg([string]$name, [int]$width, [int]$height, [string]$content) {
    $svg = "<svg xmlns=`"http://www.w3.org/2000/svg`" width=`"$width`" height=`"$height`" viewBox=`"0 0 $width $height`"><title>Errant3D</title>$content</svg>`n"
    [System.IO.File]::WriteAllText((Join-Path $images "$name.svg"), $svg, $utf8)
}

$icon = "<rect x=`"4`" y=`"4`" width=`"92`" height=`"92`" rx=`"18`" fill=`"$background`"/><path d=`"$monogram`" fill=`"$accent`"/>"
Write-Svg 'Errant3D' 100 100 $icon
foreach ($dark in @($false, $true)) {
    $suffix = if ($dark) { '_dark' } else { '' }
    $text = if ($dark) { '#F8FAFC' } else { $background }
    Write-Svg "Errant3D_about$suffix" 560 125 (
        "<g transform=`"translate(20 21) scale(0.8)`">$icon</g>" +
        (Wordmark 116 54 2 $text) +
        "<rect x=`"20`" y=`"123`" width=`"520`" height=`"2`" fill=`"$accent`"/>")
    Write-Svg "Errant3D_splash$suffix" 480 480 (
        "<g transform=`"translate(140 70) scale(2)`">$icon</g>" +
        (Wordmark 96 306 6 $text))
}

function Png-Bytes([int]$size, [bool]$gray = $false) {
    $bitmap = [System.Drawing.Bitmap]::new($size, $size)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $graphics.ScaleTransform($size / 100.0, $size / 100.0)
    $graphics.Clear([System.Drawing.Color]::Transparent)
    $backBrush = [System.Drawing.SolidBrush]::new([System.Drawing.ColorTranslator]::FromHtml($background))
    $ink = if ($gray) { '#CBD5E1' } else { $accent }
    $inkBrush = [System.Drawing.SolidBrush]::new([System.Drawing.ColorTranslator]::FromHtml($ink))
    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $path.AddArc(4, 4, 36, 36, 180, 90)
    $path.AddArc(60, 4, 36, 36, 270, 90)
    $path.AddArc(60, 60, 36, 36, 0, 90)
    $path.AddArc(4, 60, 36, 36, 90, 90)
    $path.CloseFigure()
    $graphics.FillPath($backBrush, $path)
    # Same two E/3 polygons as the SVG, with a channel between the letters.
    foreach ($coords in @(
        '20,24 46,24 46,34 30,34 30,45 43,45 43,55 30,55 30,66 46,66 46,76 20,76',
        '54,24 80,24 80,76 54,76 54,66 70,66 70,55 57,55 57,45 70,45 70,34 54,34'
    )) {
        [System.Drawing.PointF[]]$points = $coords.Split(' ') | ForEach-Object {
            $xy = $_.Split(',')
            [System.Drawing.PointF]::new([float]$xy[0], [float]$xy[1])
        }
        $graphics.FillPolygon($inkBrush, $points)
    }
    $stream = [System.IO.MemoryStream]::new()
    $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $stream.ToArray()
    $stream.Dispose()
    $path.Dispose()
    $inkBrush.Dispose()
    $backBrush.Dispose()
    $graphics.Dispose()
    $bitmap.Dispose()
    return ,$bytes
}

$pngs = @{}
foreach ($size in @(16, 32, 48, 64, 128, 192, 256, 512, 1024)) {
    $pngs[$size] = Png-Bytes $size
    if ($size -in @(32, 128, 192)) {
        [System.IO.File]::WriteAllBytes((Join-Path $images "Errant3D_${size}px.png"), $pngs[$size])
    }
}
[System.IO.File]::WriteAllBytes((Join-Path $images 'Errant3D.png'), $pngs[256])
[System.IO.File]::WriteAllBytes((Join-Path $images 'Errant3D_192px_grayscale.png'), (Png-Bytes 192 $true))

$stream = [System.IO.MemoryStream]::new()
$writer = [System.IO.BinaryWriter]::new($stream)
$sizes = @(16, 32, 48, 64, 128, 256)
$writer.Write([uint16]0)
$writer.Write([uint16]1)
$writer.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
foreach ($size in $sizes) {
    $dimension = if ($size -eq 256) { 0 } else { $size }
    $writer.Write([byte]$dimension)
    $writer.Write([byte]$dimension)
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]32)
    $writer.Write([uint32]$pngs[$size].Length)
    $writer.Write([uint32]$offset)
    $offset += $pngs[$size].Length
}
foreach ($size in $sizes) { $writer.Write([byte[]]$pngs[$size]) }
[System.IO.File]::WriteAllBytes((Join-Path $images 'Errant3D.ico'), $stream.ToArray())
$writer.Dispose()
$stream.Dispose()

function Big-Endian([int]$value) {
    $bytes = [System.BitConverter]::GetBytes($value)
    [Array]::Reverse($bytes)
    return ,$bytes
}
$stream = [System.IO.MemoryStream]::new()
$writer = [System.IO.BinaryWriter]::new($stream)
$types = [ordered]@{ icp4 = 16; icp5 = 32; icp6 = 64; ic07 = 128; ic08 = 256; ic09 = 512; ic10 = 1024 }
$total = 8
foreach ($size in $types.Values) { $total += 8 + $pngs[$size].Length }
$writer.Write([System.Text.Encoding]::ASCII.GetBytes('icns'))
$writer.Write([byte[]](Big-Endian $total))
foreach ($type in $types.Keys) {
    $png = $pngs[$types[$type]]
    $writer.Write([System.Text.Encoding]::ASCII.GetBytes($type))
    $writer.Write([byte[]](Big-Endian (8 + $png.Length)))
    $writer.Write([byte[]]$png)
}
[System.IO.File]::WriteAllBytes((Join-Path $images 'Errant3D.icns'), $stream.ToArray())
$writer.Dispose()
$stream.Dispose()
Write-Host 'Generated Errant3D SVG, PNG, ICO and ICNS assets.'
