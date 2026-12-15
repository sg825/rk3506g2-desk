// SPDX-License-Identifier: MIT
// Samples the Windows render endpoint in RAM. No audio files are created.
using System.Diagnostics;
using NAudio.CoreAudioApi;
using NAudio.Wave;

sealed record AudioSnapshot(bool Available, double Level, double[] Bands, double RmsDbfs, double PeakDbfs,
                            string Source, double? VolumePct, bool CanVolume, string Status, bool? Muted);
sealed record AudioDspTest(bool Passed, bool Silence, double SineRmsDbfs, int PeakBand);

sealed class AudioReactive : IDisposable
{
    const int WindowSize = 2048, BandCount = 24;
    public const string CaptureSource = "电脑系统输出（WASAPI，包含其他应用声音）";
    readonly object gate = new();
    readonly ManualResetEventSlim stop = new(false);
    readonly Thread worker;
    readonly float[] ring = new float[WindowSize];
    readonly double[] bands = new double[BandCount];
    int writeIndex, filled, sampleRate = 48000;
    long samplesSeen, lastSamplesAt;
    double rmsDbfs = -120, peakDbfs = -120;
    bool available, canVolume;
    double? volumePct;
    bool? muted;
    double requestedVolume = -1;
    string status = "正在连接电脑音频输出";
    volatile bool disposed, captureFault, active;
    MMDeviceEnumerator? enumerator;
    MMDevice? device;
    WasapiLoopbackCapture? capture;
    string deviceId = "";
    WaveFormat? format;

    readonly string? volumeProcess;

    public AudioReactive(string? volumeProcess)
    {
        this.volumeProcess = volumeProcess;
        worker = new Thread(Work) { IsBackground = true, Name = "HWOrb audio meter" };
        worker.SetApartmentState(ApartmentState.MTA);
        worker.Start();
    }

    // Returned arrays are independent snapshots; all raw PCM remains private.
    public AudioSnapshot Sample()
    {
        lock (gate)
        {
            bool fresh = active && available && Environment.TickCount64 - lastSamplesAt < 450;
            return new(active && available, fresh ? Math.Clamp((rmsDbfs + 60) / 60, 0, 1) : 0,
                       fresh ? (double[])bands.Clone() : new double[BandCount], fresh ? rmsDbfs : -120,
                       fresh ? peakDbfs : -120, CaptureSource, volumePct, canVolume, status, muted);
        }
    }

    // The receiver's music_open lease owns capture. The companion keeps this
    // lightweight object but releases WASAPI and its PCM buffers when closed.
    public void SetActive(bool enabled)
    {
        if (disposed)
            return;
        active = enabled;
        if (!enabled)
            lock (gate) requestedVolume = -1;
    }

    // Volume changes apply only to the locally configured application.
    public bool SetVolume(double pct)
    {
        if (!double.IsFinite(pct))
            return false;
        lock (gate)
        {
            if (disposed || !active || !canVolume)
                return false;
            requestedVolume = Math.Clamp(pct, 0, 100);
            return true;
        }
    }

    void Work()
    {
        var input = new double[WindowSize];
        var real = new double[WindowSize];
        var imaginary = new double[WindowSize];
        var output = new double[BandCount];
        long nextEndpoint = 0, nextVolume = 0, processed = -1;
        try
        {
            enumerator = new MMDeviceEnumerator();
            while (!stop.IsSet)
            {
                if (!active)
                {
                    if (capture != null)
                        StopCapture();
                    lock (gate) status = "音乐应用未打开，音频采集已停止";
                    nextEndpoint = 0;
                    stop.Wait(100);
                    continue;
                }
                long now = Environment.TickCount64;
                if (captureFault || now >= nextEndpoint)
                {
                    nextEndpoint = now + 2000;
                    try
                    {
                        var current = enumerator.GetDefaultAudioEndpoint(DataFlow.Render, Role.Multimedia);
                        if (captureFault || capture == null || current.ID != deviceId)
                        {
                            StopCapture();
                            device = current;
                            deviceId = current.ID;
                            capture = new WasapiLoopbackCapture(device);
                            format = capture.WaveFormat;
                            if (format.Channels < 1 || format.Channels > 32 ||
                                !(format.Encoding == WaveFormatEncoding.IeeeFloat &&
                                      format.BitsPerSample == 32 ||
                                  format.Encoding == WaveFormatEncoding.Pcm &&
                                      (format.BitsPerSample == 16 || format.BitsPerSample == 24 ||
                                       format.BitsPerSample == 32)))
                                throw new NotSupportedException("Unsupported endpoint sample format");
                            lock (gate)
                            {
                                sampleRate = format.SampleRate;
                                Array.Clear(ring);
                                Array.Clear(bands);
                                writeIndex = filled = 0;
                                samplesSeen = 0;
                                lastSamplesAt = 0;
                            }
                            processed = -1;
                            captureFault = false;
                            capture.DataAvailable += OnData;
                            capture.RecordingStopped += OnStopped;
                            capture.StartRecording();
                            lock (gate)
                            {
                                available = true;
                                status = "系统输出频谱 · 不保存音频";
                            }
                        }
                        else
                            current.Dispose();
                    }
                    catch
                    {
                        StopCapture();
                        lock (gate)
                        {
                            available = false;
                            status = "电脑音频输出暂不可用，正在重试";
                        }
                    }
                }

                long generation;
                int rate;
                lock (gate)
                {
                    generation = samplesSeen;
                    rate = sampleRate;
                    if (filled >= WindowSize && generation != processed)
                        for (int i = 0; i < WindowSize; i++)
                            input[i] = ring[(writeIndex + i) % WindowSize];
                    else
                        generation = processed;
                }
                if (generation != processed)
                {
                    Analyze(input, rate, real, imaginary, output, out double rms, out double peak);
                    lock (gate)
                    {
                        rmsDbfs = rms;
                        peakDbfs = peak;
                        Array.Copy(output, bands, BandCount);
                    }
                    processed = generation;
                }
                double command;
                lock (gate)
                {
                    command = requestedVolume;
                    requestedVolume = -1;
                }
                if (volumeProcess != null && (now >= nextVolume || command >= 0))
                {
                    nextVolume = now + 1000;
                    UpdateAppVolume(command);
                }
                stop.Wait(100);
            }
        }
        catch
        {
            lock (gate)
            {
                available = false;
                status = "Windows音频接口不可用";
            }
        }
        finally
        {
            StopCapture();
            enumerator?.Dispose();
            enumerator = null;
            Array.Clear(input);
            Array.Clear(real);
            Array.Clear(imaginary);
            lock (gate)
            {
                Array.Clear(ring);
                Array.Clear(bands);
                available = canVolume = false;
                volumePct = null;
            }
        }
    }

