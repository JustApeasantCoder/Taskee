using System.Diagnostics;
using System.Text.Json;
using Taskee.Core;

internal static class LiveChannelChecks
{
    public static void Run(Action<bool,string> check)
    {
        using var channel=new SharedPanelChannel();
        string json=JsonSerializer.Serialize(new {version=1,timestamp=1000,value="cross-process ♥"});
        check(channel.TryPublish(json)&&channel.TryReadSnapshot(out string read,out long sequence)&&read==json&&sequence==1,"Shared memory preserves a complete UTF-8 snapshot");
        using var started=new ManualResetEventSlim();using var release=new ManualResetEventSlim();
        var held=Task.Run(()=> {using var mutex=Mutex.OpenExisting(channel.GateName);mutex.WaitOne();try {started.Set();release.Wait();}finally {mutex.ReleaseMutex();}});
        started.Wait();var timer=Stopwatch.StartNew();
        try {check(!channel.TryPublish(json)&&!channel.TryReadStatus(4660,out _)&&timer.ElapsedMilliseconds<100,"A peer holding the channel never blocks publication or status reads");}
        finally {release.Set();held.GetAwaiter().GetResult();}
        channel.TryReadSnapshot(out _,out long retained);
        check(retained==1,"Skipped publication leaves the previous complete snapshot unchanged");
        bool rejected=false;try {channel.TryPublish(new string('x',SharedPanelChannel.MaximumSnapshotBytes+1));}catch(InvalidDataException){rejected=true;}
        check(rejected,"Oversized snapshots cannot overwrite the shared memory layout");
        string native=Path.GetFullPath("build/Release/TaskeeSessionIoTests.exe");
        if(!File.Exists(native)) throw new FileNotFoundException("Build native checks before running shared-memory compatibility checks.",native);
        var start=new ProcessStartInfo(native) {UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
        start.ArgumentList.Add("--channel-probe");start.ArgumentList.Add(channel.Name);start.ArgumentList.Add(channel.GateName);
        using(var process=Process.Start(start)!) {
            if(!process.WaitForExit(5000)) {process.Kill();throw new Exception("Native channel probe timed out");}
            check(process.ExitCode==0,"Native process reads the managed channel with the same protocol and user permissions");
        }
        check(channel.TryReadStatus(4660,out string status)&&status=="Connected · primary ♥","Native UTF-8 status crosses back into the managed app");
        check(channel.TryReadStatus(4661,out _)&&channel.TryReadStatus(4662,out _)&&channel.TryReadStatus(0,out string common)&&common=="Ready","Three monitor statuses and global status remain independent");
        check(channel.TryPublish("{}")&&channel.TryReadSnapshot(out read,out sequence)&&read=="{}"&&sequence==2,"Shorter updates do not retain bytes from an earlier snapshot");
        check(new SensorOptions(1,false).Validated()==new SensorOptions(500,false)&&new SensorOptions(99999,true).Validated()==new SensorOptions(5000,true),"Live sensor options retain bridge choices and bound refresh intervals");
    }
}
