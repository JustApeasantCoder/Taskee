using System.Runtime.InteropServices;
using System.Security;
using System.Security.Principal;

namespace Taskee.App;

// Starts the sensor helper with administrator access at every sign-in without a UAC prompt.
// One elevated step copies the app to an administrator-only folder and registers a scheduled task
// with the highest run level. The task never points at the per-user install folder: that folder is
// writable by the user, so a task there would let any program gain administrator access silently.
internal static class ElevatedHelper
{
    public const string TaskName = "Taskee elevated sensor helper";
    public const string InstallArgument = "--install-elevation", RemoveArgument = "--remove-elevation";
    public static string Folder => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),"Taskee","SensorHelper");
    public static string Executable => Path.Combine(Folder,"Taskee.exe");
    private static string Version(string path) { try { return FileVersionInfo.GetVersionInfo(path).ProductVersion ?? ""; } catch { return ""; } }

    public static bool Registered => FindTask() != null;
    // The task is usable only when its copy matches this version, so that an upgrade also updates the helper.
    public static bool Current => Registered && File.Exists(Executable) && Version(Executable) == Version(Environment.ProcessPath!);
    public static bool Elevated { get { using var identity = WindowsIdentity.GetCurrent(); return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator); } }

    private static dynamic? FindTask()
    {
        try {
            dynamic service = Activator.CreateInstance(Type.GetTypeFromProgID("Schedule.Service",true)!)!;
            service.Connect();
            return service.GetFolder("\\").GetTask(TaskName);
        } catch { return null; }
    }
    // Starts the helper through the task. $(Arg0) and $(Arg1) in the task action receive the pipe and the owner.
    public static bool Run(string pipe,int owner)
    {
        if(!pipe.StartsWith("Taskee.Sensors.",StringComparison.Ordinal)) return false;
        var task = FindTask();
        if(task == null) return false;
        try { task.Run(new[] { pipe,owner.ToString(System.Globalization.CultureInfo.InvariantCulture) }); return true; }
        catch(Exception ex) { Program.Log("Elevated helper task: " + ex.Message); return false; }
    }

    // Runs this executable elevated with the given argument and waits. Returns false when the user declines UAC.
    public static async Task<bool> RunElevated(string argument)
    {
        try {
            using var process = Process.Start(new ProcessStartInfo(Environment.ProcessPath!,argument) { UseShellExecute = true,Verb = "runas",WindowStyle = ProcessWindowStyle.Hidden });
            if(process == null) return false;
            await process.WaitForExitAsync();
            return process.ExitCode == 0;
        } catch(Win32Exception ex) when(ex.NativeErrorCode == 1223) { return false; }
    }

    // Command-line entry points. Install and remove need administrator access.
    public static int Command(string argument)
    {
        try {
            if(argument == RemoveArgument && !Elevated) {
                // The uninstaller runs without elevation: elevate only when there is something to remove.
                if(!Registered && !Directory.Exists(Folder)) return 0;
                return RunElevated(RemoveArgument).GetAwaiter().GetResult() ? 0 : 1;
            }
            if(!Elevated) return 5;
            if(argument == InstallArgument) Install(); else Remove();
            return 0;
        } catch(Exception ex) { Program.Log("Elevated helper setup: " + ex.Message); return 1; }
    }

    private static void StopCopies()
    {
        foreach(var process in Process.GetProcessesByName("Taskee")) using(process) {
            try { if(string.Equals(process.MainModule?.FileName,Executable,StringComparison.OrdinalIgnoreCase)) { process.Kill(); process.WaitForExit(5000); } } catch { }
        }
    }
    private static void Install()
    {
        string source = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar);
        if(string.Equals(Path.GetFullPath(source),Path.GetFullPath(Folder),StringComparison.OrdinalIgnoreCase)) throw new InvalidOperationException("Run the installation from the Taskee app folder.");
        StopCopies();
        if(Directory.Exists(Folder)) Directory.Delete(Folder,true);
        Directory.CreateDirectory(Folder); // Inherits the Program Files access rules: only administrators can write.
        foreach(string file in Directory.EnumerateFiles(source,"*",SearchOption.AllDirectories)) {
            string relative = Path.GetRelativePath(source,file);
            if(relative.StartsWith("runtime" + Path.DirectorySeparatorChar,StringComparison.OrdinalIgnoreCase)) continue; // Taskbar session copies.
            string target = Path.Combine(Folder,relative);
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.Copy(file,target,true);
        }
        using var identity = WindowsIdentity.GetCurrent();
        string sid = identity.User!.Value;
        string xml = $"""
            <?xml version="1.0" encoding="UTF-16"?>
            <Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
              <RegistrationInfo><Description>Starts the Taskee sensor helper with administrator access, so that it reads CPU sensors through PawnIO without a UAC prompt. Remove it on the Taskee Sensors page.</Description></RegistrationInfo>
              <Principals><Principal id="Author"><UserId>{sid}</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
              <Settings>
                <MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy>
                <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
                <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
                <AllowStartOnDemand>true</AllowStartOnDemand>
                <AllowHardTerminate>true</AllowHardTerminate>
                <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
                <Priority>5</Priority>
                <Enabled>true</Enabled>
              </Settings>
              <Actions Context="Author"><Exec><Command>{SecurityElement.Escape(Executable)}</Command><Arguments>--sensor-helper --pipe $(Arg0) --owner $(Arg1)</Arguments><WorkingDirectory>{SecurityElement.Escape(Folder)}</WorkingDirectory></Exec></Actions>
            </Task>
            """;
        dynamic service = Activator.CreateInstance(Type.GetTypeFromProgID("Schedule.Service",true)!)!;
        service.Connect();
        // SYSTEM and administrators control the task. The user can only read and start it.
        service.GetFolder("\\").RegisterTask(TaskName,xml,6 /* TASK_CREATE_OR_UPDATE */,null,null,3 /* TASK_LOGON_INTERACTIVE_TOKEN */,$"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;{sid})");
    }
    private static void Remove()
    {
        try {
            dynamic service = Activator.CreateInstance(Type.GetTypeFromProgID("Schedule.Service",true)!)!;
            service.Connect();
            service.GetFolder("\\").DeleteTask(TaskName,0);
        } catch(COMException ex) when((uint)ex.HResult == 0x80070002) { } // The task does not exist.
        StopCopies();
        if(Directory.Exists(Folder)) Directory.Delete(Folder,true);
        string parent = Path.GetDirectoryName(Folder)!;
        if(Directory.Exists(parent) && !Directory.EnumerateFileSystemEntries(parent).Any()) Directory.Delete(parent);
    }
}
