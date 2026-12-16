$ErrorActionPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

# 1. 结束 QuickView 与 Explorer（都持有缩略图缓存句柄）
Get-Process QuickView -ErrorAction SilentlyContinue | Stop-Process -Force
$explorerWasRunning = Get-Process -Name explorer -ErrorAction SilentlyContinue
if ($explorerWasRunning) {
    Write-Host "Stopping Explorer..."
    taskkill /f /im explorer.exe | Out-Null
    Start-Sleep -Seconds 2
}

# 2. Explorer 缩略图/图标缓存
$cacheDir = Join-Path $env:LOCALAPPDATA "Microsoft\Windows\Explorer"
$patterns = @("thumbcache_*.db", "iconcache_*.db", "thumbcache_idx.db",
              "thumbcache_exif.db", "thumbcache_wide.db", "thumbcache_custom_stream.db")
$removed = 0
foreach ($pat in $patterns) {
    Get-ChildItem -Path $cacheDir -Filter $pat -ErrorAction SilentlyContinue | ForEach-Object {
        Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue
        if ($?) { $removed++; Write-Host ("Removed " + $_.Name) }
    }
}
Write-Host ("Explorer caches removed: " + $removed)

# 3. QuickView 自身缩略图磁盘缓存（v4 含旧胶囊合成图，必须清）
$qvCache = Join-Path $env:LOCALAPPDATA "QuickView\ThumbCache"
if (Test-Path $qvCache) {
    Get-ChildItem -Path $qvCache -Directory -ErrorAction SilentlyContinue | ForEach-Object {
        $n = (Get-ChildItem $_.FullName -Recurse -File -ErrorAction SilentlyContinue).Count
        Remove-Item $_.FullName -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host ("Removed QuickView " + $_.Name + " (" + $n + " files)")
    }
}

# 4. 重启 Explorer
Write-Host "Restarting Explorer..."
Start-Process explorer.exe
Start-Sleep -Seconds 3

# 5. 用测试目录重新打开 QuickView
Start-Process "E:\xm\看图软件\out\build\Release-LTO\QuickView.exe" -ArgumentList "E:\xm\看图软件\test_glassbar\07.svg"
Start-Sleep -Seconds 8

Write-Host "=== cache cleared, explorer + quickview restarted ==="
