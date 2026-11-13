$ErrorActionPreference = 'Stop'
$src = @'
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class WinEnum {
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr lp);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    public delegate bool EnumProc(IntPtr h, IntPtr lp);
    public static List<string> List(string className) {
        var res = new List<string>();
        EnumWindows((h, lp) => {
            StringBuilder sb = new StringBuilder(512);
            GetClassNameW(h, sb, sb.Capacity);
            if (className == null || sb.ToString().IndexOf(className, StringComparison.OrdinalIgnoreCase) >= 0) {
                uint pid; GetWindowThreadProcessId(h, out pid);
                StringBuilder t = new StringBuilder(1024);
                GetWindowTextW(h, t, t.Capacity);
                res.Add("hwnd=0x" + h.ToInt64().ToString("X") + " pid=" + pid + " vis=" + IsWindowVisible(h) + " class=" + sb + " title=" + t);
            }
            return true;
        }, IntPtr.Zero);
        return res;
    }
}
'@
Add-Type -TypeDefinition $src
Write-Output '--- QuickView windows (class contains QuickView) ---'
[WinEnum]::List('QuickView') | ForEach-Object { Write-Output $_ }
Write-Output '--- processes named QuickView ---'
Get-Process QuickView -ErrorAction SilentlyContinue | ForEach-Object { Write-Output ("pid=" + $_.Id + " start=" + $_.StartTime + " path=" + $_.Path) }
