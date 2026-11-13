param([switch]$Restore, [string]$Backup = "$PSScriptRoot\_qv_iconhandler_backup.json")
# Toggle QuickView's IconHandler (IExtractIconW) registrations.
#   default  : back up every .ext / ProgID ShellEx\{00021401-...} value that points
#              at the QuickView icon CLSID, then delete those keys so Explorer
#              falls back to the static DefaultIcon / thumbnail path.
#   -Restore : write them back from the JSON backup.
$ErrorActionPreference = 'Stop'
$iconClsid = '{DAA561A2-0EEA-478F-9C2E-DBC41B59056B}'
$iconCat   = '{00021401-0000-0000-C000-000000000046}'
$root      = 'HKCU:\Software\Classes'

$sig = @'
using System;
using System.Runtime.InteropServices;
public static class Notify {
    [DllImport("shell32.dll")] public static extern void SHChangeNotify(int eventId, uint flags, IntPtr a, IntPtr b);
    public static void AssocChanged() { SHChangeNotify(0x08000000, 0x1000, IntPtr.Zero, IntPtr.Zero); }
}
'@
Add-Type -TypeDefinition $sig

function WinPath($psKey) { ($psKey -replace '^HKCU:', 'HKCU') }

if ($Restore) {
    if (-not (Test-Path $Backup)) { throw ("no backup at " + $Backup) }
    $list = Get-Content $Backup -Raw | ConvertFrom-Json
    $n = 0
    foreach ($e in $list) {
        & reg.exe add (WinPath $e.Key) /ve /d $e.Value /f | Out-Null
        if ($LASTEXITCODE -eq 0) { $n++ } else { Write-Output ("FAILED " + $e.Key) }
    }
    [Notify]::AssocChanged()
    Write-Output ("restored " + $n + " / " + $list.Count + " keys")
    exit 0
}

# ---- collect every key whose ShellEx\{iconCat} default value is our icon CLSID
$want = ($iconClsid -replace '[{}]', '').ToUpper()
$hits = @()
Get-ChildItem $root -ErrorAction SilentlyContinue | ForEach-Object {
    $k = Join-Path $_.PSPath ('ShellEx\' + $iconCat)
    if (Test-Path $k) {
        $v = (Get-ItemProperty $k -ErrorAction SilentlyContinue).'(default)'
        if ($v -and (($v -replace '[{}]', '').ToUpper() -eq $want)) {
            $hits += [pscustomobject]@{
                Key   = 'HKCU\Software\Classes\' + $_.PSChildName + '\ShellEx\' + $iconCat
                Value = $v
            }
        }
    }
}
$hits | ConvertTo-Json | Set-Content -Path $Backup -Encoding UTF8
Write-Output ("backed up " + $hits.Count + " keys -> " + $Backup)

$n = 0
foreach ($e in $hits) {
    & reg.exe delete $e.Key /f | Out-Null
    if ($LASTEXITCODE -eq 0) { $n++ } else { Write-Output ("FAILED " + $e.Key) }
}
Write-Output ("deleted " + $n + " IconHandler keys")

$left = @()
Get-ChildItem $root -ErrorAction SilentlyContinue | ForEach-Object {
    if (Test-Path (Join-Path $_.PSPath ('ShellEx\' + $iconCat))) { $left += $_.PSChildName }
}
$suffix = ''
if ($left.Count) { $suffix = ' -> ' + ($left -join ' ') }
Write-Output ("remaining " + $iconCat + " registrations = " + $left.Count + $suffix)
[Notify]::AssocChanged()
Write-Output 'SHChangeNotify(ASSOCCHANGED) sent'
