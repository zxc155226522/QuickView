param(
    [int]$Presses = 6,
    [int]$IntervalMs = 2500,
    [string]$Log = 'E:\qv_shell_notify.log',
    [string]$OpenFile = '',
    [string]$Exe = ''
)

$ErrorActionPreference = 'Stop'
if (Test-Path $Log) { Remove-Item $Log -Force }

Add-Type -AssemblyName System.Windows.Forms

$src = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

public struct SCNE3 { public IntPtr pidl; public int fRecursive; }

public class Probe3 : Form {
    [DllImport("shell32.dll")] static extern uint SHChangeNotifyRegister(IntPtr hWnd, int fSources, int fEvents, int wMsg, int cEntries, ref SCNE3 pEntries);
    [DllImport("shell32.dll")] static extern bool SHChangeNotifyUnregister(uint hHandle);
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)] static extern int SHGetPathFromIDListW(IntPtr pidl, StringBuilder pszPath);
    [DllImport("shell32.dll")] static extern void SHChangeNotify(int eventId, uint flags, IntPtr a, IntPtr b);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr lp);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern int GetWindowLongW(IntPtr h, int idx);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    public struct RECT { public int left, top, right, bottom; }
    public static string RectOf(IntPtr h) { RECT r; if (!GetWindowRect(h, out r)) return "<no rect>"; return r.left + "," + r.top + " " + (r.right - r.left) + "x" + (r.bottom - r.top); }
    public delegate bool EnumProc(IntPtr h, IntPtr lp);

    static StreamWriter w;
    static DateTime startAt;
    uint hAll = 0;
    public static string LastHwnd = "";

    public static void Open(string path) {
        w = new StreamWriter(path, false); w.AutoFlush = true; startAt = DateTime.Now;
    }
    public static void Stamp(string s) {
        if (w == null) return;
        w.WriteLine("+" + ((int)(DateTime.Now - startAt).TotalMilliseconds).ToString("D7") + "ms  " + s);
    }
    public static void Broadcast(int id) { SHChangeNotify(id, 0x1000, IntPtr.Zero, IntPtr.Zero); }

    public static void FindViewer() {
        List<string> hits = new List<string>();
        EnumWindows(delegate(IntPtr h, IntPtr lp) {
            uint pid; GetWindowThreadProcessId(h, out pid);
            string cls = ""; StringBuilder sb = new StringBuilder(256);
            GetClassNameW(h, sb, sb.Capacity); cls = sb.ToString();
            StringBuilder t = new StringBuilder(1024); GetWindowTextW(h, t, t.Capacity);
            bool vis = IsWindowVisible(h);
            if (vis && cls.IndexOf("QuickView", StringComparison.OrdinalIgnoreCase) >= 0)
                hits.Add("0x" + h.ToInt64().ToString("X") + " pid=" + pid + " class=" + cls + " title=" + t);
            return true;
        }, IntPtr.Zero);
        LastHwnd = hits.Count > 0 ? hits[0] : "<none>";
        foreach (string s in hits) Stamp("  viewer window: " + s);
    }

    static string EventName(int id) {
        switch (id) {
            case 0x00000004: return "UPDATEDIR";
            case 0x00000008: return "UPDATEDRIVE";
            case 0x00000020: return "RENAMEFILE";
            case 0x00000100: return "ITEMSNEW";
            case 0x00000200: return "ITEMSREMOVED";
            case 0x00000400: return "FLUSH";
            case 0x00008000: return "DISKREMOVED";
            case 0x00010000: return "FOLDERCREATE";
            case 0x00040000: return "ATTRIBUTESCHANGED";
            case 0x00100000: return "RENAMEDIR";
            case 0x00200000: return "RENAMEITEM";
            case 0x01000000: return "UPDATEITEM";
            case 0x08000000: return "ASSOCCHANGED";
            default: return "EVENT_0x" + id.ToString("X");
        }
    }

    protected override void OnHandleCreated(EventArgs e) {
        base.OnHandleCreated(e);
        SCNE3 ent = new SCNE3(); ent.pidl = IntPtr.Zero; ent.fRecursive = 1;
        hAll = SHChangeNotifyRegister(this.Handle, 0x0003, -1, 0x8001, 1, ref ent);
        Stamp("probe registered handle=0x" + hAll.ToString("X") + " hwnd=0x" + this.Handle.ToInt64().ToString("X"));
    }

    protected override void WndProc(ref Message m) {
        if (m.Msg == 0x8001) {
            int id = (int)m.WParam;
            string path = "";
            if (m.LParam != IntPtr.Zero) {
                StringBuilder sb = new StringBuilder(1024);
                if (SHGetPathFromIDListW(m.LParam, sb) != 0) path = sb.ToString();
            }
            Stamp("### SHCNE_" + EventName(id) + (path.Length > 0 ? "  path=" + path : "") + "  (wParam=0x" + id.ToString("X") + ")");
        }
        else if (m.Msg == 0x001A) {
            string s = m.LParam != IntPtr.Zero ? Marshal.PtrToStringUni(m.LParam) : "";
            Stamp("WM_SETTINGCHANGE wParam=0x" + ((long)m.WParam).ToString("X") + " '" + s + "'");
        }
        else if (m.Msg == 0x007E) Stamp("WM_DISPLAYCHANGE");
        else if (m.Msg == 0x031A) Stamp("WM_THEMECHANGED");
        base.WndProc(ref m);
    }

    public void Close2() { if (hAll != 0) SHChangeNotifyUnregister(hAll); }
}
'@

