param(
    [string]$Clsid = '{4F8C2A6E-3B5D-4E7F-9A1C-2D3E4F5A6B7C}'
)
# Diagnostic: instantiate a registered thumbnail-provider CLSID in-process and drive
# IInitializeWithFile -> IThumbnailProvider::GetThumbnail, to tell "DLL never loads"
# apart from "handler ran and returned an error".
$ErrorActionPreference = 'Stop'

$sig = @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;

[ComImport, Guid("b7d14566-0509-4cce-a71f-0a554233bd9b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface QvInitializeWithFile {
    [PreserveSig] int Initialize([MarshalAs(UnmanagedType.LPWStr)] string pszFilePath, uint grfMode);
}

[ComImport, Guid("b824b4ac-22ac-4879-a871-743c4482e393"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface QvInitializeWithStream {
    [PreserveSig] int Initialize(IStream pstream, uint grfMode);
}

[ComImport, Guid("e357fccd-a995-4576-b01f-234630154e96"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface QvThumbnailProvider {
    [PreserveSig] int GetThumbnail(uint cx, out IntPtr phbmp, out uint pdwType);
}

public static class QvProbe {
    [DllImport("ole32.dll")]
    static extern int CoCreateInstance(ref Guid rclsid, IntPtr pUnkOuter, uint dwClsContext, ref Guid riid, out IntPtr ppv);

    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr o);

    static string Hex(int v) { return "0x" + ((long)(uint)v).ToString("X8"); }

    public static string Run(string clsid, string[] files) {
        var sb = new System.Text.StringBuilder();
        Guid iidUnknown = new Guid("00000000-0000-0000-C000-000000000046");
        Guid g = new Guid(clsid);
        IntPtr punk;
        int hr = CoCreateInstance(ref g, IntPtr.Zero, 1, ref iidUnknown, out punk);
        sb.AppendLine("CoCreateInstance(INPROC_SERVER) -> " + Hex(hr) + " ptr=" + punk);
        if (hr != 0 || punk == IntPtr.Zero) return sb.ToString();

        QvInitializeWithFile iwf = null;
        QvInitializeWithStream iws = null;
        QvThumbnailProvider itp = null;
        try { iwf = (QvInitializeWithFile)Marshal.GetTypedObjectForIUnknown(punk, typeof(QvInitializeWithFile)); }
        catch (Exception e) { sb.AppendLine("cast IInitializeWithFile -> " + e.GetType().Name + " " + Hex(e.HResult)); }
        try { iws = (QvInitializeWithStream)Marshal.GetTypedObjectForIUnknown(punk, typeof(QvInitializeWithStream)); }
        catch (Exception e) { sb.AppendLine("cast IInitializeWithStream -> " + e.GetType().Name + " " + Hex(e.HResult)); }
        try { itp = (QvThumbnailProvider)Marshal.GetTypedObjectForIUnknown(punk, typeof(QvThumbnailProvider)); }
        catch (Exception e) { sb.AppendLine("cast IThumbnailProvider -> " + e.GetType().Name + " " + Hex(e.HResult)); }
        sb.AppendLine("got: WithFile=" + (iwf != null) + " WithStream=" + (iws != null) + " ThumbnailProvider=" + (itp != null));

        foreach (string f in files) {
            sb.AppendLine("--- " + Path.GetFileName(f) + " exists=" + File.Exists(f));
            if (iwf != null) {
                try { sb.AppendLine("    Initialize(file) -> " + Hex(iwf.Initialize(f, 0))); }
                catch (Exception e) { sb.AppendLine("    Initialize(file) threw " + e.GetType().Name); }
            }
            if (itp != null) {
                foreach (uint sz in new uint[] { 32, 96, 256 }) {
                    IntPtr hb; uint t;
                    try {
                        int h = itp.GetThumbnail(sz, out hb, out t);
                        sb.AppendLine("    GetThumbnail(" + sz + ") -> " + Hex(h) + " hbm=" + hb + " type=" + t);
                        if (hb != IntPtr.Zero) DeleteObject(hb);
                    } catch (Exception e) { sb.AppendLine("    GetThumbnail(" + sz + ") threw " + e.GetType().Name); }
                }
            }
        }
        return sb.ToString();
    }
}
'@
Add-Type -TypeDefinition $sig -Language CSharp

$targets = @(
    (Join-Path $PSScriptRoot '_samples\TIFFTEST.tif'),
    (Join-Path $PSScriptRoot 'QuickView_favicon_large.png')
)
[QvProbe]::Run($Clsid, $targets)
