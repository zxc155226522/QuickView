param(
    [int]$Presses = 5,
    [int]$IntervalMs = 2500,
    [string]$Log = 'E:\qv_shell_notify.log',
    [string]$OpenFile = ''
)

$ErrorActionPreference = 'Stop'
if (Test-Path $Log) { Remove-Item $Log -Force }

Add-Type -AssemblyName System.Windows.Forms

$src = @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

public struct SCNE2 { public IntPtr pidl; public int fRecursive; }

public class NotifyProbe : Form {
    [DllImport("shell32.dll")] static extern uint SHChangeNotifyRegister(IntPtr hWnd, int fSources, int fEvents, int wMsg, int cEntries, ref SCNE2 pEntries);
    [DllImport("shell32.dll")] static extern bool SHChangeNotifyUnregister(uint hHandle);
    [DllImport("shell32.dll")] static extern int SHGetPathFromIDListW(IntPtr pidl, StringBuilder pszPath);
    [DllImport("shell32.dll", EntryPoint="SHChangeNotifyDeregister")] static extern void Dereg(uint h);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("shell32.dll")] static extern void SHChangeNotify(int eventId, uint flags, IntPtr a, IntPtr b);
    public static void Broadcast(int id) { SHChangeNotify(id, 0x1000, IntPtr.Zero, IntPtr.Zero); }

    static StreamWriter w;
    static string t0;
    uint hAll = 0;

    public static void Open(string path) {
        w = new StreamWriter(path, false); w.AutoFlush = true;
        t0 = DateTime.Now.ToString("HH:mm:ss");
    }
    public static void Stamp(string s) {
        if (w == null) return;
        TimeSpan dt = DateTime.Now - DateTime.Parse(t0);
        w.WriteLine("+" + ((int)dt.TotalMilliseconds).ToString("D6") + "ms  " + s);
    }

    static string EventName(int id) {
        switch (id) {
            case 0x00000001: return "MEDIAINSERTED";
            case 0x00000002: return "MEDIAREMOVED";
            case 0x00000004: return "UPDATEDIR";
            case 0x00000008: return "UPDATEDRIVE";
            case 0x00000010: return "RENAMEFOLDER";
            case 0x00000020: return "RENAMEFILE";
            case 0x00000040: return "ALLOCATEDSPACE";
            case 0x00000080: return "FREEDSPACE";
            case 0x00000100: return "ITEMSNEW";
            case 0x00000200: return "ITEMSREMOVED";
            case 0x00000400: return "FLUSH";
            case 0x00001000: return "NETSHARE";
            case 0x00002000: return "NETUNSHARE";
            case 0x00004000: return "DISKCREATE";
            case 0x00008000: return "DISKREMOVED";
            case 0x00010000: return "FOLDERCREATE";
            case 0x00020000: return "FOLDERREMOVED";
            case 0x00040000: return "ATTRIBUTESCHANGED";
            case 0x00080000: return "RUNDISKCHK";
            case 0x00100000: return "RENAMEDIR";
            case 0x00200000: return "RENAMEITEM";
            case 0x00400000: return "NONRENAMEDIR";
            case 0x00800000: return "NETUSE";
            case 0x01000000: return "UPDATEITEM";
            case 0x08000000: return "ASSOCCHANGED";
            default: return "EVENT_" + id.ToString("X");
        }
    }

    public NotifyProbe() {
        this.Text = "QvNotifyProbe";
        this.ShowInTaskbar = false;
        this.StartPosition = FormStartPosition.Manual;
        this.Location = new System.Drawing.Point(-4000, -4000);
        this.Size = new System.Drawing.Size(50, 50);
    }

    protected override void OnHandleCreated(EventArgs e) {
        base.OnHandleCreated(e);
        SCNE2 ent = new SCNE2(); ent.pidl = IntPtr.Zero; ent.fRecursive = 1;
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
            Stamp("### SHCNE_" + EventName(id) + (path.Length > 0 ? "  path=" + path : ""));
        }
        else if (m.Msg == 0x001A) {
            string s = "";
            if (m.LParam != IntPtr.Zero) s = Marshal.PtrToStringUni(m.LParam);
            Stamp("WM_SETTINGCHANGE wParam=0x" + ((long)m.WParam).ToString("X") + " '" + s + "'");
        }
        else if (m.Msg == 0x007E) Stamp("WM_DISPLAYCHANGE");
        else if (m.Msg == 0x031A) Stamp("WM_THEMECHANGED");
        else if (m.Msg == 0x02A1) Stamp("WM_SETTINGCHANGE-ish 0x2A1");
        base.WndProc(ref m);
    }

    public void Close2() { if (hAll != 0) SHChangeNotifyUnregister(hAll); }
}
'@

