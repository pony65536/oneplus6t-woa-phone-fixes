using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;

// VolBridge v4: mirror the Windows speaker-endpoint volume into the tfa9894.sys driver
// (IOCTL_TFA9894_SET_VOLUME / SET_MUTE / GET_STATUS on \\.\Tfa9894).
//  - dB via IAudioEndpointVolume::GetMasterVolumeLevel (Windows curve is non-linear in scalar)
//  - speaker endpoint discovered dynamically via registry (name 扬声器 / Speaker, not Handset)
//  - playback coupling (CLKS -> unmute/mute) lives in the kernel driver now
public static class VolBridge
{
    const string LOG = @"C:\WOA\tfadiag\volbridge.log";
    const string RENDER_ROOT = @"SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render";
    const string NAME_KEY = "{a45c254e-df1c-4efd-8020-67d146a850e0},2";

    const uint IOCTL_SET_VOLUME = 0x0022E000;
    const uint IOCTL_SET_MUTE   = 0x0022E004;
    const uint IOCTL_GET_STATUS = 0x0022E008;

    [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumeratorCom { }
    [Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMMDeviceEnumerator {
        [PreserveSig] int EnumAudioEndpoints(int dataFlow, int stateMask, out IntPtr devices);
        [PreserveSig] int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice ppEndpoint);
        [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string pwstrId, out IMMDevice ppDevice);
        [PreserveSig] int RegisterEndpointNotificationCallback(IntPtr pClient);
        [PreserveSig] int UnregisterEndpointNotificationCallback(IntPtr pClient);
    }
    [Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMMDevice {
        [PreserveSig] int Activate(ref Guid iid, uint dwClsCtx, IntPtr pActivationParams, [MarshalAs(UnmanagedType.IUnknown)] out object ppInterface);
        [PreserveSig] int OpenPropertyStore(uint stgmAccess, out IntPtr ppProperties);
        [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string ppstrId);
        [PreserveSig] int GetState(out uint pdwState);
    }
    [Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioEndpointVolume {
        [PreserveSig] int RegisterControlChangeNotify(IntPtr pNotify);
        [PreserveSig] int UnregisterControlChangeNotify(IntPtr pNotify);
        [PreserveSig] int GetChannelCount(out uint pnChannelCount);
        [PreserveSig] int SetMasterVolumeLevel(float fLevelDB, ref Guid pguidEventContext);
        [PreserveSig] int SetMasterVolumeLevelScalar(float fLevel, ref Guid pguidEventContext);
        [PreserveSig] int GetMasterVolumeLevel(out float pfLevelDB);
        [PreserveSig] int GetMasterVolumeLevelScalar(out float pfLevel);
        [PreserveSig] int SetChannelVolumeLevel(uint nChannel, float fLevelDB, ref Guid pguidEventContext);
        [PreserveSig] int SetChannelVolumeLevelScalar(uint nChannel, float fLevel, ref Guid pguidEventContext);
        [PreserveSig] int GetChannelVolumeLevel(uint nChannel, out float pfLevelDB);
        [PreserveSig] int GetChannelVolumeLevelScalar(uint nChannel, out float pfLevel);
        [PreserveSig] int SetMute([MarshalAs(UnmanagedType.Bool)] bool bMute, ref Guid pguidEventContext);
        [PreserveSig] int GetMute([MarshalAs(UnmanagedType.Bool)] out bool pbMute);
    }

    [StructLayout(LayoutKind.Sequential)]
    struct TfaStatus {
        public uint Ready, InitFailed, Powered, VolCode, Muted, Reg00, Reg10, Reg51;
    }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr sec, uint disp, uint flags, IntPtr tmpl);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, ref uint inb, uint inlen, out TfaStatus outb, uint outlen, out uint ret, IntPtr ov);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, IntPtr inb, uint inlen, out TfaStatus outb, uint outlen, out uint ret, IntPtr ov);

    static void Log(string s) { try { File.AppendAllText(LOG, DateTime.Now.ToString("HH:mm:ss.fff ") + s + "\r\n"); } catch { } }

    static SafeFileHandle OpenTfa() {
        SafeFileHandle h = CreateFileW("\\\\.\\Tfa9894", 0xC0000000u, 3u, IntPtr.Zero, 3u, 0x80u, IntPtr.Zero);
        return (h == null || h.IsInvalid) ? null : h;
    }

    static bool GetStatus(SafeFileHandle h, out TfaStatus st) {
        uint ret;
        return DeviceIoControl(h, IOCTL_GET_STATUS, IntPtr.Zero, 0, out st, (uint)Marshal.SizeOf(typeof(TfaStatus)), out ret, IntPtr.Zero);
    }

    // returns false when the driver reports NOT_READY or the call fails
    static bool SetVolume(SafeFileHandle h, int code, out TfaStatus st, out int err) {
        uint c = (uint)(code & 0xFF); uint ret;
        bool ok = DeviceIoControl(h, IOCTL_SET_VOLUME, ref c, 4, out st, (uint)Marshal.SizeOf(typeof(TfaStatus)), out ret, IntPtr.Zero);
        err = ok ? 0 : Marshal.GetLastWin32Error();
        return ok;
    }

    static bool IsSpeakerName(string n) {
        if (n == null) return false;
        string s = n.ToLowerInvariant();
        if (s.Contains("handset")) return false;
        if (n.Contains("扬声器")) return true;
        if (s.Contains("speaker")) return true;
        return false;
    }

