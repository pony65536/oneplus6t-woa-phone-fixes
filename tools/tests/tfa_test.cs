using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class TfaTest {
    [StructLayout(LayoutKind.Sequential)]
    public struct St { public uint Ready, InitFailed, Powered, VolCode, Muted, Reg00, Reg10, Reg51; }
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr sec, uint d, uint f, IntPtr t);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, IntPtr inb, uint inlen, out St outb, uint outlen, out uint ret, IntPtr ov);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, ref uint inb, uint inlen, out St outb, uint outlen, out uint ret, IntPtr ov);
    static SafeFileHandle Open() { return CreateFileW("\\\\.\\Tfa9894", 0xC0000000u, 3u, IntPtr.Zero, 3u, 0x80u, IntPtr.Zero); }
    static string Fmt(St st, bool ok, int err) {
        return string.Format("ok={0} err={1} Ready={2} InitFailed={3} Powered={4} VolCode=0x{5:X2} Muted={6} r00=0x{7:X4} r10=0x{8:X4} r51=0x{9:X4}", ok, err, st.Ready, st.InitFailed, st.Powered, st.VolCode, st.Muted, st.Reg00, st.Reg10, st.Reg51);
    }
    public static string Get() {
        var h = Open();
        if (h == null || h.IsInvalid) return "open failed err=" + Marshal.GetLastWin32Error();
        St st; uint ret;
        bool ok = DeviceIoControl(h, 0x0022E008u, IntPtr.Zero, 0, out st, (uint)Marshal.SizeOf(typeof(St)), out ret, IntPtr.Zero);
        return Fmt(st, ok, ok ? 0 : Marshal.GetLastWin32Error());
    }
    public static string SetVol(uint code) {
        var h = Open();
        if (h == null || h.IsInvalid) return "open failed err=" + Marshal.GetLastWin32Error();
        St st; uint ret; uint c = code;
        bool ok = DeviceIoControl(h, 0x0022E000u, ref c, 4, out st, (uint)Marshal.SizeOf(typeof(St)), out ret, IntPtr.Zero);
        return Fmt(st, ok, ok ? 0 : Marshal.GetLastWin32Error());
    }
    [DllImport("kernel32.dll", EntryPoint="DeviceIoControl", SetLastError=true)]
    static extern bool DeviceIoControlBuf(SafeFileHandle h, uint code, IntPtr inb, uint inlen, byte[] outb, uint outlen, out uint ret, IntPtr ov);
    public static string GetPins() {
        var h = Open();
        if (h == null || h.IsInvalid) return "open failed err=" + Marshal.GetLastWin32Error();
        byte[] buf = new byte[40]; uint ret;
        bool ok = DeviceIoControlBuf(h, 0x0022E00Cu, IntPtr.Zero, 0, buf, 40, out ret, IntPtr.Zero);
        if (!ok) return "GET_PINS failed err=" + Marshal.GetLastWin32Error();
        var sb = new System.Text.StringBuilder("pins:");
        for (int i = 0; i < 5; i++)
            sb.Append(string.Format(" gpio{0}=ctl:0x{1:X4}/io:{2}", 57 + i, BitConverter.ToUInt32(buf, i * 4), BitConverter.ToUInt32(buf, 20 + i * 4)));
        return sb.ToString();
    }
    public static string SetMute(uint m) {
        var h = Open();
        if (h == null || h.IsInvalid) return "open failed err=" + Marshal.GetLastWin32Error();
        St st; uint ret; uint c = m;
        bool ok = DeviceIoControl(h, 0x0022E004u, ref c, 4, out st, (uint)Marshal.SizeOf(typeof(St)), out ret, IntPtr.Zero);
        return Fmt(st, ok, ok ? 0 : Marshal.GetLastWin32Error());
    }
}