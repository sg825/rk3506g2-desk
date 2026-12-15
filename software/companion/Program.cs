using System.Globalization;
using System.Text;
using System.Text.Json;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.Rfcomm;
using Windows.Networking.Sockets;
using Windows.Storage.Streams;

static class Program
{
    static volatile string status = "正在初始化";
    static long sequence;

    static bool ParseAddress(string? address, out ulong value)
    {
        value = 0;
        var parts = address?.Split(':');
        return parts is { Length: 6 } && parts.All(p => p.Length == 2 && p.All(Uri.IsHexDigit)) &&
               ulong.TryParse(string.Concat(parts), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out value) &&
               value != 0;
    }

    [STAThread]
    static int Main(string[] args)
    {
        if (args is ["--self-test"])
        {
            // Exercise signal processing and framing without accessing devices.
            var frame = Encode(new() { ["v"] = 1, ["pc_name"] = "PC" });
            using var doc = JsonDocument.Parse(frame);
            var media = new MediaSource();
            media.SetActive(true);
            if (!media.MusicActive) return 1;
            media.Reset();
            return !media.MusicActive && AudioReactive.SelfTest().Passed &&
                   ParseAddress(string.Join(":", Enumerable.Repeat("AB", 6)), out _) &&
                   !ParseAddress("", out _) && !ParseAddress("invalid", out _) &&
                   frame[^1] == '\n' && doc.RootElement.GetProperty("v").GetInt32() == 1 ? 0 : 1;
        }
        if (args.Length != 0) return 2;
        if (!ParseAddress(Environment.GetEnvironmentVariable("HWORB_BOARD_ADDRESS"), out var address) ||
            !Guid.TryParseExact(Environment.GetEnvironmentVariable("HWORB_SERVICE_UUID"), "D", out var service) ||
            service == Guid.Empty)
        {
            MessageBox.Show("请先设置 HWORB_BOARD_ADDRESS 和 HWORB_SERVICE_UUID。", "HW ORB");
            return 2;
        }

        using var single = new Mutex(true, "Local\\HWOrbLinkCompanion", out bool first);
        if (!first) return 0;
        ApplicationConfiguration.Initialize();
        using var tray = new Tray(address, service);
        Application.Run(tray);
        return 0;
    }

    static byte[] Encode(Dictionary<string, object?> packet)
    {
        byte[] frame = Encoding.UTF8.GetBytes(JsonSerializer.Serialize(packet) + "\n");
        if (frame.Length > 16000) throw new IOException("Packet exceeds frame size");
        return frame;
    }

    static async Task Run(ulong address, Guid serviceId, CancellationToken token)
    {
        var media = new MediaSource();
        using var sensors = new Sensors();
        using var audio = Environment.GetEnvironmentVariable("HWORB_AUDIO") == "1"
            ? new AudioReactive(Environment.GetEnvironmentVariable("HWORB_VOLUME_APP")) : null;
        while (!token.IsCancellationRequested)
        {
            try
            {
                status = "正在连接蓝牙显示器";
                var timeout = TimeSpan.FromSeconds(15);
                using var device = await BluetoothDevice.FromBluetoothAddressAsync(address).AsTask(token).WaitAsync(timeout);
                if (device == null || !device.DeviceInformation.Pairing.IsPaired)
                {
                    status = "请在系统蓝牙设置中配对";
                    await Task.Delay(5000, token);
                    continue;
                }
                var result = await device.GetRfcommServicesForIdAsync(RfcommServiceId.FromUuid(serviceId),
                    BluetoothCacheMode.Uncached).AsTask(token).WaitAsync(timeout);
                if (result.Error != BluetoothError.Success || result.Services.Count == 0) throw new IOException();
                using var service = result.Services[0];
                using var socket = new StreamSocket();
                await socket.ConnectAsync(service.ConnectionHostName, service.ConnectionServiceName,
                    SocketProtectionLevel.BluetoothEncryptionWithAuthentication).AsTask(token).WaitAsync(timeout);
                using var link = CancellationTokenSource.CreateLinkedTokenSource(token);
                using var writer = new DataWriter(socket.OutputStream);
                var receiver = Receive(socket, media, audio, link.Token);
                status = "蓝牙已连接";
                try
                {
                    long nextSensor = 0;
                    Dictionary<string, object?> counters = new();
                    while (!token.IsCancellationRequested)
                    {
                        if (receiver.IsCompleted) { await receiver; break; }
                        long tick = Environment.TickCount64;
                        if (tick >= nextSensor) { counters = sensors.Read(); nextSensor = tick + 1000; }
                        var packet = new Dictionary<string, object?>(counters) {
                            ["v"] = 1, ["seq"] = ++sequence, ["pc_name"] = "PC"
                        };
                        audio?.SetActive(media.MusicActive);
                        var state = await media.Read(token);
                        if (media.MusicActive && audio != null)
                        {
                            var sound = audio.Sample();
                            state["audio_available"] = sound.Available;
                            state["audio_level"] = Math.Round(sound.Level, 4);
                            state["audio_bands"] = sound.Bands.Select(x => Math.Round(x, 4)).ToArray();
                            state["audio_source"] = "System output";
                            state["volume_pct"] = sound.VolumePct;
                            state["can_volume"] = sound.CanVolume;
                        }
                        packet["media"] = state;
                        writer.WriteBytes(Encode(packet));
                        await writer.StoreAsync().AsTask(token).WaitAsync(TimeSpan.FromSeconds(5));
                        int interval = media.MusicActive ? 100 : 1000;
                        await Task.Delay(Math.Max(1, interval - (int)(Environment.TickCount64 - tick)), token);
                    }
                }
                finally
                {
                    link.Cancel();
                    audio?.SetActive(false);
                    socket.Dispose();
                    try { await receiver; } catch { }
                    media.Reset();
                }
            }
            catch (OperationCanceledException) when (token.IsCancellationRequested) { return; }
            catch
            {
                status = "连接中断，请检查配对与板端服务";
                await Task.Delay(5000, token);
            }
        }
    }

