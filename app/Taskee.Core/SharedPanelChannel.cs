using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace Taskee.Core;

// Must match src/panel_channel.h. Each operation tries the gate once; an
// interrupted peer cannot make the app or an Explorer dispatcher wait.
public sealed class SharedPanelChannel : IDisposable
{
    public const int Capacity=1048576, MaximumSnapshotBytes=262144;
    private const int SnapshotOffset=64, PayloadOffset=96, StatusOffset=327680, StatusStride=8192, StatusBytes=4096;
    private const int Magic=0x5441534b;
    private readonly SafeFileHandle mapping,gate;
    private IntPtr view;
    public string Name {get;}=@"Local\Taskee.Panel.Data."+Guid.NewGuid().ToString("N");
    public string GateName {get;}=@"Local\Taskee.Panel.Gate."+Guid.NewGuid().ToString("N");

    public SharedPanelChannel()
    {
        using var identity=WindowsIdentity.GetCurrent();string sid=identity.User!.Value;
        if(!ConvertStringSecurityDescriptorToSecurityDescriptor($"D:P(A;;GA;;;SY)(A;;GA;;;{sid})",1,out var security,out _)) throw new Win32Exception();
        try {
            var attributes=new SecurityAttributes {Length=Marshal.SizeOf<SecurityAttributes>(),Descriptor=security};
            mapping=CreateFileMapping(new IntPtr(-1),ref attributes,4,0,Capacity,Name);
            if(mapping.IsInvalid) throw new Win32Exception();
            gate=CreateMutex(ref attributes,false,GateName);
            if(gate.IsInvalid) {mapping.Dispose();throw new Win32Exception();}
            view=MapViewOfFile(mapping,6,0,0,(UIntPtr)Capacity);
            if(view==IntPtr.Zero) {gate.Dispose();mapping.Dispose();throw new Win32Exception();}
            Marshal.WriteInt32(view,0,Magic);Marshal.WriteInt32(view,4,1);
        } finally {LocalFree(security);}
    }
    private bool Enter()
    {
        ObjectDisposedException.ThrowIf(view==IntPtr.Zero,this);
        uint result=WaitForSingleObject(gate,0);
        if(result==uint.MaxValue) throw new Win32Exception();
        return result is 0 or 0x80;
    }
    public bool TryPublish(string json)
    {
        byte[] bytes=Encoding.UTF8.GetBytes(json);
        if(bytes.Length==0 || bytes.Length>MaximumSnapshotBytes) throw new InvalidDataException("Panel snapshot exceeds the channel limit.");
        if(!Enter()) return false;
        try {
            long sequence=Marshal.ReadInt64(view,72);
            Marshal.WriteInt32(view,SnapshotOffset,0);
            Marshal.Copy(bytes,0,IntPtr.Add(view,PayloadOffset),bytes.Length);
            Marshal.WriteInt64(view,72,unchecked(sequence+1));
            Marshal.WriteInt32(view,SnapshotOffset,bytes.Length);
            return true;
        } finally {ReleaseMutex(gate);}
    }
    public bool TryReadSnapshot(out string json,out long sequence)
    {
        json="";sequence=0;if(!Enter()) return false;
        try {
            int length=Marshal.ReadInt32(view,SnapshotOffset);
            if(length<=0 || length>MaximumSnapshotBytes) return false;
            byte[] bytes=new byte[length];Marshal.Copy(IntPtr.Add(view,PayloadOffset),bytes,0,length);
            json=Encoding.UTF8.GetString(bytes);sequence=Marshal.ReadInt64(view,72);return true;
        } finally {ReleaseMutex(gate);}
    }
    public bool TryReadStatus(long window,out string status)
    {
        status="";if(!Enter()) return false;
        try {
            for(int i=0;i<4;i++) {
                int offset=StatusOffset+i*StatusStride;
                if(Marshal.ReadInt64(view,offset)!=window) continue;
                int length=Marshal.ReadInt32(view,offset+8);
                if(length<=0 || length>StatusBytes) return false;
                byte[] bytes=new byte[length];Marshal.Copy(IntPtr.Add(view,offset+32),bytes,0,length);
                status=Encoding.UTF8.GetString(bytes);return true;
            }
            return false;
        } finally {ReleaseMutex(gate);}
    }
    public void Dispose() {if(view!=IntPtr.Zero) {UnmapViewOfFile(view);view=IntPtr.Zero;}gate.Dispose();mapping.Dispose();}
    [StructLayout(LayoutKind.Sequential)] private struct SecurityAttributes {public int Length;public IntPtr Descriptor;public int Inherit;}
    [DllImport("advapi32.dll",CharSet=CharSet.Unicode,SetLastError=true)] private static extern bool ConvertStringSecurityDescriptorToSecurityDescriptor(string value,uint revision,out IntPtr descriptor,out uint size);
    [DllImport("kernel32.dll")] private static extern IntPtr LocalFree(IntPtr value);
    [DllImport("kernel32.dll",EntryPoint="CreateFileMappingW",CharSet=CharSet.Unicode,SetLastError=true)] private static extern SafeFileHandle CreateFileMapping(IntPtr file,ref SecurityAttributes attributes,uint protect,uint high,uint low,string name);
    [DllImport("kernel32.dll",EntryPoint="CreateMutexW",CharSet=CharSet.Unicode,SetLastError=true)] private static extern SafeFileHandle CreateMutex(ref SecurityAttributes attributes,bool owner,string name);
    [DllImport("kernel32.dll",SetLastError=true)] private static extern IntPtr MapViewOfFile(SafeFileHandle mapping,uint access,uint high,uint low,UIntPtr size);
    [DllImport("kernel32.dll")] private static extern bool UnmapViewOfFile(IntPtr address);
    [DllImport("kernel32.dll",SetLastError=true)] private static extern uint WaitForSingleObject(SafeFileHandle handle,uint milliseconds);
    [DllImport("kernel32.dll")] private static extern bool ReleaseMutex(SafeFileHandle handle);
}
