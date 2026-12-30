using System;
using System.Runtime.InteropServices;
using System.Collections.Generic;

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
  [PreserveSig] int OpenPropertyStore(uint stgmAccess, out IntPtr ppProperties);
  [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string ppstrId);
  [PreserveSig] int GetState(out uint pdwState);
}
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
[ComImport, Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IAudioCaptureClient {
  [PreserveSig] int GetBuffer(out IntPtr ppData, out uint pNumFramesToRead, out uint pdwFlags, out ulong pu64DevicePosition, out ulong pu64QPCPosition);
  [PreserveSig] int ReleaseBuffer(uint NumFramesRead);
  [PreserveSig] int GetNextPacketSize(out uint pNumFramesInNextPacket);
}

public static class CaptureProbe2 {
  public static string Capture(string endpointId, int ms) {
    var d = new Dictionary<string, object>();
    try {
      var en = (IMMDeviceEnumerator)(new MMDeviceEnumeratorComObject());
      IMMDevice dev; int hr = en.GetDevice(endpointId, out dev);
      d["GetDeviceHr"] = hr; if (hr != 0) return Json(d);
      uint state; dev.GetState(out state); d["State"] = state;
      Guid iid = typeof(IAudioClient).GUID; object obj; hr = dev.Activate(ref iid, 23, IntPtr.Zero, out obj);
      d["ActivateHr"] = hr; if (hr != 0) return Json(d);
      var ac = (IAudioClient)obj;
      IntPtr fmt; hr = ac.GetMixFormat(out fmt); d["GetMixFormatHr"] = hr; if (hr != 0) return Json(d);
      ushort tag = (ushort)Marshal.ReadInt16(fmt, 0);
      ushort ch = (ushort)Marshal.ReadInt16(fmt, 2);
      uint rate = (uint)Marshal.ReadInt32(fmt, 4);
      ushort align = (ushort)Marshal.ReadInt16(fmt, 12);
      ushort bits = (ushort)Marshal.ReadInt16(fmt, 14);
      ushort cb = (ushort)Marshal.ReadInt16(fmt, 16);
      ushort effTag = tag; ushort valid = bits; uint mask = 0;
      if (tag == 0xFFFE && cb >= 22) {
        valid = (ushort)Marshal.ReadInt16(fmt, 18); mask = (uint)Marshal.ReadInt32(fmt, 20);
        byte[] sub = new byte[16]; Marshal.Copy(new IntPtr(fmt.ToInt64() + 24), sub, 0, 16);
        effTag = (ushort)(sub[0] | (sub[1] << 8));
      }
      d["FmtTag"] = tag; d["EffTag"] = effTag; d["Channels"] = ch; d["Rate"] = rate; d["Bits"] = bits; d["ValidBits"] = valid; d["Align"] = align; d["Mask"] = mask;
      long defP, minP; ac.GetDevicePeriod(out defP, out minP);
      hr = ac.Initialize(0, 0, 10000000, 0, fmt, IntPtr.Zero); d["InitializeHr"] = hr; if (hr != 0) return Json(d);
      uint frames; hr = ac.GetBufferSize(out frames); d["GetBufferSizeHr"] = hr; d["BufferFrames"] = frames;
      Guid cid = typeof(IAudioCaptureClient).GUID; object cobj; int hr2 = ac.GetService(ref cid, out cobj);
      d["GetServiceHr"] = hr2; if (hr2 != 0) return Json(d);
      var cc = (IAudioCaptureClient)cobj;
      uint next; hr = cc.GetNextPacketSize(out next); d["NextPacketSizeHr"] = hr; d["NextInitial"] = next;
      hr = ac.Start(); d["StartHr"] = hr; if (hr != 0) return Json(d);
      int bytesPerSample = bits / 8; int stride = align;
      double peak = 0, sum = 0; long nSamples = 0, nFrames = 0; int packets = 0;
      var sw = System.Diagnostics.Stopwatch.StartNew();
      var first = new List<float>();
      var all = new List<float>(); int blockSize = (int)(rate / 20); double blockPeak = 0; int blockN = 0; var blocks = new List<string>();
      while (sw.ElapsedMilliseconds < ms) {
        uint sz; hr = cc.GetNextPacketSize(out sz);
        if (hr != 0) { d["GetNextPacketSizeHr"] = hr; break; }
        while (sz > 0) {
          IntPtr p; uint nf, flags; ulong dp, qpc;
          hr = cc.GetBuffer(out p, out nf, out flags, out dp, out qpc);
          if (hr != 0) { d["GetBufferHr"] = hr; break; }
          int nch = ch;
          for (uint i = 0; i < nf; i++) {
            for (int c = 0; c < nch; c++) {
              float v = 0;
              int o = (int)i * stride + c * bytesPerSample;
              if (effTag == 3 && bits == 32) v = Marshal.PtrToStructure<float>(new IntPtr(p.ToInt64() + o));
              else if (effTag == 1 && bits == 16) v = (short)Marshal.ReadInt16(p, o) / 32768f;
              else if (effTag == 1 && bits == 32) v = Marshal.ReadInt32(p, o) / 2147483648f;
              if (first.Count < 16) first.Add(v);
              all.Add(v); if (blockSize > 0) { double aa = Math.Abs(v); if (aa > blockPeak) blockPeak = aa; blockN++; if (blockN >= blockSize) { blocks.Add(blockPeak.ToString("0.#####", System.Globalization.CultureInfo.InvariantCulture)); blockPeak = 0; blockN = 0; } }
              double a = Math.Abs(v); if (a > peak) peak = a; sum += a * a; nSamples++;
            }
          }
          nFrames += nf; packets++;
          cc.ReleaseBuffer(nf);
          hr = cc.GetNextPacketSize(out sz);
          if (hr != 0) { d["GetNextPacketSizeHr2"] = hr; break; }
        }
        System.Threading.Thread.Sleep(5);
      }
      ac.Stop();
      d["Packets"] = packets; d["Frames"] = nFrames; d["Samples"] = nSamples;
      d["Peak"] = Math.Round(peak, 5); d["Rms"] = nSamples > 0 ? Math.Round(Math.Sqrt(sum / nSamples), 5) : 0;
      var sb = new System.Text.StringBuilder(); foreach (var f in first) sb.Append(f.ToString("0.0000")).Append(",");
      d["FirstSamples"] = sb.ToString();
      d["Block50msPeak"] = string.Join(",", blocks.ToArray());
      double g = 0; { double w = 2.0 * Math.PI * 440.0 / rate; double cw = Math.Cos(w), sw2 = Math.Sin(w); double s0=0,s1=0,s2=0; foreach (var x in all) { s0 = x + 2.0*cw*s1 - s2; s2 = s1; s1 = s0; } double mag = Math.Sqrt(s1*s1 + s2*s2 - 2.0*cw*s1*s2) / (all.Count / 2.0); g = mag; }
      d["Tone440Mag"] = Math.Round(g, 6);
    } catch (Exception ex) { d["EXC"] = ex.Message; }
    return Json(d);
  }
  static string Json(Dictionary<string, object> d) {
    var sb = new System.Text.StringBuilder("{"); bool first = true;
    foreach (var kv in d) {
      if (!first) sb.Append(","); first = false;
      sb.Append("\"").Append(kv.Key).Append("\":");
      if (kv.Value is string) sb.Append("\"").Append(kv.Value).Append("\""); else sb.Append(kv.Value);
    }
    return sb.Append("}").ToString();
  }
}
