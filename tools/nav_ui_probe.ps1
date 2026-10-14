param(
    [string]$OutFile = "E:\qv_nav_probe.log",
    [int]$Seconds = 60,
    [int]$IntervalMs = 10,
    [switch]$Drive,
    [int]$DriveEveryMs = 1500,
    [int]$DriveCount = 20
)

$ErrorActionPreference = "Stop"

$src = @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class WinProbe {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr h, StringBuilder s, int max);

    [DllImport("user32.dll")]
    public static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr w, IntPtr l,
        uint flags, uint timeoutMs, out IntPtr result);

    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr OpenThread(uint access, bool inherit, uint tid);

    [DllImport("kernel32.dll")]
    public static extern bool GetThreadTimes(IntPtr h, out long cTime, out long eTime,
        out long kTime, out long uTime);

    [DllImport("kernel32.dll")]
    public static extern bool CloseHandle(IntPtr h);

    [DllImport("advapi32.dll", SetLastError=true)]
    public static extern bool OpenProcessToken(IntPtr p, uint access, out IntPtr tok);

    [DllImport("advapi32.dll", SetLastError=true)]
    public static extern bool GetTokenInformation(IntPtr tok, int cls, IntPtr buf, int len, out int needed);

    [DllImport("kernel32.dll")]
    public static extern IntPtr GetCurrentProcess();

    public static string Title(IntPtr h) {
        var sb = new StringBuilder(4096);
        GetWindowText(h, sb, sb.Capacity);
        return sb.ToString();
    }

    // returns latency in ms; -1 means the window did not reply within timeout
    public static double Ping(IntPtr h, uint timeoutMs) {
        IntPtr res;
        var sw = System.Diagnostics.Stopwatch.StartNew();
        SendMessageTimeout(h, 0x0000, IntPtr.Zero, IntPtr.Zero, 0x0002, timeoutMs, out res);
        return sw.Elapsed.TotalMilliseconds;
    }

    public static void KeyDownUp(IntPtr h, uint vk) {
        PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)0x00000001);
        PostMessage(h, 0x0101, (IntPtr)vk, (IntPtr)0xC0000001);
    }

    public static long[] ThreadTimes(uint tid) {
        IntPtr tok = OpenThread(0x0410, false, tid);
        if (tok == IntPtr.Zero) return null;
        long c, e, k, u;
        bool ok = GetThreadTimes(tok, out c, out e, out k, out u);
        CloseHandle(tok);
        if (!ok) return null;
        return new long[] { k, u };
    }

    // integrity level RID of a process (0x1000=Medium, 0x3000=High)
    public static int Integrity(IntPtr hProcess) {
        IntPtr tok;
        if (!OpenProcessToken(hProcess, 0x0008, out tok)) return -1;
        int needed;
        if (!GetTokenInformation(tok, 25, IntPtr.Zero, 0, out needed)) {
            int err = Marshal.GetLastWin32Error();
            if (err != 122) { CloseHandle(tok); return -1; }
        }
        IntPtr buf = Marshal.AllocHGlobal(needed);
        int rid = -1;
        try {
            int n2;
            if (GetTokenInformation(tok, 25, buf, needed, out n2)) {
                // TOKEN_MANDATORY_LABEL : SID *Label; SID last sub authority is the RID
                IntPtr sid = Marshal.ReadIntPtr(buf);
                int cnt = Marshal.ReadByte(sid, 1);
                if (cnt > 0) {
                    IntPtr baseAddr = Marshal.ReadIntPtr(sid, 8);
                    rid = Marshal.ReadInt32(baseAddr, 4 * (cnt - 1));
                }
            }
        } finally {
            Marshal.FreeHGlobal(buf);
            CloseHandle(tok);
        }
        return rid;
    }
}
"@

Add-Type -TypeDefinition $src -Language CSharp

