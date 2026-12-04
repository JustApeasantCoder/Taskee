using System.Runtime.InteropServices;
using System.Text.RegularExpressions;

namespace Taskee.Core;

// Native Windows readings that need no driver and no administrator access:
// D3DKMT adapter data, the GPU performance counters and the ACPI thermal zones.
public sealed class WindowsSensors : IDisposable
{
    public const string Source = "Windows";
    private sealed record Adapter(uint Handle,string Luid,string Name);
    private static readonly Regex EngineName = new(@"luid_(0x[0-9a-f]+_0x[0-9a-f]+)_phys_(\d+)_eng_(\d+)",RegexOptions.IgnoreCase|RegexOptions.CultureInvariant);
    private static readonly Regex AdapterName = new(@"luid_(0x[0-9a-f]+_0x[0-9a-f]+)_phys_\d+",RegexOptions.IgnoreCase|RegexOptions.CultureInvariant);
    private readonly List<Adapter> adapters = [];
    private long nextScan;
    private IntPtr query, engine, dedicated, shared, zonePrecise, zone;

    public WindowsSensors()
    {
        try {
            if(PdhOpenQueryW(null,IntPtr.Zero,out query) != 0) { query = IntPtr.Zero; return; }
            engine = Counter(@"\GPU Engine(*)\Utilization Percentage");
            dedicated = Counter(@"\GPU Adapter Memory(*)\Dedicated Usage");
            shared = Counter(@"\GPU Adapter Memory(*)\Shared Usage");
            zonePrecise = Counter(@"\Thermal Zone Information(*)\High Precision Temperature");
            zone = Counter(@"\Thermal Zone Information(*)\Temperature");
            // Rate counters need a first sample before they give a value.
            PdhCollectQueryData(query);
        } catch(Exception) { query = IntPtr.Zero; }
    }
    private IntPtr Counter(string path) => PdhAddEnglishCounterW(query,path,IntPtr.Zero,out var counter) == 0 ? counter : IntPtr.Zero;

    public void Read(SensorFrame frame)
    {
        if(Environment.TickCount64 >= nextScan) ScanAdapters();
        bool collected = query != IntPtr.Zero && PdhCollectQueryData(query) == 0;
        var usage = collected ? EngineUsage(Values(engine)) : [];
        var dedicatedBytes = collected ? AdapterTotals(Values(dedicated)) : [];
        var sharedBytes = collected ? AdapterTotals(Values(shared)) : [];
        var seen = new Dictionary<string,int>(StringComparer.OrdinalIgnoreCase);
        var devices = Match(frame.Devices);
        foreach(var adapter in adapters) {
            if(!devices.TryGetValue(adapter,out var device)) { device = new("windows:gpu:" + adapter.Luid,adapter.Name,"GPU"); frame.Devices.Add(device); }
            int number = seen[adapter.Name] = seen.GetValueOrDefault(adapter.Name) + 1;
            // The ID uses the name, not the LUID, because the LUID changes after a restart.
            string prefix = "windows:" + adapter.Name + "#" + number + ":";
            void Put(string key,string name,string type,string unit,double value)
                => frame.Sensors.Add(new(prefix + key,device.Id,device.Name,"GPU",name,type,SensorKinds.Classify("GPU",type,name),unit,value,Source));
            var perf = new PerfData();
            if(Query(adapter.Handle,AdapterPerfData,ref perf)) {
                if(perf.Temperature > 0) Put("temperature","GPU Temperature","Temperature","°C",perf.Temperature / 10.0);
                if(perf.FanRpm > 0) Put("fan","GPU Fan","Fan","RPM",perf.FanRpm);
                if(perf.Power > 0) Put("power-limit","GPU Power Limit Use","Load","%",perf.Power / 10.0);
            }
            if(usage.TryGetValue(adapter.Luid,out double load)) Put("usage","GPU Usage","Load","%",load);
            if(dedicatedBytes.TryGetValue(adapter.Luid,out double bytes)) Put("dedicated","GPU Memory Used","SmallData","MB",bytes / 1048576);
            if(sharedBytes.TryGetValue(adapter.Luid,out double sharedUse)) Put("shared","GPU Shared Memory","SmallData","MB",sharedUse / 1048576);
        }
        if(!collected) return;
        var zones = Values(zonePrecise).Select(z => (z.Instance,Celsius: z.Value / 10 - 273.15)).ToList();
        if(zones.Count == 0) zones = Values(zone).Select(z => (z.Instance,Celsius: z.Value - 273.15)).ToList();
        string cpuName = frame.Devices.FirstOrDefault(d => d.Id == "cpu")?.Name ?? "CPU";
        foreach(var (instance,celsius) in zones)
            if(celsius is > 0 and < 125) frame.Sensors.Add(new("windows:acpi:" + instance,"cpu",cpuName,"CPU","ACPI thermal zone " + instance.TrimStart('\\'),"Temperature","cpu.acpi","°C",celsius,Source));
    }

