param([string]$Base)
# Cold-path probe: copy samples to a fresh folder (so the shell thumbnail cache
# has no entry for them), then ask the shell for 16 / 32 / 256 px in that order,
# timing each call and saving the returned bitmap for visual inspection.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$src = @(
    (Join-Path $Base 'QuickView_favicon_large.png'),
    (Join-Path $Base '_samples\jtn_thumb_probe.cdr'),
    (Join-Path $Base '_samples\TIFFTEST.tif')
)
$outDir = Join-Path $Base ('_probe_fresh_' + (Get-Random -Maximum 9999))
if (Test-Path $outDir) { Remove-Item $outDir -Recurse -Force }
New-Item -ItemType Directory -Path $outDir | Out-Null
foreach ($s in $src) { Copy-Item $s $outDir }
Write-Output ("outdir=" + $outDir)

$sig = @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

[ComImport, Guid("bcc18b79-ba16-442f-80c4-8a59c30c463b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IShellItemImageFactory {
    [PreserveSig] int GetImage(SIZE size, uint flags, out IntPtr phbm);
}

[StructLayout(LayoutKind.Sequential)]
public struct SIZE { public int cx; public int cy; public SIZE(int a, int b){cx=a;cy=b;} }

public static class Shell {
    [DllImport("shell32.dll", CharSet=CharSet.Unicode)]
    static extern int SHCreateItemFromParsingName(string path, IntPtr pbc, ref Guid riid, out IntPtr ppv);

    public static Bitmap Get(string path, int size, uint flags, out int hr) {
        Guid iid = typeof(IShellItemImageFactory).GUID;
        IntPtr punk;
        hr = SHCreateItemFromParsingName(path, IntPtr.Zero, ref iid, out punk);
        if (hr != 0) return null;
        IShellItemImageFactory f = (IShellItemImageFactory)Marshal.GetObjectForIUnknown(punk);
        Marshal.Release(punk);
        IntPtr hbmp;
        hr = f.GetImage(new SIZE(size, size), flags, out hbmp);
        if (hr != 0 || hbmp == IntPtr.Zero) return null;
        Image img = Image.FromHbitmap(hbmp);
        Bitmap bmp = new Bitmap(img.Width, img.Height, PixelFormat.Format32bppArgb);
        using (Graphics g = Graphics.FromImage(bmp)) { g.DrawImage(img, 0, 0); }
        img.Dispose();
        DeleteObject(hbmp);
        return bmp;
    }
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr o);
}
'@
Add-Type -TypeDefinition $sig -Language CSharp -ReferencedAssemblies 'System.dll','System.Drawing.dll'

function Hex($v) { ('{0:X8}' -f ([int64]$v -band [int64]4294967295)) }
function Stat($bmp) {
    $colors = New-Object 'System.Collections.Generic.HashSet[int]'
    $lumSum = 0.0; $n = 0
    $stepX = [Math]::Max(1, [int]($bmp.Width / 24)); $stepY = [Math]::Max(1, [int]($bmp.Height / 24))
    for ($y = 0; $y -lt $bmp.Height; $y += $stepY) {
        for ($x = 0; $x -lt $bmp.Width; $x += $stepX) {
            $c = $bmp.GetPixel($x, $y)
            [void]$colors.Add(((($c.R -shl 10) -bor ($c.G -shl 5) -bor $c.B) -band 0x7FF))
            $lumSum += (0.299*$c.R + 0.587*$c.G + 0.114*$c.B); $n++
        }
    }
    [pscustomobject]@{ Colors = $colors.Count; Lum = [Math]::Round($lumSum/[Math]::Max(1,$n),1) }
}

foreach ($s in $src) {
    $p = Join-Path $outDir (Split-Path $s -Leaf)
    $leaf = Split-Path $p -Leaf
    foreach ($sz in 16, 32, 256) {
        $sw = [Diagnostics.Stopwatch]::StartNew()
        $hr = 0; $bmp = $null
        try { $bmp = [Shell]::Get($p, $sz, 0x8, [ref]$hr) } catch { $hr = -1 }
        $sw.Stop()
        $ms = [Math]::Round($sw.Elapsed.TotalMilliseconds, 0)
        if ($bmp) {
            $st = Stat $bmp
            $up = New-Object System.Drawing.Bitmap 96, 96
            $g = [System.Drawing.Graphics]::FromImage($up)
            $g.InterpolationMode = 'NearestNeighbor'; $g.PixelOffsetMode = 'None'
            $g.DrawImage($bmp, 0, 0, 96, 96); $g.Dispose()
            $save = Join-Path $outDir (([IO.Path]::GetFileNameWithoutExtension($leaf)) + "_" + $sz + "px.png")
            $up.Save($save, [System.Drawing.Imaging.ImageFormat]::Png)
            $up.Dispose()
            Write-Output ("{0,-22} cx={1,3} {2,7}ms OK  ret={3}x{4} colors={5} lum={6} -> {7}" -f $leaf, $sz, $ms, $bmp.Width, $bmp.Height, $st.Colors, $st.Lum, (Split-Path $save -Leaf))
            $bmp.Dispose()
        } else {
            Write-Output ("{0,-22} cx={1,3} {2,7}ms FAIL hr=0x{3}" -f $leaf, $sz, $ms, (Hex $hr))
        }
    }
}
