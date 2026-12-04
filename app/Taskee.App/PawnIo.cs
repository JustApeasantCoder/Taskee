using System.Net.Http;
using System.Runtime.InteropServices;
using System.Security.Cryptography.X509Certificates;
using Microsoft.Win32;

namespace Taskee.App;

// Starts the official PawnIO installer when the user asks for it. Taskee never installs the driver silently:
// the user confirms the download, sees the signer of the installer, and Windows shows its own UAC prompt.
internal static class PawnIo
{
    public const string Website = "https://pawnio.eu/";
    public const string Download = "https://github.com/namazso/PawnIO.Setup/releases/latest/download/PawnIO_setup.exe";
    private const long MaximumSize = 50_000_000;

    public static bool Installed
    {
        get { try { using var service = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\PawnIO"); return service != null; } catch { return false; } }
    }

    public static async Task<string> Install(Action<string> progress,Func<string,bool> confirmSigner)
    {
        string folder = Path.Combine(Path.GetTempPath(),"Taskee-PawnIO-" + Guid.NewGuid().ToString("N"));
        string file = Path.Combine(folder,"PawnIO_setup.exe");
        Directory.CreateDirectory(folder);
        try {
            progress("Downloading the PawnIO installer");
            // HttpClient.Timeout stops at the headers, so the body read has its own time limit.
            using(var limit = new CancellationTokenSource(TimeSpan.FromMinutes(3)))
            using(var http = new HttpClient { Timeout = Timeout.InfiniteTimeSpan }) {
                http.DefaultRequestHeaders.UserAgent.ParseAdd("Taskee");
                using var response = await http.GetAsync(Download,HttpCompletionOption.ResponseHeadersRead,limit.Token);
                response.EnsureSuccessStatusCode();
                string host = response.RequestMessage?.RequestUri?.Host ?? "";
                if(host != "github.com" && !host.EndsWith(".githubusercontent.com",StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("The download came from an unexpected host: " + host);
                if(response.Content.Headers.ContentLength > MaximumSize) throw new InvalidDataException("The download is too large.");
                await using var input = await response.Content.ReadAsStreamAsync(limit.Token);
                await using var output = File.Create(file);
                var buffer = new byte[81920];
                long total = 0;
                for(int read; (read = await input.ReadAsync(buffer,limit.Token)) > 0;) {
                    total += read;
                    if(total > MaximumSize) throw new InvalidDataException("The download is too large.");
                    await output.WriteAsync(buffer.AsMemory(0,read),limit.Token);
                }
            }
            progress("Checking the digital signature");
            Process? process;
            // The open handle denies writes and deletes, so the checked file is the file that starts.
            using(var locked = new FileStream(file,FileMode.Open,FileAccess.Read,FileShare.Read)) {
                string signer = await Task.Run(() => Signer(file));
                if(!confirmSigner(signer)) return "PawnIO installation cancelled";
                progress("Waiting for the PawnIO installer");
                process = Process.Start(new ProcessStartInfo(file) { UseShellExecute = true,Verb = "runas",WorkingDirectory = folder }) ?? throw new InvalidOperationException("The installer did not start.");
            }
            using(process) await process.WaitForExitAsync();
            return Installed ? "PawnIO is installed" : "The PawnIO installer closed before the driver was installed";
        } catch(Win32Exception ex) when(ex.NativeErrorCode == 1223) { return "PawnIO installation cancelled"; } // ERROR_CANCELLED: the user declined UAC.
        catch(OperationCanceledException) { return "The PawnIO download took too long. Try again, or get PawnIO from " + Website; }
        finally { try { Directory.Delete(folder,true); } catch { } }
    }

    // Returns the signer name when Windows trusts the Authenticode signature of the file, otherwise throws.
    private static string Signer(string file)
    {
        var fileInfo = new WinTrustFileInfo { Size = (uint)Marshal.SizeOf<WinTrustFileInfo>(),Path = Marshal.StringToCoTaskMemUni(file) };
        IntPtr filePointer = Marshal.AllocCoTaskMem(Marshal.SizeOf<WinTrustFileInfo>());
        try {
            Marshal.StructureToPtr(fileInfo,filePointer,false);
            var data = new WinTrustData {
                Size = (uint)Marshal.SizeOf<WinTrustData>(),UiChoice = 2 /* WTD_UI_NONE */,RevocationChecks = 1 /* WTD_REVOKE_WHOLECHAIN */,
                UnionChoice = 1 /* WTD_CHOICE_FILE */,File = filePointer,StateAction = 1 /* WTD_STATEACTION_VERIFY */,ProviderFlags = 0x80 /* WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT */
            };
            int result = WinVerifyTrust(IntPtr.Zero,GenericVerifyV2,ref data);
            data.StateAction = 2; // WTD_STATEACTION_CLOSE
            WinVerifyTrust(IntPtr.Zero,GenericVerifyV2,ref data);
            if(result is unchecked((int)0x800B010E) or unchecked((int)0x80092013)) // CERT_E_REVOCATION_FAILURE, CRYPT_E_REVOCATION_OFFLINE
                throw new InvalidDataException("Windows could not check whether the installer certificate is revoked. Check the internet connection, or get PawnIO from " + Website + ".");
            if(result != 0) throw new InvalidDataException($"The installer does not have a valid digital signature (0x{result:X8}). Get PawnIO from {Website} instead.");
#pragma warning disable SYSLIB0057 // The signer certificate comes from a file that WinVerifyTrust accepted above.
            using var certificate = new X509Certificate2(X509Certificate.CreateFromSignedFile(file));
#pragma warning restore SYSLIB0057
            string name = certificate.GetNameInfo(X509NameType.SimpleName,false);
            return name.Length > 0 ? name : certificate.Subject;
        } finally { Marshal.FreeCoTaskMem(fileInfo.Path); Marshal.FreeCoTaskMem(filePointer); }
    }

    private static readonly Guid GenericVerifyV2 = new("00AAC56B-CD44-11d0-8CC2-00C04FC295EE");
    [StructLayout(LayoutKind.Sequential)] private struct WinTrustFileInfo { public uint Size; public IntPtr Path; public IntPtr Handle; public IntPtr KnownSubject; }
    [StructLayout(LayoutKind.Sequential)] private struct WinTrustData
    {
        public uint Size; public IntPtr PolicyCallbackData, SipClientData; public uint UiChoice, RevocationChecks, UnionChoice;
        public IntPtr File; public uint StateAction; public IntPtr StateData, UrlReference; public uint ProviderFlags, UiContext; public IntPtr SignatureSettings;
    }
    [DllImport("wintrust.dll",CharSet = CharSet.Unicode)] private static extern int WinVerifyTrust(IntPtr window,[MarshalAs(UnmanagedType.LPStruct)] Guid action,ref WinTrustData data);
}
