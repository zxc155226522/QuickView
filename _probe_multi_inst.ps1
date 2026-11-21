# 多实例验证探针:列出 QuickView 顶层窗口(pid + rect),验证级联偏移
$ErrorActionPreference = 'Stop'
$src = @'
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class WinEnum {
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr lp);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    public delegate bool EnumProc(IntPtr h, IntPtr lp);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    public static List<string> List() {
        var res = new List<string>();
        EnumWindows((h, lp) => {
            uint pid; GetWindowThreadProcessId(h, out pid);
            if (!IsWindowVisible(h) || IsIconic(h)) return true;
            RECT r; GetWindowRect(h, out r);
            int w = r.R - r.L, ht = r.B - r.T;
            if (w <= 0 || ht <= 0) return true;
            StringBuilder cls = new StringBuilder(256);
            GetClassNameW(h, cls, cls.Capacity);
            StringBuilder t = new StringBuilder(512);
            GetWindowTextW(h, t, t.Capacity);
            string title = t.ToString();
            if (title.Length == 0) return true;
            res.Add(string.Format("pid={0} rect=({1},{2}) {3}x{4} class={5} title={6}",
                pid, r.L, r.T, w, ht, cls, title));
            return true;
        }, IntPtr.Zero);
        return res;
    }
}
'@
Add-Type -TypeDefinition $src
$qvPids = @{}
Get-Process QuickView -ErrorAction SilentlyContinue | ForEach-Object { $qvPids[[uint32]$_.Id] = $_.Path }
Write-Output ("QuickView processes: " + $qvPids.Count)
$qvPids.GetEnumerator() | ForEach-Object { Write-Output ("  pid=" + $_.Key + " path=" + $_.Value) }
Write-Output '--- QuickView visible top-level windows ---'
[WinEnum]::List() | ForEach-Object {
    if ($_ -match 'pid=(\d+)') {
        $p = [uint32]$Matches[1]
        if ($qvPids.ContainsKey($p)) { Write-Output $_ }
    }
}
