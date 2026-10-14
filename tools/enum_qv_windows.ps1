$src = @"
using System;
using System.Text;
using System.Runtime.InteropServices;
using System.Collections.Generic;

public static class EnumWin {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] static extern int GetWindowThreadProcessId(IntPtr h, out int pid);
    [DllImport("user32.dll")] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern IntPtr GetWindowLong(IntPtr h, int idx);

    public static List<string> Find(int targetPid) {
        var outp = new List<string>();
        EnumWindows((h, l) => {
            int pid; GetWindowThreadProcessId(h, out pid);
            if (targetPid == 0 || pid == targetPid) {
                var t = new StringBuilder(512); GetWindowText(h, t, 512);
                var c = new StringBuilder(256); GetClassName(h, c, 256);
                bool vis = IsWindowVisible(h);
                long style = (long)GetWindowLong(h, -16);
                if (vis || t.Length > 0) {
                    outp.Add(string.Format("hwnd=0x{0:X} pid={1} vis={2} class={3} style=0x{4:X} title={5}",
                        ((long)h).ToString("X"), pid, vis, c, style, t));
                }
            }
            return true;
        }, IntPtr.Zero);
        return outp;
    }
}
"@
Add-Type -TypeDefinition $src -Language CSharp

Get-Process -Name "QuickView" -ErrorAction SilentlyContinue | ForEach-Object {
    Write-Output ("PID {0} MainWindow=0x{1} Threads={2} Start={3}" -f $_.Id, $_.MainWindowHandle.ToInt64().ToString("X"), $_.Threads.Count, $_.StartTime)
    [EnumWin]::Find($_.Id) | ForEach-Object { Write-Output ("   " + $_) }
}
Write-Output "--- all visible top-level windows ---"
[EnumWin]::Find(0) | ForEach-Object { Write-Output $_ }
