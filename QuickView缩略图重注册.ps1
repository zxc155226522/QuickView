# QuickView-Z thumbnails re-registration (single-click deploy)
# Mirrors QuickView/ThumbnailExts.h: every browsable image format (SUPPORTED_EXTENSIONS
# minus VFS archive containers .zip/.cbz/.cbr/.rar = 70) gets an .ext-level
# IThumbnailProvider ShellEx handler, so badges show regardless of default app.
# Body is ASCII-only to avoid PowerShell UTF-8/BOM encoding issues.

$ErrorActionPreference = 'SilentlyContinue'

$clsid     = "{4F8C2A6E-3B5D-4E7F-9A1C-2D3E4F5A6B7C}"
$thumbIID  = "{E357FCCD-A995-4576-B01F-234630154E96}"
$iconClsid = "{DAA561A2-0EEA-478F-9C2E-DBC41B59056B}"
$iconIID   = "{00021401-0000-0000-C000-000000000046}"   # IconHandler (IExtractIconW)
$dllPath   = Join-Path $PSScriptRoot "out\build\Release-LTO\QuickView-ZThumbnailProvider.dll"

# 70 browsable image extensions (SupportedExtensions.h minus archive segments)
$exts = @(
    # Standard raster (11)
    ".jpg",".jpeg",".jpe",".jfif",".png",".bmp",".dib",".gif",".tif",".tiff",".ico",
    # Web / Modern (16)
    ".webp",".avif",".avifs",".heic",".heif",".svg",".svgz",".jxl",".apng",".cdr",".cmx",".pdf",".ai",".plt",".dxf",".dwg",
    # Pro / Legacy (21)
    ".exr",".hdr",".pic",".psd",".psb",".tga",".icb",".vda",".vst",".pcx",".qoi",".wbmp",".pam",".pbm",".pgm",".ppm",".pnm",".wdp",".hdp",".jxr",".hif",
    # Camera RAW (22)
    ".arw",".cr2",".cr3",".crw",".dng",".nef",".orf",".raf",".rw2",".srw",".x3f",".mrw",".mos",".kdc",".dcr",".sr2",".pef",".erf",".3fr",".mef",".nrw",".raw"
)

Write-Host "=== QuickView-Z thumbnail re-registration ==="
Write-Host ("Extension count = " + $exts.Count + " (expect 70)")

# --- Sanity: DLL present? ---
if (-not (Test-Path $dllPath)) {
    Write-Host ("WARNING: DLL not found at: " + $dllPath)
    Write-Host "Registration will still write the keys; rebuild to drop the DLL there."
} else {
    Write-Host ("DLL found: " + $dllPath)
}