    void StopCapture()
    {
        var old = capture;
        capture = null;
        if (old != null)
        {
            old.DataAvailable -= OnData;
            old.RecordingStopped -= OnStopped;
            try
            {
                old.StopRecording();
                old.Dispose();
            }
            catch
            {
            }
        }
        try
        {
            device?.AudioSessionManager.Dispose();
        }
        catch
        {
        }
        try
        {
            device?.Dispose();
        }
        catch
        {
        }
        device = null;
        deviceId = "";
        format = null;
        captureFault = false;
        lock (gate)
        {
            available = false;
            canVolume = false;
            volumePct = null;
            muted = null;
            requestedVolume = -1;
            Array.Clear(ring);
            Array.Clear(bands);
            filled = writeIndex = 0;
            lastSamplesAt = 0;
            rmsDbfs = peakDbfs = -120;
        }
    }

    void OnStopped(object? sender, StoppedEventArgs e)
    {
        if (ReferenceEquals(sender, capture))
            captureFault = true;
    }

    static double Decode(byte[] data, int at, WaveFormat f)
    {
        if (f.Encoding == WaveFormatEncoding.IeeeFloat)
        {
            float value = BitConverter.ToSingle(data, at);
            return float.IsFinite(value) ? Math.Clamp(value, -1, 1) : 0;
        }
        if (f.BitsPerSample == 16)
            return BitConverter.ToInt16(data, at) / 32768.0;
        if (f.BitsPerSample == 32)
            return BitConverter.ToInt32(data, at) / 2147483648.0;
        int value24 = data[at] | data[at + 1] << 8 | data[at + 2] << 16;
        if ((value24 & 0x800000) != 0)
            value24 |= unchecked((int)0xff000000);
        return value24 / 8388608.0;
    }

    void OnData(object? sender, WaveInEventArgs e)
    {
        var f = format;
        if (disposed || !active || f == null || e.BytesRecorded < f.BlockAlign)
            return;
        int count = Math.Min(e.BytesRecorded, e.Buffer.Length) / f.BlockAlign;
        int width = f.BitsPerSample / 8, channel = 0;
        // Pick the strongest real channel, avoiding cancellation of anti-phase
        // stereo content. This is explicitly a system-output visualizer.
        double best = -1;
        for (int c = 0; c < f.Channels; c++)
        {
            double energy = 0;
            for (int n = 0; n < count; n += 4)
            {
                double x = Decode(e.Buffer, n * f.BlockAlign + c * width, f);
                energy += x * x;
            }
            if (energy > best)
            {
                best = energy;
                channel = c;
            }
        }
        lock (gate)
        {
            if (disposed || !active || !ReferenceEquals(sender, capture))
                return;
            for (int n = 0; n < count; n++)
            {
                ring[writeIndex] = (float)Decode(e.Buffer, n * f.BlockAlign + channel * width, f);
                writeIndex = (writeIndex + 1) % WindowSize;
            }
            filled = Math.Min(WindowSize, filled + count);
            samplesSeen += count;
            lastSamplesAt = Environment.TickCount64;
        }
    }

