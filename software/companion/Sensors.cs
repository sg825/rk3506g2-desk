using System.Runtime.InteropServices;
using LibreHardwareMonitor.Hardware;

sealed class Sensors : IDisposable
{
    readonly Computer? computer;
    long idle, kernel, user;
    bool ready;
    public Sensors()
    {
        if (Environment.GetEnvironmentVariable("HWORB_EXTENDED_SENSORS") == "1")
        {
            computer = new() { IsCpuEnabled = true, IsGpuEnabled = true, IsMotherboardEnabled = true,
                               IsControllerEnabled = true };
            try
            {
                computer.Open();
            }
            catch
            {
                computer = null;
            }
        }
        SampleCpu();
    }
    [DllImport("kernel32.dll")]
    static extern bool GetSystemTimes(out long idle, out long kernel, out long user);
    [DllImport("kernel32.dll")]
    static extern bool GlobalMemoryStatusEx(ref Memory info);
    [StructLayout(LayoutKind.Sequential)]
    struct Memory
    {
        public uint Length, Load;
        public ulong Total, Available, PageTotal, PageAvailable, VirtualTotal, VirtualAvailable, Extended;
    }
    double? SampleCpu()
    {
        if (!GetSystemTimes(out var i, out var k, out var u))
            return null;
        var total = k - kernel + u - user;
        var value =
            ready && total > 0 ? Math.Clamp(100.0 * (total - (i - idle)) / total, 0, 100) : (double?)null;
        idle = i;
        kernel = k;
        user = u;
        ready = true;
        return value;
    }
    static int TempScore(string s, bool gpu)
    {
        s = s.ToLowerInvariant();
        if (s.Contains("distance") || s.Contains("memory") || s.Contains("junction"))
            return -1;
        if (gpu)
            return s.Contains("core") ? 100 : s.Contains("hot") ? 50 : 10;
        return s.Contains("package")                      ? 100
               : s.Contains("tctl") || s.Contains("tdie") ? 95
               : s.Contains("average")                    ? 80
               : s.Contains("max")                        ? 70
                                                          : 10;
    }
    static IEnumerable<IHardware> All(IHardware h)
    {
        yield return h;
        foreach (var sub in h.SubHardware)
            foreach (var x in All(sub))
                yield return x;
    }
    public Dictionary<string, object?> Read()
    {
        var result = new Dictionary<string, object?> { { "cpu_pct", SampleCpu() }, { "gpu_pct", null },
                                                       { "cpu_temp_c", null },     { "gpu_temp_c", null },
                                                       { "cpu_fan_rpm", null },    { "gpu_fan_rpm", null },
                                                       { "fan_rpm", null } };
        var mem = new Memory { Length = (uint)Marshal.SizeOf<Memory>() };
        if (GlobalMemoryStatusEx(ref mem))
        {
            result["ram_used_mb"] = (mem.Total - mem.Available) / 1048576.0;
            result["ram_total_mb"] = mem.Total / 1048576.0;
        }
        if (computer is null)
            return result;
        int cpuScore = -1, gpuScore = -1, gpuLoadScore = -1;
        try
        {
            foreach (var top in computer.Hardware)
                foreach (var h in All(top))
                {
                    h.Update();
                    bool gpu = h.HardwareType is HardwareType.GpuNvidia or HardwareType.GpuAmd or
                                   HardwareType.GpuIntel;
                    bool cpu = h.HardwareType == HardwareType.Cpu;
                    foreach (var s in h.Sensors)
                    {
                        if (s.Value is not float value || !float.IsFinite(value))
                            continue;
                        string name = s.Name.ToLowerInvariant();
                        if (s.SensorType == SensorType.Load && gpu)
                        {
                            int score = name == "gpu core" ? 100
                                        : name == "d3d 3d" ? 70
                                        : name == "core"   ? 80
                                                           : -1;
                            if (score > gpuLoadScore)
                            {
                                gpuLoadScore = score;
                                result["gpu_pct"] = Math.Clamp(value, 0, 100);
                            }
                        }
                        if (s.SensorType == SensorType.Temperature && value > -20 && value < 130)
                        {
                            int score = TempScore(name, gpu);
                            if (cpu && score > cpuScore)
                            {
                                cpuScore = score;
                                result["cpu_temp_c"] = value;
                            }
                            if (gpu && score > gpuScore)
                            {
                                gpuScore = score;
                                result["gpu_temp_c"] = value;
                            }
                            if (!gpu && !cpu && name.Contains("cpu") && cpuScore < 60)
                            {
                                cpuScore = 60;
                                result["cpu_temp_c"] = value;
                            }
                        }
                        if (s.SensorType == SensorType.Fan && value >= 0 && value < 30000)
                        {
                            if (gpu)
                                result["gpu_fan_rpm"] = value;
                            else if (cpu || name.Contains("cpu"))
                                result["cpu_fan_rpm"] = value;
                            result["fan_rpm"] ??= value;
                        }
                    }
                }
        }
        catch
        { /* Keep basic counters available even if an optional sensor fails. */
        }
        return result;
    }
    public void Dispose()
    {
        computer?.Close();
    }
}