# --- CLSID InprocServer32 (HKCU, no admin needed) ---
$hkcuCls = ("HKCU:\Software\Classes\CLSID\" + $clsid)
New-Item -Path $hkcuCls -Force | Out-Null
New-Item -Path ($hkcuCls + "\InprocServer32") -Force | Out-Null
Set-ItemProperty -Path ($hkcuCls + "\InprocServer32") -Name "(default)" -Value $dllPath
Set-ItemProperty -Path ($hkcuCls + "\InprocServer32") -Name "ThreadingModel" -Value "Apartment"
# [Must] The DLL deliberately does NOT implement IInitializeWithStream (avoids
# copying large files to %TEMP%); without this flag Explorer initializes it via
# the process-isolation stream path and thumbnails silently never appear.
# Mirrors SettingsOverlay::RegisterAssociations.
Set-ItemProperty -Path $hkcuCls -Name "DisableProcessIsolation" -Type DWord -Value 1
Write-Host ("CLSID InprocServer32 -> " + $dllPath)

# --- ProgIDs (QuickView.Image / QuickView.Vector) carry ShellEx too ---
foreach ($p in @("QuickView.Image", "QuickView.Vector")) {
    $pk = ("HKCU:\Software\Classes\" + $p + "\ShellEx\" + $thumbIID)
    New-Item -Path $pk -Force | Out-Null
    Set-ItemProperty -Path $pk -Name "(default)" -Value $clsid
    Write-Host ("ProgID " + $p + " ShellEx -> " + $clsid)
}

# --- .ext-level ShellEx for all 70 formats (highest priority, beats UserChoice) ---
$ok = 0
foreach ($ext in $exts) {
    $ek = ("HKCU:\Software\Classes\" + $ext + "\ShellEx\" + $thumbIID)
    New-Item -Path $ek -Force | Out-Null
    Set-ItemProperty -Path $ek -Name "(default)" -Value $clsid
    $ok++
}
Write-Host ("Registered .ext ShellEx for " + $ok + " extensions")

# --- Icon handler (file-type overlay icon, IExtractIconW): same pipeline ---
$hkcuIcon = ("HKCU:\Software\Classes\CLSID\" + $iconClsid)
New-Item -Path $hkcuIcon -Force | Out-Null
New-Item -Path ($hkcuIcon + "\InprocServer32") -Force | Out-Null
Set-ItemProperty -Path ($hkcuIcon + "\InprocServer32") -Name "(default)" -Value $dllPath
Set-ItemProperty -Path ($hkcuIcon + "\InprocServer32") -Name "ThreadingModel" -Value "Apartment"
Write-Host ("Icon CLSID InprocServer32 -> " + $dllPath)

foreach ($p in @("QuickView.Image", "QuickView.Vector")) {
    $pk = ("HKCU:\Software\Classes\" + $p + "\ShellEx\" + $iconIID)
    New-Item -Path $pk -Force | Out-Null
    Set-ItemProperty -Path $pk -Name "(default)" -Value $iconClsid
}
$okI = 0
foreach ($ext in $exts) {
    $ek = ("HKCU:\Software\Classes\" + $ext + "\ShellEx\" + $iconIID)
    New-Item -Path $ek -Force | Out-Null
    Set-ItemProperty -Path $ek -Name "(default)" -Value $iconClsid
    $okI++
}
Write-Host ("Registered IconHandler .ext ShellEx for " + $okI + " extensions")

# --- Clear thumbnail cache + reliably restart Explorer ---
Add-Type -Namespace QvShell -Name Win32 -MemberDefinition @"
[System.Runtime.InteropServices.DllImport("user32.dll", CharSet = System.Runtime.InteropServices.CharSet.Auto)]
public static extern System.IntPtr FindWindow(string lpClassName, string lpWindowName);
[System.Runtime.InteropServices.DllImport("user32.dll")]
public static extern bool PostMessage(System.IntPtr hWnd, uint Msg, System.IntPtr wParam, System.IntPtr lParam);
"@ -ErrorAction SilentlyContinue

$wasRunning = Get-Process -Name explorer -ErrorAction SilentlyContinue
if ($wasRunning) {
    Write-Host "Stopping Explorer gracefully..."
    $tray = [QvShell.Win32]::FindWindow("Shell_TrayWnd", $null)
    if ($tray -ne [IntPtr]::Zero) {
        [void][QvShell.Win32]::PostMessage($tray, 0x05B4, [IntPtr]::Zero, [IntPtr]::Zero)
    }
    $deadline = (Get-Date).AddSeconds(3)
    while ((Get-Process -Name explorer -ErrorAction SilentlyContinue) -and ((Get-Date) -lt $deadline)) {
        Start-Sleep -Milliseconds 200
    }
    if (Get-Process -Name explorer -ErrorAction SilentlyContinue) {
        Write-Host "Explorer did not exit gracefully; forcing termination..."
        Stop-Process -Name explorer -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 800
    }
}
$cacheDir = Join-Path $env:LOCALAPPDATA "Microsoft\Windows\Explorer"
$removed = 0
Get-ChildItem -Path $cacheDir -Filter "thumbcache_*.db" -ErrorAction SilentlyContinue | ForEach-Object {
    Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue
    $removed++
}
Write-Host ("Cleared " + $removed + " thumbnail cache db files")
if ($wasRunning) {
    $explorerExe = Join-Path $env:WINDIR "explorer.exe"
    $shellReady = $false
    for ($attempt = 1; $attempt -le 2; $attempt++) {
        if ([QvShell.Win32]::FindWindow("Shell_TrayWnd", $null) -ne [IntPtr]::Zero) {
            $shellReady = $true
            break
        }
        Write-Host ("Starting Explorer (attempt " + $attempt + ")...")
        Start-Process -FilePath $explorerExe
        $waitEnd = (Get-Date).AddSeconds(5)
        while ((Get-Date) -lt $waitEnd) {
            if ([QvShell.Win32]::FindWindow("Shell_TrayWnd", $null) -ne [IntPtr]::Zero) {
                $shellReady = $true
                break
            }
            Start-Sleep -Milliseconds 250
        }
        if ($shellReady) { break }
    }
    if ($shellReady) {
        Write-Host "Explorer taskbar verified ready."
    } else {
        Write-Host "WARNING: Explorer taskbar did not appear in time. Press Ctrl+Shift+Esc -> Run new task -> explorer.exe"
    }
}

Write-Host "=== Done. Explorer will now show QuickView-Z badges for all formats. ==="