    // Gives each adapter at most one existing GPU device, and each device at most one adapter.
    // Exact names match first, so that "RTX 4090" never takes the device of an "RTX 4090 D".
    private Dictionary<Adapter,DeviceInfo> Match(IEnumerable<DeviceInfo> existing)
    {
        var free = existing.Where(d => d.Group == "GPU").ToList();
        var result = new Dictionary<Adapter,DeviceInfo>();
        foreach(bool exact in new[] { true,false })
            foreach(var adapter in adapters.Where(a => !result.ContainsKey(a))) {
                var device = free.FirstOrDefault(d => exact ? d.Name.Equals(adapter.Name,StringComparison.OrdinalIgnoreCase)
                    : d.Name.Contains(adapter.Name,StringComparison.OrdinalIgnoreCase) || adapter.Name.Contains(d.Name,StringComparison.OrdinalIgnoreCase));
                if(device != null) { result[adapter] = device; free.Remove(device); }
            }
        return result;
    }

    // Task Manager shows the busiest engine: the sum of all processes on one engine, then the maximum of all engines.
    public static Dictionary<string,double> EngineUsage(IEnumerable<(string Instance,double Value)> values)
    {
        var engines = new Dictionary<(string Luid,string Physical,string Engine),double>();
        foreach(var (instance,value) in values) {
            var match = EngineName.Match(instance);
            if(!match.Success) continue;
            var key = (match.Groups[1].Value.ToLowerInvariant(),match.Groups[2].Value,match.Groups[3].Value);
            engines[key] = engines.GetValueOrDefault(key) + value;
        }
        return engines.GroupBy(e => e.Key.Luid).ToDictionary(g => g.Key,g => Math.Clamp(g.Max(e => e.Value),0,100));
    }
    public static Dictionary<string,double> AdapterTotals(IEnumerable<(string Instance,double Value)> values)
    {
        var totals = new Dictionary<string,double>();
        foreach(var (instance,value) in values) {
            var match = AdapterName.Match(instance);
            if(match.Success) { string luid = match.Groups[1].Value.ToLowerInvariant(); totals[luid] = totals.GetValueOrDefault(luid) + value; }
        }
        return totals;
    }

    private List<(string Instance,double Value)> Values(IntPtr counter)
    {
        var list = new List<(string,double)>();
        if(counter == IntPtr.Zero) return list;
        uint size = 0;
        if(PdhGetFormattedCounterArrayW(counter,Format,ref size,out _,IntPtr.Zero) != MoreData || size == 0) return list;
        IntPtr buffer = Marshal.AllocHGlobal((int)size);
        try {
            if(PdhGetFormattedCounterArrayW(counter,Format,ref size,out uint count,buffer) != 0) return list;
            int stride = Marshal.SizeOf<CounterItem>();
            for(int i = 0; i < count; i++) {
                var item = Marshal.PtrToStructure<CounterItem>(buffer + i * stride);
                if(item.Value.Status > 1) continue; // Only PDH_CSTATUS_VALID_DATA and PDH_CSTATUS_NEW_DATA.
                string? name = Marshal.PtrToStringUni(item.Name);
                if(name != null && double.IsFinite(item.Value.Value)) list.Add((name,item.Value.Value));
            }
        } finally { Marshal.FreeHGlobal(buffer); }
        return list;
    }

    private void ScanAdapters()
    {
        nextScan = Environment.TickCount64 + 60000;
        CloseAdapters();
        try {
            var list = new EnumAdapters2();
            if(D3DKMTEnumAdapters2(ref list) != 0 || list.Count == 0) return;
            int size = Marshal.SizeOf<AdapterInfo>();
            list.Adapters = Marshal.AllocHGlobal(size * (int)list.Count);
            try {
                if(D3DKMTEnumAdapters2(ref list) != 0) return;
                for(int i = 0; i < list.Count; i++) {
                    var info = Marshal.PtrToStructure<AdapterInfo>(list.Adapters + i * size);
                    var type = new AdapterTypeData();
                    var registry = new RegistryInfo { AdapterString = "",BiosString = "",DacType = "",ChipType = "" };
                    bool typed = Query(info.Handle,AdapterType,ref type);
                    string name = Query(info.Handle,AdapterRegistryInfo,ref registry) ? registry.AdapterString.Trim() : "";
                    bool render = !typed || (type.Value & 1) != 0, software = typed && (type.Value & 4) != 0;
                    if(!render || software || name.Length == 0 || name.StartsWith("Microsoft Basic",StringComparison.OrdinalIgnoreCase)) { Close(info.Handle); continue; }
                    adapters.Add(new(info.Handle,$"0x{(uint)info.LuidHigh:x8}_0x{info.LuidLow:x8}",name));
                }
            } finally { Marshal.FreeHGlobal(list.Adapters); }
        } catch(Exception) { CloseAdapters(); } // The D3DKMT entry points are missing on very old systems.
    }
    private static bool Query<T>(uint handle,int type,ref T data) where T : struct
    {
        int size = Marshal.SizeOf<T>();
        IntPtr buffer = Marshal.AllocHGlobal(size);
        try {
            Marshal.StructureToPtr(data,buffer,false);
            var request = new QueryAdapterInfo { Adapter = handle,Type = type,Data = buffer,Size = (uint)size };
            if(D3DKMTQueryAdapterInfo(ref request) != 0) return false;
            data = Marshal.PtrToStructure<T>(buffer);
            return true;
        } catch(Exception) { return false; }
        finally { Marshal.FreeHGlobal(buffer); }
    }
    private static void Close(uint handle) { var close = new CloseAdapterData { Handle = handle }; try { D3DKMTCloseAdapter(ref close); } catch(Exception) { } }
    private void CloseAdapters() { foreach(var adapter in adapters) Close(adapter.Handle); adapters.Clear(); }
    public void Dispose()
    {
        CloseAdapters();
        if(query != IntPtr.Zero) { PdhCloseQuery(query); query = IntPtr.Zero; }
    }

