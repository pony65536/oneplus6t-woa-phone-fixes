// Compile together with mic-investigation/volcheck.cs on the phone.
using System;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

public static class VolumeServiceTest
{
    [StructLayout(LayoutKind.Sequential)]
    public struct AmpStatus
    {
        public uint Ready, InitFailed, Powered, VolCode, Muted, Reg00, Reg10, Reg51;
    }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern SafeFileHandle CreateFileW(string name, uint access, uint share,
        IntPtr security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(SafeFileHandle handle, uint code,
        IntPtr input, uint inSize, out AmpStatus output, uint outSize,
        out uint returned, IntPtr overlapped);

    private static void Check(int hr)
    {
        if (hr < 0) Marshal.ThrowExceptionForHR(hr);
    }

    private static uint Expected(IAudioEndpointVolumeV volume)
    {
        bool mute;
        float db;
        Check(volume.GetMute(out mute));
        Check(volume.GetMasterVolumeLevel(out db));
        return mute ? 255u : (uint)Math.Max(0, Math.Min(254, Math.Round(-db / 0.5)));
    }

    private static string WaitForCode(SafeFileHandle amp, IAudioEndpointVolumeV volume, string phase)
    {
        uint expected = Expected(volume);
        var timer = System.Diagnostics.Stopwatch.StartNew();
        AmpStatus status = new AmpStatus();
        do {
            uint count;
            if (!DeviceIoControl(amp, 0x0022E008, IntPtr.Zero, 0, out status,
                (uint)Marshal.SizeOf(typeof(AmpStatus)), out count, IntPtr.Zero) ||
                count != Marshal.SizeOf(typeof(AmpStatus)))
                throw new InvalidOperationException("GET_STATUS failure: " + Marshal.GetLastWin32Error());
            bool matched = status.Ready != 0 && status.InitFailed == 0 &&
                (expected == 255 ? status.Muted != 0 : status.Muted == 0 && status.VolCode == expected) &&
                (status.Reg51 >> 8) == expected;
            if (matched)
                return String.Format("{0}: expected=0x{1:X2}, driver=0x{2:X2}, muted={3}, reg51=0x{4:X4}, delay={5}ms",
                    phase, expected, status.VolCode, status.Muted, status.Reg51, timer.ElapsedMilliseconds);
            Thread.Sleep(50);
        } while (timer.ElapsedMilliseconds < 6000);
        throw new InvalidOperationException(String.Format("{0}: mismatch expected=0x{1:X2}, driver=0x{2:X2}, muted={3}, reg51=0x{4:X4}",
            phase, expected, status.VolCode, status.Muted, status.Reg51));
    }

    public static string Run(string id)
    {
        var enumerator = (IMMDeviceEnumeratorV)new MMDeviceEnumeratorComObject();
        IMMDeviceV device;
        Check(enumerator.GetDevice(id, out device));
        object obj;
        Guid iid = typeof(IAudioEndpointVolumeV).GUID;
        Check(device.Activate(ref iid, 23, IntPtr.Zero, out obj));
        var volume = (IAudioEndpointVolumeV)obj;
        float originalDb, originalScalar;
        bool originalMute;
        Check(volume.GetMasterVolumeLevel(out originalDb));
        Check(volume.GetMasterVolumeLevelScalar(out originalScalar));
        Check(volume.GetMute(out originalMute));
        var output = new System.Text.StringBuilder();
        using (var amp = CreateFileW(@"\\.\Tfa9894", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (amp.IsInvalid) throw new InvalidOperationException("Could not open Tfa9894");
            output.AppendLine(WaitForCode(amp, volume, "initial"));
            try {
                // Keep the temporary level low, including when the endpoint was initially muted.
                Check(volume.SetMasterVolumeLevelScalar(originalScalar > 0.12f ? 0.10f : 0.12f, IntPtr.Zero));
                Check(volume.SetMute(false, IntPtr.Zero));
                output.AppendLine(WaitForCode(amp, volume, "low volume"));
                Check(volume.SetMasterVolumeLevelScalar(0.05f, IntPtr.Zero));
                output.AppendLine(WaitForCode(amp, volume, "lower volume"));
                Check(volume.SetMute(true, IntPtr.Zero));
                output.AppendLine(WaitForCode(amp, volume, "mute"));
                Check(volume.SetMute(false, IntPtr.Zero));
                output.AppendLine(WaitForCode(amp, volume, "unmute"));
            } finally {
                // Restore the original level while muted, then restore its mute state.
                try {
                    Check(volume.SetMute(true, IntPtr.Zero));
                    Check(volume.SetMasterVolumeLevel(originalDb, IntPtr.Zero));
                } finally {
                    Check(volume.SetMute(originalMute, IntPtr.Zero));
                }
                output.AppendLine(WaitForCode(amp, volume, "restored"));
            }
        }
        return output.ToString();
    }
}
