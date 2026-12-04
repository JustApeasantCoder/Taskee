using System.IO.Pipes;

namespace Taskee.App;
// Standard: unelevated helper. Prompt: elevated through UAC. Task: elevated through the scheduled task, without a prompt.
internal enum HelperAccess { Standard, Prompt, Task }
internal sealed class SensorService : IDisposable
{
    public static readonly JsonSerializerOptions WireJson=new() { PropertyNamingPolicy=JsonNamingPolicy.CamelCase };
    private CancellationTokenSource? cancellation;
    private Process? helper;
    private readonly object gate=new();
    private string options=JsonSerializer.Serialize(new SensorOptions(),WireJson);
    public event Action<SensorFrame>? Frame;
    public event Action<string>? Status;
    public void Configure(AppConfig config)=>Volatile.Write(ref options,JsonSerializer.Serialize(new SensorOptions(config.RefreshMs,config.AfterburnerBridge,config.StorageSensors,config.ControllerSensors).Validated(),WireJson));
    public HelperAccess Access { get; private set; }
    public void Start(HelperAccess access=HelperAccess.Standard)
    {
        Stop();
        var source=new CancellationTokenSource(); cancellation=source;
        _=Task.Run(()=>Run(access,source.Token));
    }
    private async Task Run(HelperAccess access,CancellationToken token)
    {
        bool first=true;
        while(!token.IsCancellationRequested) {
            string name="Taskee.Sensors."+Guid.NewGuid().ToString("N");
            Process? launched=null;
            try {
                using var pipe=new NamedPipeServerStream(name,PipeDirection.InOut,1,PipeTransmissionMode.Byte,PipeOptions.Asynchronous|PipeOptions.CurrentUserOnly);
                // The task helper is not a child process: it stops by itself when this pipe closes or this process exits.
                if(access==HelperAccess.Task && !ElevatedHelper.Run(name,Environment.ProcessId)) { access=HelperAccess.Standard;Status?.Invoke("Elevated helper task unavailable; using standard access"); }
                Access=access;
                if(access!=HelperAccess.Task) {
                    bool elevated=access==HelperAccess.Prompt;
                    var start=new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute=elevated,CreateNoWindow=true,WindowStyle=ProcessWindowStyle.Hidden };
                    start.ArgumentList.Add("--sensor-helper");start.ArgumentList.Add("--pipe");start.ArgumentList.Add(name);start.ArgumentList.Add("--owner");start.ArgumentList.Add(Environment.ProcessId.ToString());
                    if(elevated) start.Verb="runas";
                    lock(gate) { if(token.IsCancellationRequested) return;launched=helper=Process.Start(start); }
                }
                using var connect=CancellationTokenSource.CreateLinkedTokenSource(token);connect.CancelAfter(15000);
                await pipe.WaitForConnectionAsync(connect.Token);
                using var reader=new StreamReader(pipe,Encoding.UTF8,false,65536,true);
                using var writer=new StreamWriter(pipe,new UTF8Encoding(false),1024,true) {AutoFlush=true};
                await writer.WriteLineAsync(Volatile.Read(ref options).AsMemory(),connect.Token);
                while(!token.IsCancellationRequested) {
                    using var timeout=CancellationTokenSource.CreateLinkedTokenSource(token);timeout.CancelAfter(20000);
                    string? line=await reader.ReadLineAsync(timeout.Token);
                    if(line==null) break;
                    if(line.Length>1_000_000) throw new InvalidDataException("Sensor frame too large");
                    var frame=JsonSerializer.Deserialize<SensorFrame>(line,WireJson);
                    if(frame!=null) Frame?.Invoke(frame);
                    // The helper receives only live sensor options, never a
                    // settings-file path or a per-sample disk read.
                    await writer.WriteLineAsync(Volatile.Read(ref options).AsMemory(),timeout.Token);
                }
            } catch(OperationCanceledException) { if(token.IsCancellationRequested) break;Status?.Invoke("Sensor helper timed out; restarting"); }
            catch(Exception ex) { Program.Log("Sensor connection: "+ex.Message); Status?.Invoke("Sensor helper: "+ex.Message);if(access==HelperAccess.Prompt&&first) return; }
            finally { KillOwned(launched); }
            // Never repeat a UAC prompt automatically after an elevated helper fails. The task needs no prompt, so it retries.
            if(access==HelperAccess.Prompt) access=HelperAccess.Standard;
            first=false;
            try { await Task.Delay(5000,token); } catch(OperationCanceledException) { break; }
        }
    }
    private void KillOwned(Process? expected=null) { lock(gate) { if(expected!=null&&helper!=expected) return;try { if(helper!=null&&!helper.HasExited) helper.Kill(); } catch { } helper?.Dispose();helper=null; } }
    private void Stop() { cancellation?.Cancel();cancellation?.Dispose();cancellation=null;KillOwned(); }
    public void Dispose()=>Stop();
}
