param([string]$Base)
$p = Join-Path $Base 'QuickView_favicon_large.png'
Write-Output ("psbits=" + [Environment]::Is64BitProcess)
$sig = @'
using System;
using System.Runtime.InteropServices;
public static class Q {
    [DllImport("shell32.dll", CharSet=CharSet.Unicode)]
    public static extern int SHCreateItemFromParsingName(string path, IntPtr pbc, ref Guid riid, out IntPtr ppv);
    [DllImport("ole32.dll")]
    public static extern int CoCreateInstance(ref Guid rclsid, IntPtr outer, uint ctx, ref Guid riid, out IntPtr pv);
}
'@
Add-Type -TypeDefinition $sig
foreach ($g in '{43826d1e-e718-42ee-bc55-a1e261c37bfe}','{bcc18b79-ba16-431f-b046-ec3215ab45bb}') {
  $iid = [Guid]$g
  $punk = [IntPtr]::Zero
  $hr = [Q]::SHCreateItemFromParsingName($p, [IntPtr]::Zero, [ref]$iid, [ref]$punk)
  Write-Output ("IShellItem-ish " + $g + " -> hr=0x" + ('{0:X8}' -f ([int64]$hr -band 4294967295)) + " ptr=" + $punk)
}
# direct CoCreateInstance of the QuickView thumbnail provider CLSID
$clsid = [Guid]'{4F8C2A6E-3B5D-4E7F-9A1C-2D3E4F5A6B7C}'
$iidThumb = [Guid]'{e357fccd-a995-4576-b01f-234630154e96}'
$pv = [IntPtr]::Zero
$hr = [Q]::CoCreateInstance([ref]$clsid, [IntPtr]::Zero, 1, [ref]$iidThumb, [ref]$pv)
Write-Output ("CoCreateInstance QV provider -> hr=0x" + ('{0:X8}' -f ([int64]$hr -band 4294967295)) + " ptr=" + $pv)
$iidIUnknown = [Guid]'00000000-0000-0000-c000-000000000046'
$iu = [IntPtr]::Zero
$hr2 = [Q]::SHCreateItemFromParsingName('x',[IntPtr]::Zero,[ref]$iidIUnknown,[ref]$iu)
Write-Output ("iid for IThumbnailProvider used above; check SDK: vtable-based")