    private const uint Format = 0x200 | 0x8000; // PDH_FMT_DOUBLE | PDH_FMT_NOCAP100
    private const uint MoreData = 0x800007D2;    // PDH_MORE_DATA
    private const int AdapterRegistryInfo = 8, AdapterType = 15, AdapterPerfData = 62; // KMTQUERYADAPTERINFOTYPE
    [StructLayout(LayoutKind.Sequential)] private struct FormattedValue { public uint Status; public double Value; }
    [StructLayout(LayoutKind.Sequential)] private struct CounterItem { public IntPtr Name; public FormattedValue Value; }
    [StructLayout(LayoutKind.Sequential)] private struct AdapterInfo { public uint Handle; public uint LuidLow; public int LuidHigh; public uint Sources; public int PreciseRegions; }
    [StructLayout(LayoutKind.Sequential)] private struct EnumAdapters2 { public uint Count; public IntPtr Adapters; }
    [StructLayout(LayoutKind.Sequential)] private struct QueryAdapterInfo { public uint Adapter; public int Type; public IntPtr Data; public uint Size; }
    [StructLayout(LayoutKind.Sequential)] private struct CloseAdapterData { public uint Handle; }
    [StructLayout(LayoutKind.Sequential)] private struct AdapterTypeData { public uint Value; }
    [StructLayout(LayoutKind.Sequential,CharSet = CharSet.Unicode)] private struct RegistryInfo
    {
        [MarshalAs(UnmanagedType.ByValTStr,SizeConst = 260)] public string AdapterString;
        [MarshalAs(UnmanagedType.ByValTStr,SizeConst = 260)] public string BiosString;
        [MarshalAs(UnmanagedType.ByValTStr,SizeConst = 260)] public string DacType;
        [MarshalAs(UnmanagedType.ByValTStr,SizeConst = 260)] public string ChipType;
    }
    // D3DKMT_ADAPTER_PERFDATA: temperature in deci-Celsius, power in tenths of a percent of the power limit.
    [StructLayout(LayoutKind.Sequential)] private struct PerfData
    {
        public uint PhysicalAdapterIndex;
        public ulong MemoryFrequency, MaxMemoryFrequency, MaxMemoryFrequencyOverclock, MemoryBandwidth, PcieBandwidth;
        public uint FanRpm, Power, Temperature;
        public byte PowerStateOverride;
    }
    [DllImport("pdh.dll",CharSet = CharSet.Unicode)] private static extern uint PdhOpenQueryW(string? source,IntPtr user,out IntPtr query);
    [DllImport("pdh.dll",CharSet = CharSet.Unicode)] private static extern uint PdhAddEnglishCounterW(IntPtr query,string path,IntPtr user,out IntPtr counter);
    [DllImport("pdh.dll")] private static extern uint PdhCollectQueryData(IntPtr query);
    [DllImport("pdh.dll",CharSet = CharSet.Unicode)] private static extern uint PdhGetFormattedCounterArrayW(IntPtr counter,uint format,ref uint bufferSize,out uint itemCount,IntPtr buffer);
    [DllImport("pdh.dll")] private static extern uint PdhCloseQuery(IntPtr query);
    [DllImport("gdi32.dll")] private static extern int D3DKMTEnumAdapters2(ref EnumAdapters2 data);
    [DllImport("gdi32.dll")] private static extern int D3DKMTQueryAdapterInfo(ref QueryAdapterInfo data);
    [DllImport("gdi32.dll")] private static extern int D3DKMTCloseAdapter(ref CloseAdapterData data);
}
