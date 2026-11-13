Add-Type -AssemblyName System.Windows.Forms,System.Drawing
$b = New-Object System.Drawing.Bitmap ([System.Windows.Forms.SystemInformation]::VirtualScreen.Width), ([System.Windows.Forms.SystemInformation]::VirtualScreen.Height)
$g = [System.Drawing.Graphics]::FromImage($b)
$g.CopyFromScreen([System.Windows.Forms.SystemInformation]::VirtualScreen.Location, [System.Drawing.Point]::Empty, $b.Size)
$g.Dispose()
$b.Save("$env:USERPROFILE\Desktop\_qv_desktop_shot.png", [System.Drawing.Imaging.ImageFormat]::Png)
$b.Dispose()
Write-Output ("saved " + $b.Size)
Get-Process explorer -ErrorAction SilentlyContinue | Select-Object Id,MainWindowTitle,MainWindowHandle | Format-Table -AutoSize | Out-String -Width 160