    void UpdateAppVolume(double command)
    {
        double? found = null;
        int matches = 0;
        bool allMuted = true;
        try
        {
            var ids = new HashSet<uint>();
            foreach (var process in Process.GetProcessesByName(volumeProcess))
                using (process) ids.Add((uint)process.Id);
            if (device != null && ids.Count > 0)
            {
                var manager = device.AudioSessionManager;
                manager.RefreshSessions();
                var sessions = manager.Sessions;
                for (int i = 0; i < sessions.Count; i++)
                {
                    using var session = sessions[i];
                    if (!ids.Contains(session.GetProcessID))
                        continue;
                    var volume = session.SimpleAudioVolume;
                    if (active && command >= 0)
                        volume.Volume = (float)(Math.Clamp(command, 0, 100) / 100);
                    found = Math.Max(found ?? 0, volume.Volume * 100);
                    allMuted &= volume.Mute;
                    matches++;
                }
            }
        }
        catch
        {
            found = null;
            matches = 0;
        }
        lock (gate)
        {
            volumePct = found;
            canVolume = matches > 0;
            muted = matches > 0 ? allMuted : null;
        }
    }

    static double Db(double amplitude) => amplitude > 0.000001? Math.Max(-120, 20 * Math.Log10(amplitude))
        : -120;

    static void Analyze(double[] input, int rate, double[] real, double[] imaginary, double[] spectrum,
                        out double rms, out double peak)
    {
        double mean = 0, power = 0, maximum = 0;
        for (int i = 0; i < WindowSize; i++)
            mean += input[i];
        mean /= WindowSize;
        for (int i = 0; i < WindowSize; i++)
        {
            double x = input[i] - mean;
            power += x * x;
            maximum = Math.Max(maximum, Math.Abs(x));
            real[i] = x * (0.5 - 0.5 * Math.Cos(2 * Math.PI * i / (WindowSize - 1)));
            imaginary[i] = 0;
        }
        rms = Db(Math.Sqrt(power / WindowSize));
        peak = Db(maximum);
        for (int i = 1, j = 0; i < WindowSize; i++)
        {
            int bit = WindowSize >> 1;
            for (; (j & bit) != 0; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
            {
                (real[i], real[j]) = (real[j], real[i]);
                (imaginary[i], imaginary[j]) = (imaginary[j], imaginary[i]);
            }
        }
        for (int size = 2; size <= WindowSize; size <<= 1)
        {
            double angle = -2 * Math.PI / size, wr0 = Math.Cos(angle), wi0 = Math.Sin(angle);
            for (int start = 0; start < WindowSize; start += size)
            {
                double wr = 1, wi = 0;
                for (int i = 0; i < size / 2; i++)
                {
                    int a = start + i, b = a + size / 2;
                    double r = real[b] * wr - imaginary[b] * wi, v = real[b] * wi + imaginary[b] * wr;
                    real[b] = real[a] - r;
                    imaginary[b] = imaginary[a] - v;
                    real[a] += r;
                    imaginary[a] += v;
                    double next = wr * wr0 - wi * wi0;
                    wi = wr * wi0 + wi * wr0;
                    wr = next;
                }
            }
        }
        double upper = Math.Min(16000, rate * 0.48);
        for (int band = 0; band < BandCount; band++)
        {
            int low = Math.Clamp(
                (int)Math.Floor(50 * Math.Pow(upper / 50, (double)band / BandCount) * WindowSize / rate), 1,
                WindowSize / 2 - 1);
            int high = Math.Clamp((int)Math.Ceiling(50 * Math.Pow(upper / 50, (double)(band + 1) / BandCount) *
                                                    WindowSize / rate),
                                  low + 1, WindowSize / 2);
            double strongest = 0;
            for (int i = low; i < high; i++)
                strongest = Math.Max(strongest, Math.Sqrt(real[i] * real[i] + imaginary[i] * imaginary[i]) * 4 /
                                                    WindowSize);
            spectrum[band] = Math.Clamp((Db(strongest) + 70) / 70, 0, 1);
        }
    }

    public static AudioDspTest SelfTest()
    {
        var input = new double[WindowSize];
        var real = new double[WindowSize];
        var imaginary = new double[WindowSize];
        var output = new double[BandCount];
        Analyze(input, 48000, real, imaginary, output, out double silenceRms, out _);
        bool silence = silenceRms == -120 && output.All(x => x == 0);
        // Bin-exact 937.5Hz at half scale, expected RMS -9.03dBFS.
        for (int i = 0; i < WindowSize; i++)
            input[i] = Math.Sin(2 * Math.PI * 40 * i / WindowSize) * 0.5;
        Analyze(input, 48000, real, imaginary, output, out double rms, out _);
        int strongest = Array.IndexOf(output, output.Max());
        return new(silence && Math.Abs(rms + 9.03089987) < 0.01 && strongest >= 11 && strongest <= 13 &&
                       output.All(x => x is >= 0 and <= 1),
                   silence, rms, strongest);
    }

    public void Dispose()
    {
        if (disposed)
            return;
        disposed = true;
        stop.Set();
        if (worker.Join(3000))
            stop.Dispose();
    }
}
