param([string]$Pids = '')
$ErrorActionPreference = 'Stop'
$src = @'
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class WinEnum2 {
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr lp);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern int GetWindowLongW(IntPtr h, int idx);
    public delegate bool EnumProc(IntPtr h, IntPtr lp);
    public static List<string> All() {
        var res = new List<string>();
        EnumWindows((h, lp) => {
            uint pid; GetWindowThreadProcessId(h, out pid);
            StringBuilder sb = new StringBuilder(256);
            GetClassNameW(h, sb, sb.Capacity);
            StringBuilder t = new StringBuilder(1024);
            GetWindowTextW(h, t, t.Capacity);
            res.Add(pid + "|0x" + h.ToInt64().ToString("X") + "|vis=" + IsWindowVisible(h) + "|style=" + GetWindowLongW(h, -16).ToString("X") + "|ex=" + GetWindowLongW(h, -20).ToString("X") + "|" + sb + "|" + t);
            return true;
        }, IntPtr.Zero);
        return res;
    }
}
'@
Add-Type -TypeDefinition $src
$wanted = @()
if ($Pids -ne '') { $wanted = $Pids.Split(',') | ForEach-Object { [long]$_ } }
[WinEnum2]::All() | ForEach-Object {
    $parts = $_.Split('|')
    if ($wanted.Count -eq 0 -or $wanted -contains [long]$parts[0]) { Write-Output $_ }
}
