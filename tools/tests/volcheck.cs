using System;
using System.Runtime.InteropServices;
using System.Collections.Generic;

[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumeratorComObject { }
[ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IMMDeviceEnumeratorV {
  [PreserveSig] int EnumAudioEndpoints(int dataFlow, int dwStateMask, out IntPtr ppDevices);
  [PreserveSig] int GetDefaultAudioEndpoint(int dataFlow, int role, out IntPtr ppEndpoint);
  [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string pwstrId, out IMMDeviceV ppDevice);
  [PreserveSig] int RegisterEndpointNotificationCallback(IntPtr pClient);
  [PreserveSig] int UnregisterEndpointNotificationCallback(IntPtr pClient);
}
[ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IMMDeviceV {
  [PreserveSig] int Activate(ref Guid iid, uint dwClsCtx, IntPtr pActivationParams, [MarshalAs(UnmanagedType.IUnknown)] out object ppInterface);
  [PreserveSig] int OpenPropertyStore(uint stgmAccess, out IntPtr ppProperties);
  [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string ppstrId);
  [PreserveSig] int GetState(out uint pdwState);
}
[ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IAudioEndpointVolumeV {
  [PreserveSig] int RegisterControlChangeNotify(IntPtr pNotify);
  [PreserveSig] int UnregisterControlChangeNotify(IntPtr pNotify);
  [PreserveSig] int GetChannelCount(out uint pnChannelCount);
  [PreserveSig] int SetMasterVolumeLevel(float fLevelDB, IntPtr pguidEventContext);
  [PreserveSig] int SetMasterVolumeLevelScalar(float fLevel, IntPtr pguidEventContext);
  [PreserveSig] int GetMasterVolumeLevel(out float pfLevelDB);
  [PreserveSig] int GetMasterVolumeLevelScalar(out float pfLevel);
  [PreserveSig] int SetChannelVolumeLevel(uint nChannel, float fLevelDB, IntPtr pguidEventContext);
  [PreserveSig] int SetChannelVolumeLevelScalar(uint nChannel, float fLevel, IntPtr pguidEventContext);
  [PreserveSig] int GetChannelVolumeLevel(uint nChannel, out float pfLevelDB);
  [PreserveSig] int GetChannelVolumeLevelScalar(uint nChannel, out float pfLevel);
  [PreserveSig] int SetMute([MarshalAs(UnmanagedType.Bool)] bool bMute, IntPtr pguidEventContext);
  [PreserveSig] int GetMute([MarshalAs(UnmanagedType.Bool)] out bool pbMute);
}

public static class VolCheck {
  public static string Inspect(string endpointId) {
    var d = new Dictionary<string, object>();
    try {
      var en = (IMMDeviceEnumeratorV)(new MMDeviceEnumeratorComObject());
      IMMDeviceV dev; int hr = en.GetDevice(endpointId, out dev); d["GetDeviceHr"] = hr;
      if (hr != 0) return Out(d);
      Guid iid = typeof(IAudioEndpointVolumeV).GUID; object o; hr = dev.Activate(ref iid, 23, IntPtr.Zero, out o); d["ActivateHr"] = hr;
      if (hr != 0) return Out(d);
      var vol = (IAudioEndpointVolumeV)o;
      uint ch; vol.GetChannelCount(out ch); d["Channels"] = ch;
      float db, sc; bool mute;
      d["GetMasterVolumeLevelHr"] = vol.GetMasterVolumeLevel(out db); d["dB"] = Math.Round(db, 2);
      d["GetMasterVolumeLevelScalarHr"] = vol.GetMasterVolumeLevelScalar(out sc); d["Scalar"] = Math.Round(sc, 3);
      d["GetMuteHr"] = vol.GetMute(out mute); d["Mute"] = mute;
    } catch (Exception ex) { d["EXC"] = ex.Message; }
    return Out(d);
  }
  static string Out(Dictionary<string, object> d) {
    var sb = new System.Text.StringBuilder("{");
    bool first = true;
    foreach (var kv in d) { if (!first) sb.Append(","); first = false; sb.Append("\"").Append(kv.Key).Append("\":");
      if (kv.Value is string) sb.Append("\"").Append(kv.Value).Append("\""); else sb.Append(kv.Value); }
    return sb.Append("}").ToString();
  }
}