$proc = Get-Process -Name "QuickView" -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 }
if (-not $proc) {
    Write-Output "NO_WINDOW: no QuickView process with a main window"
    exit 2
}
$proc = $proc[0]
$hwnd = $proc.MainWindowHandle
Write-Output ("PID={0} HWND=0x{1} TITLE={2}" -f $proc.Id, $hwnd.ToInt64().ToString("X"), [WinProbe]::Title($hwnd))

$log = New-Object System.Collections.Generic.List[string]
$log.Add("# probe start $(Get-Date -Format 'HH:mm:ss.fff') pid=$($proc.Id) hwnd=$hwnd integrity=$integrity interval=$IntervalMs")

$prevTitle = [WinProbe]::Title($hwnd)
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$prevTimes = @{}
$threadSnap = $proc.Threads
foreach ($t in $threadSnap) {
    $tt = [WinProbe]::ThreadTimes([uint32]$t.Id)
    if ($tt) { $prevTimes[$t.Id] = $tt }
}
$prevTickCount = $proc.Threads.Count
$keyVk = 0x27  # VK_RIGHT
$nextDriveAt = 0
$lastLatency = $null

while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    $loopStart = [System.Diagnostics.Stopwatch]::GetTimestamp()

    # optional: drive paging ourselves
    if ($Drive -and $sw.Elapsed.TotalMilliseconds -ge $nextDriveAt) {
        $nextDriveAt = $sw.Elapsed.TotalMilliseconds + $DriveEveryMs
        if ($DriveCount -gt 0) {
            $DriveCount--
            [WinProbe]::KeyDownUp($hwnd, $keyVk)
            $log.Add(("{0}|KEY+{1}ms|VK_RIGHT sent" -f (Get-Date -Format 'HH:mm:ss.fff'), [int]$sw.Elapsed.TotalMilliseconds))
            if ($DriveCount -le 0) { $Drive = $false }
        } else { $Drive = $false }
    }

    $title = [WinProbe]::Title($hwnd)
    if ($title -ne $prevTitle) {
        $log.Add(("{0}|T|{1} -> {2}" -f (Get-Date -Format 'HH:mm:ss.fff'), $prevTitle, $title))
        $prevTitle = $title
    }

    $lat = [WinProbe]::Ping($hwnd, 3000)
    if ($lat -gt 30 -or $lat -lt 0) {
        $log.Add(("{0}|UI|latency={1}ms" -f (Get-Date -Format 'HH:mm:ss.fff'), [math]::Round($lat, 1)))
    }

    $hot = @()
    $totalDelta = 0.0
    foreach ($t in $proc.Threads) {
        $tt = [WinProbe]::ThreadTimes([uint32]$t.Id)
        if (-not $tt) { continue }
        $p = $prevTimes[$t.Id]
        if ($p) {
            $d = (($tt[0] - $p[0]) + ($tt[1] - $p[1])) / 10000.0  # 100ns -> ms
            if ($d -gt 5) { $hot += ("{0}:{1}ms" -f $t.Id, [math]::Round($d, 0)) }
            $totalDelta += $d
        }
        $prevTimes[$t.Id] = $tt
    }
    if ($hot.Count -gt 0) {
        $log.Add(("{0}|CPU|total={1}ms|{2}" -f (Get-Date -Format 'HH:mm:ss.fff'), [math]::Round($totalDelta, 0), ($hot -join ",")))
    }

    $elapsedMs = ([System.Diagnostics.Stopwatch]::GetTimestamp() - $loopStart) / 10000.0
    $sleep = $IntervalMs - $elapsedMs
    if ($sleep -gt 0) { Start-Sleep -Milliseconds ([int]$sleep) }
}

$final = [WinProbe]::Title($hwnd)
$log.Add("# probe end $(Get-Date -Format 'HH:mm:ss.fff') final title=$final")
[System.IO.File]::WriteAllLines($OutFile, $log, [System.Text.UTF8Encoding]::new($false))
Write-Output ("WROTE {0} lines={1}" -f $OutFile, $log.Count)