    static string FindSpeakerEndpointId() {
        try {
            using (RegistryKey root = Registry.LocalMachine.OpenSubKey(RENDER_ROOT)) {
                if (root == null) return null;
                foreach (string sub in root.GetSubKeyNames()) {
                    try {
                        using (RegistryKey pk = root.OpenSubKey(sub + "\\Properties")) {
                            if (pk == null) continue;
                            string nm = pk.GetValue(NAME_KEY) as string;
                            if (IsSpeakerName(nm)) return "{0.0.0.00000000}." + sub;
                        }
                    } catch { }
                }
                return null;
            }
        } catch { return null; }
    }

    static bool OpenVolume(IMMDeviceEnumerator en, string id, out IAudioEndpointVolume vol) {
        vol = null;
        try {
            IMMDevice d;
            if (en.GetDevice(id, out d) != 0) return false;
            Guid iid = typeof(IAudioEndpointVolume).GUID; object o;
            if (d.Activate(ref iid, 23, IntPtr.Zero, out o) != 0) return false;
            vol = (IAudioEndpointVolume)o;
            return vol != null;
        } catch { return false; }
    }

    static int CodeFromDb(bool mute, float db) {
        if (mute) return 0xFF;
        if (db <= -127.4f) return 254;
        int c = (int)Math.Round(-db / 0.5);
        if (c < 0) c = 0; if (c > 254) c = 254;
        return c;
    }

    public static void Run() {
        Log("start v4 (tfa9894.sys driver)");
        SafeFileHandle h = null;
        while (h == null) { h = OpenTfa(); if (h == null) Thread.Sleep(500); }
        IMMDeviceEnumerator en = null;
        for (int i = 0; i < 60 && en == null; i++) {
            try { en = (IMMDeviceEnumerator)(new MMDeviceEnumeratorCom()); } catch { Thread.Sleep(500); }
        }
        if (en == null) { Log("enumerator failed"); return; }

        string curId = null;
        IAudioEndpointVolume curVol = null;
        int lastCode = -2;
        int iter = 0;
        bool ready = false;
        while (true) {
            try {
                if (!ready || (iter % 10) == 0) {
                    TfaStatus st;
                    bool ok = GetStatus(h, out st);
                    if (!ok) {
                        /* handle may be stale (driver reinstalled / device restarted): reopen */
                        try { h.Dispose(); } catch { }
                        h = OpenTfa();
                        if (h == null) { Thread.Sleep(300); iter++; continue; }
                        ok = GetStatus(h, out st);
                    }
                    bool nowReady = ok && st.Ready != 0 && st.InitFailed == 0;
                    if (nowReady != ready)
                        Log(string.Format("driver state: ready={0} (ok={1} initFailed={2} powered={3} vol=0x{4:X2} r00=0x{5:X4} r10=0x{6:X4} r51=0x{7:X4})",
                            nowReady, ok, ok ? st.InitFailed : 0, ok ? st.Powered : 0, ok ? st.VolCode : 0, ok ? st.Reg00 : 0, ok ? st.Reg10 : 0, ok ? st.Reg51 : 0));
                    if (nowReady && !ready) lastCode = -2;    /* re-apply volume after (re)init */
                    else if (nowReady && lastCode != -2) {
                        /* driver may have re-initialized (D0Exit/D0Entry): detect lost VolCode/Muted */
                        bool mutedNow = (lastCode == 0xFF);
                        if ((!mutedNow && st.VolCode != (uint)lastCode) || (mutedNow && st.Muted == 0)) lastCode = -2;
                    }
                    ready = nowReady;
                    if (!ready) { Thread.Sleep(150); iter++; continue; }
                }
                iter++;
                if (curVol == null || (iter % 60) == 0) {
                    string id = FindSpeakerEndpointId();
                    if (id != null && id != curId) {
                        IAudioEndpointVolume v;
                        if (OpenVolume(en, id, out v)) { curVol = v; curId = id; Log("speaker endpoint: " + id); lastCode = -2; }
                    } else if (curVol == null && id != null) {
                        IAudioEndpointVolume v;
                        if (OpenVolume(en, id, out v)) { curVol = v; curId = id; Log("speaker endpoint: " + id); }
                    }
                }
                if (curVol != null) {
                    bool m; float db; float sc;
                    int hr = curVol.GetMute(out m);
                    if (hr != 0) { curVol = null; curId = null; }
                    else {
                        curVol.GetMasterVolumeLevel(out db);
                        curVol.GetMasterVolumeLevelScalar(out sc);
                        int code = CodeFromDb(m, db);
                        if (code != lastCode) {
                            TfaStatus st; int err;
                            bool ok = SetVolume(h, code, out st, out err);
                            Log(string.Format("db={0:F1} scalar={1:F3} mute={2} code=0x{3:X2} ok={4} err={5} r51=0x{6:X4}", db, sc, m, code, ok, err, ok ? st.Reg51 : 0));
                            if (ok) lastCode = code;
                            else ready = false;   /* driver not ready / busy: re-evaluate on next status poll */
                        }
                    }
                }
            } catch (Exception ex) { Log("EXC " + ex.Message); }
            Thread.Sleep(60);
        }
    }
}
