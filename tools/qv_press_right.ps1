param(
    [int]$Count = 5,
    [int]$EveryMs = 1500,
    [switch]$Activate
)
$src = @"
using System;
using System.Runtime.InteropServices;

public static class Kbd {
    [StructLayout(LayoutKind.Sequential)]
    struct KbdInput {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtra;
    }

    [StructLayout(LayoutKind.Explicit, Size = 32)]
    struct InputUnion {
        [FieldOffset(0)] public KbdInput ki;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct Input {
        public uint type;
        public InputUnion u;
    }

    [DllImport("user32.dll", SetLastError = true)]
    static extern uint SendInput(uint nInputs, Input[] pInputs, int cbSize);

    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindowAsync(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();

    public static void Tap(ushort vk, ushort scan, bool extended) {
        uint ext = extended ? 0x0010u : 0u;
        Input[] arr = new Input[2];
        arr[0].type = 1;
        arr[0].u.ki.wVk = vk;
        arr[0].u.ki.wScan = scan;
        arr[0].u.ki.dwFlags = ext;
        arr[1].type = 1;
        arr[1].u.ki.wVk = vk;
        arr[1].u.ki.wScan = scan;
        arr[1].u.ki.dwFlags = ext | 0x0002u;
        SendInput((uint)arr.Length, arr, Marshal.SizeOf(typeof(Input)));
    }
}
"@
Add-Type -TypeDefinition $src -Language CSharp

$p = Get-Process QuickView -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if ($null -eq $p) { Write-Output "NO_WINDOW"; exit 1 }
$h = $p.MainWindowHandle
if ($Activate) {
    [Kbd]::ShowWindowAsync($h, 9) | Out-Null
    [Kbd]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 300
    Write-Output ("FG=0x{0} TARGET=0x{1}" -f [Kbd]::GetForegroundWindow().ToInt64().ToString("X"), $h.ToInt64().ToString("X"))
}
for ($i = 0; $i -lt $Count; $i++) {
    [Kbd]::Tap(0x27, 0x4D, $true)
    Write-Output ("press {0} at {1}" -f ($i + 1), (Get-Date -Format 'HH:mm:ss.fff'))
    Start-Sleep -Milliseconds $EveryMs
}
