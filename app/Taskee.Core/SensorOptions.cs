namespace Taskee.Core;

public sealed record SensorOptions(int RefreshMs=1000,bool AfterburnerBridge=true,bool StorageSensors=false,bool ControllerSensors=false)
{
    public SensorOptions Validated()=>this with {RefreshMs=Math.Clamp(RefreshMs,500,5000)};
}