    static async Task Receive(StreamSocket socket, MediaSource media, AudioReactive? audio, CancellationToken token)
    {
        using var reader = new DataReader(socket.InputStream) { InputStreamOptions = InputStreamOptions.Partial };
        var line = new StringBuilder();
        while (!token.IsCancellationRequested)
        {
            uint n = await reader.LoadAsync(512).AsTask(token);
            if (n == 0) throw new IOException();
            var bytes = new byte[n];
            reader.ReadBytes(bytes);
            foreach (byte b in bytes)
            {
                if (b != '\n')
                {
                    if (line.Length >= 512 || b > 127) throw new IOException();
                    line.Append((char)b);
                    continue;
                }
                using var doc = JsonDocument.Parse(line.ToString());
                line.Clear();
                var root = doc.RootElement;
                string action = root.GetProperty("action").GetString() ?? "";
                if (action is "music_open" or "music_close")
                {
                    media.SetActive(action == "music_open");
                    audio?.SetActive(media.MusicActive);
                }
                else if (action == "volume" && media.MusicActive && audio != null &&
                         root.TryGetProperty("volume_pct", out var volume) &&
                         volume.TryGetInt32(out int pct) && pct is >= 0 and <= 100)
                {
                    audio.SetVolume(pct);
                }
                else if (action is "play_pause" or "next" or "previous" or "seek")
                {
                    long? position = root.TryGetProperty("position_ms", out var pos) && pos.TryGetInt64(out long ms) ? ms : null;
                    string? track = root.TryGetProperty("track_id", out var id) ? id.GetString() : null;
                    await media.Command(action, position, track, token);
                }
            }
        }
    }

    sealed class Tray : ApplicationContext
    {
        readonly NotifyIcon icon;
        readonly ContextMenuStrip menu = new();
        readonly System.Windows.Forms.Timer timer = new() { Interval = 1000 };
        readonly CancellationTokenSource stop = new();
        readonly Task worker;
        public Tray(ulong address, Guid service)
        {
            menu.Items.Add("连接状态", null, (_, _) => MessageBox.Show(status, "HW ORB"));
            menu.Items.Add("退出", null, (_, _) => ExitThread());
            icon = new NotifyIcon {
                Icon = SystemIcons.Information, Text = "HW ORB 蓝牙伴侣",
                Visible = true, ContextMenuStrip = menu
            };
            timer.Tick += (_, _) => icon.Text = "HW ORB · " + status;
            timer.Start();
            worker = Task.Run(() => Run(address, service, stop.Token));
        }

        protected override void ExitThreadCore()
        {
            stop.Cancel();
            timer.Dispose();
            icon.Dispose();
            menu.Dispose();
            try { worker.Wait(3000); } catch (AggregateException) { }
            if (worker.IsCompleted) stop.Dispose();
            base.ExitThreadCore();
        }
    }
}
