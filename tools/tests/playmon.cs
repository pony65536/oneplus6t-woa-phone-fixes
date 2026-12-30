
using System;
using System.Runtime.InteropServices;
using System.Threading;

[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumeratorComObject { }
[ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IMMDeviceEnumerator {
  [PreserveSig] int EnumAudioEndpoints(int dataFlow, int dwStateMask, out IntPtr ppDevices);
  [PreserveSig] int GetDefaultAudioEndpoint(int dataFlow, int role, out IntPtr ppEndpoint);
  [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string pwstrId, out IMMDevice ppDevice);
  [PreserveSig] int RegisterEndpointNotificationCallback(IntPtr pClient);
  [PreserveSig] int UnregisterEndpointNotificationCallback(IntPtr pClient);
}
[ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IMMDevice {
  [PreserveSig] int Activate(ref Guid iid, uint dwClsCtx, IntPtr pActivationParams, [MarshalAs(UnmanagedType.IUnknown)] out object ppInterface);
  [PreserveSig] int OpenPropertyStore(uint stgmAccess, out IPropertyStore ppProperties);
  [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string ppstrId);
  [PreserveSig] int GetState(out uint pdwState);
}
[ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IPropertyStore {
  [PreserveSig] int GetCount(out uint cProps);
  [PreserveSig] int GetAt(uint iProp, out PROPERTYKEY pkey);
  [PreserveSig] int GetValue(ref PROPERTYKEY key, out PROPVARIANT pv);
  [PreserveSig] int SetValue(ref PROPERTYKEY key, ref PROPVARIANT pv);
  [PreserveSig] int Commit();
}
[StructLayout(LayoutKind.Sequential)] public struct PROPERTYKEY { public Guid fmtid; public uint pid; }
[StructLayout(LayoutKind.Sequential)] public struct PROPVARIANT { public ushort vt; public ushort r1; public ushort r2; public ushort r3; public IntPtr p; public IntPtr p2; }
[ComImport, Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IAudioClient {
  [PreserveSig] int Initialize(int ShareMode, uint StreamFlags, long hnsBufferDuration, long hnsPeriodicity, IntPtr pFormat, IntPtr AudioSessionGuid);
  [PreserveSig] int GetBufferSize(out uint pNumBufferFrames);
  [PreserveSig] int GetStreamLatency(out long phnsLatency);
  [PreserveSig] int GetCurrentPadding(out uint pNumPaddingFrames);
  [PreserveSig] int IsFormatSupported(int ShareMode, IntPtr pFormat, out IntPtr ppClosestMatch);
  [PreserveSig] int GetMixFormat(out IntPtr ppDeviceFormat);
  [PreserveSig] int GetDevicePeriod(out long phnsDefaultDevicePeriod, out long phnsMinimumDevicePeriod);
  [PreserveSig] int Start();
  [PreserveSig] int Stop();
  [PreserveSig] int Reset();
  [PreserveSig] int SetEventHandle(IntPtr eventHandle);
  [PreserveSig] int GetService(ref Guid riid, [MarshalAs(UnmanagedType.IUnknown)] out object ppv);
}
[ComImport, Guid("F294ACFC-3146-4483-A7BF-ADDCA7C260E2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IAudioRenderClient {
  [PreserveSig] int GetBuffer(uint NumFramesRequested, out IntPtr ppData);
  [PreserveSig] int ReleaseBuffer(uint NumFramesWritten, uint dwFlags);
}

public static class WasapiProbe {
  public static object Inspect(string endpointId, bool play) {
    var dict = new System.Collections.Generic.Dictionary<string, object>();
    var en = (IMMDeviceEnumerator)(new MMDeviceEnumeratorComObject());
    IMMDevice dev;
    int hr = en.GetDevice(endpointId, out dev);
    dict["GetDeviceHr"] = hr;
    if (hr != 0) return dict;
    uint state; dev.GetState(out state); dict["State"] = state;
    Guid iid = typeof(IAudioClient).GUID;
    object obj; hr = dev.Activate(ref iid, 23, IntPtr.Zero, out obj);
    dict["ActivateHr"] = hr;
    if (hr != 0) return dict;
    var ac = (IAudioClient)obj;
    IntPtr fmt; hr = ac.GetMixFormat(out fmt);
    dict["GetMixFormatHr"] = hr;
    if (hr != 0) return dict;
    try {
      ushort tag = (ushort)Marshal.ReadInt16(fmt, 0);
      ushort ch = (ushort)Marshal.ReadInt16(fmt, 2);
      uint rate = (uint)Marshal.ReadInt32(fmt, 4);
      uint avg = (uint)Marshal.ReadInt32(fmt, 8);
      ushort align = (ushort)Marshal.ReadInt16(fmt, 12);
      ushort bits = (ushort)Marshal.ReadInt16(fmt, 14);
      ushort cb = (ushort)Marshal.ReadInt16(fmt, 16);
      dict["FormatTag"] = tag; dict["Channels"] = ch; dict["SampleRate"] = rate;
      dict["AvgBytesPerSec"] = avg; dict["BlockAlign"] = align; dict["BitsPerSample"] = bits; dict["CbSize"] = cb;
      if (tag == 0xFFFE && cb >= 22) {
        ushort valid = (ushort)Marshal.ReadInt16(fmt, 18);
        uint mask = (uint)Marshal.ReadInt32(fmt, 20);
        byte[] sub = new byte[16];
        Marshal.Copy(new IntPtr(fmt.ToInt64() + 24), sub, 0, 16);
        dict["ValidBits"] = valid; dict["ChannelMask"] = mask; dict["SubFormat"] = new Guid(sub).ToString();
        dict["EffectiveFormatTag"] = (ushort)sub[0] | (ushort)(sub[1] << 8);
      }
      long defPeriod, minPeriod; hr = ac.GetDevicePeriod(out defPeriod, out minPeriod);
      dict["GetDevicePeriodHr"] = hr; dict["DefaultPeriodHns"] = defPeriod; dict["MinPeriodHns"] = minPeriod;
      hr = ac.Initialize(0, 0, 10000000, 0, fmt, IntPtr.Zero);
      dict["InitializeSharedHr"] = hr;
      if (hr == 0) {
        uint frames; int hr2 = ac.GetBufferSize(out frames); dict["GetBufferSizeHr"] = hr2; dict["BufferFrames"] = frames;
        Guid rid = typeof(IAudioRenderClient).GUID; object robj; int hr3 = ac.GetService(ref rid, out robj);
        dict["GetServiceHr"] = hr3;
        if (hr3 == 0) {
          var rc = (IAudioRenderClient)robj;
          if (play) {
            uint avail; int hr4 = ac.GetCurrentPadding(out avail); dict["GetCurrentPaddingHr"] = hr4;
            uint write = frames - avail; if (write > frames) write = frames; if (write > 9600) write = 9600;
            IntPtr data; int hr5 = rc.GetBuffer(write, out data); dict["GetBufferHr"] = hr5;
            if (hr5 == 0) {
              ushort effTag = tag;
              if (tag == 0xFFFE) { byte[] sub2 = new byte[2]; Marshal.Copy(new IntPtr(fmt.ToInt64() + 24), sub2, 0, 2); effTag = (ushort)(sub2[0] | (sub2[1] << 8)); }
              double freq = 440.0;
              for (uint i = 0; i < write; i++) {
                double t = (double)i / rate;
                double fade = Math.Min(1.0, Math.Min(i, write - 1 - i) / (rate * 0.02));
                double v = 0.05 * fade * Math.Sin(2.0 * Math.PI * freq * t);
                for (int c = 0; c < ch; c++) {
                  int byteOffset = (int)(i * align) + c * (bits / 8);
                  if (effTag == 3 && bits == 32) {
                    Marshal.WriteInt32(data, byteOffset, BitConverter.ToInt32(BitConverter.GetBytes((float)v), 0));
                  } else if (effTag == 1 && bits == 16) {
                    Marshal.WriteInt16(data, byteOffset, (short)(v * 32767.0));
                  } else if (effTag == 1 && bits == 32) {
                    Marshal.WriteInt32(data, byteOffset, (int)(v * 2147483647.0));
                  } else if (effTag == 1 && bits == 24) {
                    int iv = (int)(v * 8388607.0);
                    Marshal.WriteByte(data, byteOffset, (byte)(iv & 0xFF));
                    Marshal.WriteByte(data, byteOffset + 1, (byte)((iv >> 8) & 0xFF));
                    Marshal.WriteByte(data, byteOffset + 2, (byte)((iv >> 16) & 0xFF));
                  } else {
                    throw new InvalidOperationException("Unsupported mix format tag=" + effTag + " bits=" + bits);
                  }
                }
              }
              int hr6 = rc.ReleaseBuffer(write, 0); dict["ReleaseBufferHr"] = hr6;
              int hr7 = ac.Start(); dict["StartHr"] = hr7;
              Thread.Sleep((int)Math.Ceiling(write * 1000.0 / rate) + 80);
              int hr8 = ac.Stop(); dict["StopHr"] = hr8;
              dict["PlayedFrames"] = write;
            }
          }
        }
      }
    } finally { Marshal.FreeCoTaskMem(fmt); }
    return dict;
  }
}

public static class PlayMon {
    [StructLayout(LayoutKind.Sequential)]
    public struct St { public uint Ready, InitFailed, Powered, VolCode, Muted, Reg00, Reg10, Reg51; }
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr sec, uint d, uint f, IntPtr t);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool DeviceIoControl(Microsoft.Win32.SafeHandles.SafeFileHandle h, uint code, IntPtr inb, uint inlen, out St outb, uint outlen, out uint ret, IntPtr ov);
    static string Get() {
        var h = CreateFileW("\\\\.\\Tfa9894", 0xC0000000u, 3u, IntPtr.Zero, 3u, 0x80u, IntPtr.Zero);
        if (h == null || h.IsInvalid) return "openfail " + Marshal.GetLastWin32Error();
        St st; uint ret;
        bool ok = DeviceIoControl(h, 0x0022E008u, IntPtr.Zero, 0, out st, (uint)Marshal.SizeOf(typeof(St)), out ret, IntPtr.Zero);
        int err = ok ? 0 : Marshal.GetLastWin32Error();
        h.Dispose();
        if (!ok) return "iofail " + err;
        return string.Format("Ready={0} Powered={1} Vol=0x{2:X2} r00=0x{3:X4} r10=0x{4:X4} r51=0x{5:X4}", st.Ready, st.Powered, st.VolCode, st.Reg00, st.Reg10, st.Reg51);
    }
    public static string Run(string endpointId, string outFile) {
        var sb = new System.Text.StringBuilder();
        var t0 = DateTime.Now;
        sb.AppendLine("BEFORE " + Get());
        var th = new System.Threading.Thread(() => {
            string last = "";
            while (true) {
                string s = Get();
                int ms = (int)(DateTime.Now - t0).TotalMilliseconds;
                if (s != last) { sb.AppendLine(string.Format("{0,5}ms {1}", ms, s)); last = s; }
                if (ms > 3500) break;
                System.Threading.Thread.Sleep(40);
            }
        });
        th.IsBackground = true; th.Start();
        System.Threading.Thread.Sleep(150);
        var probe = WasapiProbe.Inspect(endpointId, true);
        var dict = probe as System.Collections.Generic.Dictionary<string, object>;
        sb.AppendLine("PLAYRET at " + (int)(DateTime.Now - t0).TotalMilliseconds + "ms " + (dict != null && dict.ContainsKey("PlayedFrames") ? ("Played=" + dict["PlayedFrames"] + " Start=" + dict["StartHr"]) : "?"));
        th.Join();
        sb.AppendLine("AFTER " + Get());
        try { System.IO.File.WriteAllText(outFile, sb.ToString()); } catch { }
        return sb.ToString();
    }
}
