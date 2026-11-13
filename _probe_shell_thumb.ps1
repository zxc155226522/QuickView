param([string]$Base)
# Probe: what does the Windows shell return for very small thumbnail requests?
# Calls IShellItemImageFactory::GetImage (the path third-party apps use) for each
# file x size, and reports bitmap dims + colour diversity (real photo = many
# colours, icon/placeholder = few).
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Drawing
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
    static extern int SHCreateItemFromParsingName([MarshalAs(UnmanagedType.LPWStr)] string pszPath, IntPtr pbc, ref Guid riid, out IntPtr ppv);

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

function Stat($bmp) {
    $colors = New-Object 'System.Collections.Generic.HashSet[int]'
    $lumSum = 0.0; $n = 0; $alphaSum = 0
    $stepX = [Math]::Max(1, [int]($bmp.Width / 24)); $stepY = [Math]::Max(1, [int]($bmp.Height / 24))
    for ($y = 0; $y -lt $bmp.Height; $y += $stepY) {
        for ($x = 0; $x -lt $bmp.Width; $x += $stepX) {
            $c = $bmp.GetPixel($x, $y)
            [void]$colors.Add(((($c.R -shl 10) -bor ($c.G -shl 5) -bor $c.B) -band 0x7FF))
            $lumSum += (0.299*$c.R + 0.587*$c.G + 0.114*$c.B); $n++
            $alphaSum += $c.A
        }
    }
    [pscustomobject]@{
        W = $bmp.Width; H = $bmp.Height
        Colors = $colors.Count
        MeanLum = [Math]::Round($lumSum / [Math]::Max(1,$n), 1)
        MeanA = [Math]::Round($alphaSum / [Math]::Max(1,$n), 1)
    }
}

function Hex($v) { ('{0:X8}' -f ([int64]$v -band [int64]4294967295)) }

$files = [ordered]@{
    'png (QV handler) ' = Join-Path $Base 'QuickView_favicon_large.png'
    'cdr (QV handler) ' = Join-Path $Base '_samples\jtn_thumb_probe.cdr'
    'tif (QV handler) ' = Join-Path $Base '_samples\TIFFTEST.tif'
    'ico (control)    ' = Join-Path $Base 'QuickView.ico'
}
$sizes = 16, 32, 48, 256
$flags = [ordered]@{ 'RESIZETOFIT' = 0x0; 'MEMORYONLY' = 0x2; 'ICONONLY' = 0x4; 'THUMBNAILONLY' = 0x8 }

foreach ($fk in $files.Keys) {
    $p = $files[$fk]
    Write-Output ("=== " + $fk + " " + (Split-Path $p -Leaf) + "  exists=" + (Test-Path $p) + " ===")
    foreach ($sz in $sizes) {
        foreach ($fn in $flags.Keys) {
            $hr = 0; $bmp = $null
            try { $bmp = [Shell]::Get($p, $sz, $flags[$fn], [ref]$hr) } catch { $hr = -1 }
            if ($bmp) {
                $s = Stat $bmp
                Write-Output ("  size=" + ("" + $sz).PadLeft(3) + " " + $fn.PadRight(13) + " OK  " + $s.W + "x" + $s.H + " colors=" + ("" + $s.Colors).PadLeft(4) + " lum=" + ("" + $s.MeanLum).PadLeft(5) + " alpha=" + $s.MeanA)
                $bmp.Dispose()
            } else {
                Write-Output ("  size=" + ("" + $sz).PadLeft(3) + " " + $fn.PadRight(13) + " FAIL hr=0x" + (Hex $hr))
            }
        }
    }
}