Add-Type -TypeDefinition $src -Language CSharp -ReferencedAssemblies @('System.Windows.Forms', 'System.Drawing')

[Probe3]::Open($Log)
[Probe3]::Stamp("probe start pid=" + (Get-Process -Id $PID).Id)

$form = New-Object Probe3
$form.ShowInTaskbar = $false
[void]$form.Handle
[Probe3]::Stamp("step: form handle created")

$hwndStr = ''
if ($OpenFile -ne '') {
    if ($Exe -eq '') { $Exe = Join-Path $PSScriptRoot 'out\build\Release-LTO\QuickView.exe' }
    $env:QV_NAV_DEBUG = '1'
    $p = Start-Process $exe -ArgumentList ('"' + $OpenFile + '"') -PassThru
    [Probe3]::Stamp("step: launched viewer pid=" + $p.Id)
    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
        for ($i = 0; $i -lt 25; $i++) { [System.Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
        [Probe3]::FindViewer()
        if ([Probe3]::LastHwnd -ne '<none>') { $hwndStr = ([Probe3]::LastHwnd.Split(' '))[0]; break }
    }
} else {
    [Probe3]::FindViewer()
    if ([Probe3]::LastHwnd -ne '<none>') { $hwndStr = ([Probe3]::LastHwnd.Split(' '))[0] }
}
if ($hwndStr -eq '') { [Probe3]::Stamp('ERROR: viewer window not found'); $form.Close2(); exit 1 }
$hwnd = [IntPtr][Convert]::ToUInt64($hwndStr.Replace('0x', ''), 16)
[Probe3]::Stamp("step: target hwnd=" + $hwndStr)

function UC($ext) { (Get-ItemProperty -Path ('HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\FileExts\' + $ext + '\UserChoice') -ErrorAction SilentlyContinue).ProgId }
$desktop = [Environment]::GetFolderPath('Desktop')
[Probe3]::Stamp("pre: desktop=$desktop UC.png=" + (UC '.png') + " UC.jpg=" + (UC '.jpg') + " UC.bmp=" + (UC '.bmp'))

$VK_RIGHT = 0x27
for ($n = 1; $n -le $Presses; $n++) {
    $rectBefore = [Probe3]::RectOf($hwnd)
    $ucBefore = UC '.png'
    [Probe3]::PostMessage($hwnd, 0x0100, [IntPtr]$VK_RIGHT, [IntPtr]1) | Out-Null
    [Probe3]::PostMessage($hwnd, 0x0101, [IntPtr]$VK_RIGHT, [IntPtr]0xC0000001) | Out-Null
    [Probe3]::Stamp("=== press VK_RIGHT #$n (rect before = $rectBefore, UC.png before = $ucBefore) ===")
    $ticks = [Math]::Max(1, [int]($IntervalMs / 20))
    for ($i = 0; $i -lt $ticks; $i++) { [System.Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
    [Probe3]::Stamp("    after #${n}: rect = " + [Probe3]::RectOf($hwnd) + "  UC.png = " + (UC '.png'))
}
[Probe3]::Stamp("post: UC.png=" + (UC '.png') + " UC.jpg=" + (UC '.jpg') + " UC.bmp=" + (UC '.bmp'))
[Probe3]::Stamp('--- self-test: broadcast SHCNE_ASSOCCHANGED, probe must log it next ---')
[Probe3]::Broadcast(0x08000000)
for ($i = 0; $i -lt 100; $i++) { [System.Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
[Probe3]::Stamp('--- self-test end ---')
$form.Close2()
[Probe3]::Stamp('probe stop')
Write-Output ("done -> " + $Log)
