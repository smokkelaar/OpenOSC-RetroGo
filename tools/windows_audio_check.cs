// Dependency-free Windows Core Audio / WASAPI verifier for Retro-Go USB audio.
// It never changes default endpoints, volumes, formats or Listen settings.
// Build with the .NET Framework csc.exe included in Windows, or use the .ps1 wrapper.
// API reference: https://learn.microsoft.com/windows/win32/coreaudio/capturing-a-stream
using System;
using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Threading;

namespace RetroGoAudioCheck {
    [StructLayout(LayoutKind.Sequential)] struct PropertyKey {
        public Guid Format; public uint Id;
        public PropertyKey(string format, uint id) { Format = new Guid(format); Id = id; }
    }
    [StructLayout(LayoutKind.Explicit, Size = 24)] struct PropVariant {
        [FieldOffset(0)] public ushort Type;
        [FieldOffset(8)] public IntPtr Pointer;
        [FieldOffset(8)] public short Bool;
    }
    [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class DeviceEnumeratorClass { }
    [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDeviceEnumerator {
        [PreserveSig] int EnumAudioEndpoints(int flow, uint mask, out IDeviceCollection devices);
        [PreserveSig] int GetDefaultAudioEndpoint(int flow, int role, out IDevice device);
        [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id, out IDevice device);
        [PreserveSig] int RegisterEndpointNotificationCallback(IntPtr callback);
        [PreserveSig] int UnregisterEndpointNotificationCallback(IntPtr callback);
    }
    [ComImport, Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDeviceCollection {
        [PreserveSig] int GetCount(out uint count);
        [PreserveSig] int Item(uint index, out IDevice device);
    }
    [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDevice {
        [PreserveSig] int Activate(ref Guid iid, uint context, IntPtr args, [MarshalAs(UnmanagedType.IUnknown)] out object value);
        [PreserveSig] int OpenPropertyStore(uint access, out IPropertyStore store);
        [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string id);
        [PreserveSig] int GetState(out uint state);
    }
    [ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPropertyStore {
        [PreserveSig] int GetCount(out uint count);
        [PreserveSig] int GetAt(uint index, out PropertyKey key);
        [PreserveSig] int GetValue(ref PropertyKey key, out PropVariant value);
        [PreserveSig] int SetValue(ref PropertyKey key, ref PropVariant value);
        [PreserveSig] int Commit();
    }
    [ComImport, Guid("1CB9AD4C-DBFA-4C32-B178-C2F568A703B2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioClient {
        [PreserveSig] int Initialize(int mode, uint flags, long duration, long periodicity, IntPtr format, IntPtr session);
        [PreserveSig] int GetBufferSize(out uint frames);
        [PreserveSig] int GetStreamLatency(out long time);
        [PreserveSig] int GetCurrentPadding(out uint frames);
        [PreserveSig] int IsFormatSupported(int mode, IntPtr format, out IntPtr closest);
        [PreserveSig] int GetMixFormat(out IntPtr format);
        [PreserveSig] int GetDevicePeriod(out long normal, out long minimum);
        [PreserveSig] int Start();
        [PreserveSig] int Stop();
        [PreserveSig] int Reset();
        [PreserveSig] int SetEventHandle(IntPtr handle);
        [PreserveSig] int GetService(ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object service);
    }
    [ComImport, Guid("C8ADBD64-E71E-48A0-A4DE-185C395CD317"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioCaptureClient {
        [PreserveSig] int GetBuffer(out IntPtr data, out uint frames, out uint flags, out ulong position, out ulong qpc);
        [PreserveSig] int ReleaseBuffer(uint frames);
        [PreserveSig] int GetNextPacketSize(out uint frames);
    }
    [ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IEndpointVolume {
        [PreserveSig] int RegisterControlChangeNotify(IntPtr notify);
        [PreserveSig] int UnregisterControlChangeNotify(IntPtr notify);
        [PreserveSig] int GetChannelCount(out uint channels);
        [PreserveSig] int SetMasterVolumeLevel(float level, IntPtr context);
        [PreserveSig] int SetMasterVolumeLevelScalar(float level, IntPtr context);
        [PreserveSig] int GetMasterVolumeLevel(out float level);
        [PreserveSig] int GetMasterVolumeLevelScalar(out float level);
        [PreserveSig] int SetChannelVolumeLevel(uint channel, float level, IntPtr context);
        [PreserveSig] int SetChannelVolumeLevelScalar(uint channel, float level, IntPtr context);
        [PreserveSig] int GetChannelVolumeLevel(uint channel, out float level);
        [PreserveSig] int GetChannelVolumeLevelScalar(uint channel, out float level);
        [PreserveSig] int SetMute([MarshalAs(UnmanagedType.Bool)] bool mute, IntPtr context);
        [PreserveSig] int GetMute([MarshalAs(UnmanagedType.Bool)] out bool mute);
    }

    static class Program {
        [DllImport("ole32.dll")] static extern int PropVariantClear(ref PropVariant value);
        static readonly Guid ClientId = new Guid("1CB9AD4C-DBFA-4C32-B178-C2F568A703B2");
        static readonly Guid CaptureId = new Guid("C8ADBD64-E71E-48A0-A4DE-185C395CD317");
        static PropertyKey NameKey = new PropertyKey("A45C254E-DF1C-4EFD-8020-67D146A850E0", 14);
        const string Product = "Zoyi RetroGo Audio";
        static void Check(int hr) { if (hr < 0) Marshal.ThrowExceptionForHR(hr); }
        static void Release(object value) { if (value != null && Marshal.IsComObject(value)) Marshal.ReleaseComObject(value); }
        static string DeviceName(IDevice device) {
            IPropertyStore store = null;
            try {
                Check(device.OpenPropertyStore(0, out store));
                PropVariant value; Check(store.GetValue(ref NameKey, out value));
                try { return value.Type == 31 ? Marshal.PtrToStringUni(value.Pointer) : "(unnamed)"; }
                finally { PropVariantClear(ref value); }
            } finally { Release(store); }
        }
        static string DeviceId(IDevice device) { string id; Check(device.GetId(out id)); return id; }
        static void SpeakerLevel(IDevice device) {
            object volumeObject = null;
            try {
                Guid iid = new Guid("5CDF2C82-841E-4546-9722-0CF74078229A");
                Check(device.Activate(ref iid, 23, IntPtr.Zero, out volumeObject));
                IEndpointVolume volume = (IEndpointVolume)volumeObject;
                float level; bool mute;
                Check(volume.GetMasterVolumeLevelScalar(out level)); Check(volume.GetMute(out mute));
                Console.WriteLine("  volume_percent={0:F1} muted={1}", level * 100, mute);
            } finally { Release(volumeObject); }
        }
        static void Defaults(IDeviceEnumerator devices) {
            for (int flow = 0; flow < 2; ++flow) {
            for (int role = 0; role < 3; ++role) {
                IDevice device = null;
                try {
                    string direction = flow == 0 ? "RENDER" : "CAPTURE";
                    int hr = devices.GetDefaultAudioEndpoint(flow, role, out device);
                    if (hr < 0) { Console.WriteLine("DEFAULT_{0} role={1} unavailable=0x{2:X8}", direction, role, hr); continue; }
                    Console.WriteLine("DEFAULT_{0} role={1} name={2}\n  id={3}", direction, role, DeviceName(device), DeviceId(device));
                    if (flow == 0) SpeakerLevel(device);
                } finally { Release(device); }
            }
            }
        }
        static IDevice FindCapture(IDeviceEnumerator devices, bool list) {
            IDeviceCollection collection = null;
            IDevice found = null;
            try {
                Check(devices.EnumAudioEndpoints(1, 15, out collection));
                uint count; Check(collection.GetCount(out count));
                for (uint i = 0; i < count; ++i) {
                    IDevice device; Check(collection.Item(i, out device));
                    string name = DeviceName(device);
                    bool match = name.IndexOf(Product, StringComparison.OrdinalIgnoreCase) >= 0;
                    uint state; Check(device.GetState(out state));
                    if (list && (state == 1 || match)) Console.WriteLine("CAPTURE name={0}\n  id={1}\n  retrogo={2} state={3} (1=active,2=disabled,4=not present,8=unplugged)", name, DeviceId(device), match, state);
                    if (match && state == 1) {
                        if (found != null) { Release(device); throw new InvalidOperationException("More than one RetroGo capture endpoint; disconnect the extra device."); }
                        found = device;
                    } else Release(device);
                }
                IDevice result = found; found = null; return result;
            } finally { Release(found); Release(collection); }
        }
        static string FormatName(IntPtr format, out int channels, out int rate, out int bits, out int alignment, out bool floating) {
            int tag = (ushort)Marshal.ReadInt16(format, 0);
            channels = (ushort)Marshal.ReadInt16(format, 2);
            rate = Marshal.ReadInt32(format, 4);
            alignment = (ushort)Marshal.ReadInt16(format, 12);
            bits = (ushort)Marshal.ReadInt16(format, 14);
            if (tag == 65534 && (ushort)Marshal.ReadInt16(format, 16) >= 22) tag = Marshal.ReadInt32(format, 24);
            floating = tag == 3;
            if (channels < 1 || channels > 32 || rate < 8000 || rate > 384000 || alignment != channels * (bits / 8) ||
                !((tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32)))
                throw new NotSupportedException("Unsupported Windows mix format (tag=" + tag + ", bits=" + bits + ").");
            return String.Format(CultureInfo.InvariantCulture, "{0} Hz, {1} channel(s), {2}-bit {3}", rate, channels, bits, floating ? "float" : "PCM");
        }
        static double Sample(byte[] bytes, int at, int bits, bool floating) {
            if (floating) return BitConverter.ToSingle(bytes, at);
            if (bits == 16) return BitConverter.ToInt16(bytes, at) / 32768.0;
            if (bits == 32) return BitConverter.ToInt32(bytes, at) / 2147483648.0;
            int value = bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16;
            if ((value & 0x800000) != 0) value |= unchecked((int)0xFF000000);
            return value / 8388608.0;
        }
        static int Probe(IDevice device, int seconds) {
            object clientObject = null, captureObject = null;
            IAudioClient client = null; IntPtr format = IntPtr.Zero; bool started = false;
            try {
                Guid iid = ClientId; Check(device.Activate(ref iid, 23, IntPtr.Zero, out clientObject));
                client = (IAudioClient)clientObject;
                Check(client.GetMixFormat(out format));
                int channels, rate, bits, alignment; bool floating;
                Console.WriteLine("WINDOWS_MIX " + FormatName(format, out channels, out rate, out bits, out alignment, out floating));
                // Shared mode, no resampling/format changes and no audio routing changes.
                Check(client.Initialize(0, 0, 1000000, 0, format, IntPtr.Zero));
                iid = CaptureId; Check(client.GetService(ref iid, out captureObject));
                IAudioCaptureClient capture = (IAudioCaptureClient)captureObject;
                Check(client.Start()); started = true;
                var elapsed = Stopwatch.StartNew();
                long totalFrames = 0, totalSamples = 0, packets = 0, silentPackets = 0, discontinuities = 0, timestampErrors = 0;
                double peak = 0, energy = 0; byte[] bytes = new byte[65536];
                while (elapsed.Elapsed.TotalSeconds < seconds) {
                    uint next; Check(capture.GetNextPacketSize(out next));
                    if (next == 0) { Thread.Sleep(3); continue; }
                    IntPtr data; uint frames, flags; ulong position, qpc;
                    Check(capture.GetBuffer(out data, out frames, out flags, out position, out qpc));
                    try {
                        ++packets; totalFrames += frames; totalSamples += (long)frames * channels;
                        if ((flags & 1) != 0) ++discontinuities;
                        if ((flags & 4) != 0) ++timestampErrors;
                        if ((flags & 2) != 0) { ++silentPackets; continue; }
                        int size = checked((int)frames * alignment);
                        if (size > 1048576) throw new InvalidOperationException("Implausibly large capture packet.");
                        if (bytes.Length < size) bytes = new byte[size];
                        Marshal.Copy(data, bytes, 0, size);
                        for (int at = 0; at < size; at += bits / 8) {
                            double sample = Sample(bytes, at, bits, floating);
                            if (Double.IsNaN(sample) || Double.IsInfinity(sample)) throw new InvalidOperationException("Non-finite PCM sample.");
                            peak = Math.Max(peak, Math.Abs(sample)); energy += sample * sample;
                        }
                    } finally { Check(capture.ReleaseBuffer(frames)); }
                }
                double rms = totalSamples == 0 ? 0 : Math.Sqrt(energy / totalSamples);
                Console.WriteLine("CAPTURE seconds={0:F3} frames={1} packets={2} silent_packets={3} discontinuities={4} timestamp_errors={5}",
                    elapsed.Elapsed.TotalSeconds, totalFrames, packets, silentPackets, discontinuities, timestampErrors);
                Console.WriteLine("SIGNAL peak={0:F6} rms={1:F6} peak_dbfs={2:F1} rms_dbfs={3:F1}", peak, rms,
                    peak > 0 ? 20 * Math.Log10(peak) : Double.NegativeInfinity,
                    rms > 0 ? 20 * Math.Log10(rms) : Double.NegativeInfinity);
                Console.WriteLine(totalFrames == 0 ? "RESULT no samples received" : peak == 0 ? "RESULT samples received, digital silence" : "RESULT nonzero audio received (playback not verified by this command)");
                return totalFrames == 0 ? 3 : 0;
            } finally {
                if (started && client != null) client.Stop();
                if (format != IntPtr.Zero) Marshal.FreeCoTaskMem(format);
                Release(captureObject); Release(clientObject);
            }
        }
        [STAThread] static int Main(string[] args) {
            CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
            object enumeratorObject = null; IDevice device = null;
            try {
                bool probe = args.Length > 0 && args[0] == "--probe";
                int seconds = args.Length > 1 ? Int32.Parse(args[1], CultureInfo.InvariantCulture) : 5;
                if ((!probe && args.Length > 0 && args[0] != "--list") || args.Length > 2 || seconds < 1 || seconds > 60)
                    throw new ArgumentException("Usage: windows_audio_check.exe --list | --probe [seconds 1..60]");
                enumeratorObject = new DeviceEnumeratorClass();
                IDeviceEnumerator devices = (IDeviceEnumerator)enumeratorObject;
                Defaults(devices); device = FindCapture(devices, true);
                if (device == null) {
                    Console.WriteLine("RETROGO_NOT_ACTIVE: enter RetroGo, enable USB audio and check that its Windows recording endpoint is enabled. No audio settings changed.");
                    return probe ? 2 : 0;
                }
                if (!probe) return 0;
                Console.WriteLine("PROBING only " + DeviceName(device));
                return Probe(device, seconds);
            } catch (Exception error) { Console.Error.WriteLine("ERROR 0x{0:X8}: {1}", error.HResult, error.Message); return 1; }
            finally { Release(device); Release(enumeratorObject); }
        }
    }
}