Add-Type -TypeDefinition $src -Language CSharp -ReferencedAssemblies @('System.Windows.Forms', 'System.Drawing')

[NotifyProbe]::Open($Log)
[NotifyProbe]::Stamp("probe start pid=" + (Get-Process -Id $PID).Id)

$form = New-Object NotifyProbe
[void]$form.Handle

if ($OpenFile -ne '') {
    $exe = Join-Path $PSScriptRoot 'out\build\Release-LTO\QuickView.exe'
    if (-not (Test-Path $exe)) { Write-Output "ERROR: exe missing $exe"; exit 1 }
    $env:QV_NAV_DEBUG = '1'
    $p = Start-Process $exe -ArgumentList ( '"' + $OpenFile + '"' ) -PassThru
    [NotifyProbe]::Stamp("launched viewer pid=" + $p.Id + " file=" + $OpenFile)
    Start-Sleep -Seconds 6
}

$qv = Get-Process QuickView -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $qv) { Write-Output 'ERROR: no QuickView window found'; [NotifyProbe]::Stamp('ERROR no QuickView window'); exit 1 }
$hwnd = [IntPtr]$qv.MainWindowHandle
[NotifyProbe]::Stamp("target pid=" + $qv.Id + " hwnd=0x" + ('{0:X}' -f [long]$hwnd) + " title=" + $qv.MainWindowTitle)

$desktop = [Environment]::GetFolderPath('Desktop')
function DeskHash() {
    $items = Get-ChildItem -LiteralPath $desktop -Force -ErrorAction SilentlyContinue | Sort-Object Name
    ($items | ForEach-Object { $_.Name + '|' + $_.Length + '|' + $_.LastWriteTime.Ticks }) -join ';'
}
$desk0 = DeskHash
[NotifyProbe]::Stamp("desktop dir = $desktop")
[NotifyProbe]::Stamp("assoc .jpg UserChoice = " + (Get-ItemProperty -Path 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.jpg\UserChoice' -ErrorAction SilentlyContinue).ProgId)

$VK_RIGHT = 0x27
$Script:tick = 0
$Script:pressIdx = 0
$ticksPerPress = [Math]::Max(5, [int]($IntervalMs / 400))
$tailTicks = 8
$Script:deskPrev = DeskHash

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 400
$timer.Add_Tick({
        $Script:tick = $Script:tick + 1
        if ($Script:tick -eq 3) { [NotifyProbe]::Stamp("--- warmup 1.2s, start pressing every ${ticksPerPress} ticks ---") }
        if ($Script:tick -lt 3) { return }
        if ($Script:pressIdx -lt $Presses) {
            if ((($Script:tick - 3) % $ticksPerPress) -eq 0) {
                $Script:pressIdx = $Script:pressIdx + 1
                [NotifyProbe]::Stamp("=== press VK_RIGHT #" + $Script:pressIdx + " ===")
                [NotifyProbe]::PostMessage($hwnd, 0x0100, [IntPtr]$VK_RIGHT, [IntPtr]1) | Out-Null
                [NotifyProbe]::PostMessage($hwnd, 0x0101, [IntPtr]$VK_RIGHT, [IntPtr]0xC0000001) | Out-Null
                $h2 = DeskHash
                if ($h2 -ne $Script:deskPrev) { [NotifyProbe]::Stamp('DESKTOP FILE LIST CHANGED'); $Script:deskPrev = $h2 }
            }
            return
        }
        if ($Script:tick -ge (3 + $Presses * $ticksPerPress + $tailTicks)) {
            [NotifyProbe]::Stamp('=== finished ===')
            [System.Windows.Forms.Application]::Exit()
        }
    })
$timer.Start()
[System.Windows.Forms.Application]::Run($form)
$timer.Stop()
[NotifyProbe]::Stamp('--- self-test: broadcast SHCNE_ASSOCCHANGED (expect probe to log it) ---')
[NotifyProbe]::Broadcast(0x08000000)
Start-Sleep -Milliseconds 1500
[NotifyProbe]::Stamp('--- self-test end ---')
try { $form.Close2() } catch {}
[NotifyProbe]::Stamp("probe stop")
[NotifyProbe]::Stamp("interval: each press window = $([int]($IntervalMs/400)) ticks of 400ms; log cadence 400ms")
Write-Output ("done -> " + $Log)
