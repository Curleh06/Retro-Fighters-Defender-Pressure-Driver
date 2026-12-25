using System;
using System.IO;
using System.Text;
using System.Linq;
using System.ComponentModel;
using System.Diagnostics;
using System.Security.Cryptography;
using System.Runtime.InteropServices;
using System.Reflection;
using System.Windows.Forms;
using System.Threading;
using Microsoft.Win32;
[assembly: AssemblyTitle("Retro Fighters Defender driver setup")]
[assembly: AssemblyDescription("Unofficial Windows USB pressure driver for the original Defender")]
static class Setup {
    const string title="Retro Fighters Defender";
    const string hw=@"USB\VID_2563&PID_0575&REV_0100";
    const string parent=@"USB\VID_2563&PID_0575";
    const string enumKey=@"SYSTEM\CurrentControlSet\Enum\";
    const string cls=@"SYSTEM\CurrentControlSet\Control\Class\";
    const string winUsb="input.inf";
    static readonly string win=Environment.GetFolderPath(Environment.SpecialFolder.Windows);
    static readonly string log=Path.Combine(win,"Logs","DefenderPressure-"+DateTime.Now.ToString("yyyyMMdd-HHmmss-fff")+".log");
    static readonly string[] files={"RFDefender.inf","RFDefender.dll","RFDefender.cat"};
    static StreamWriter output;
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode)] static extern uint CM_Locate_DevNodeW(out uint d,string id,uint flags);
    [DllImport("cfgmgr32.dll")] static extern uint CM_Get_DevNode_Status(out uint status,out uint problem,uint d,uint flags);
    [DllImport("cfgmgr32.dll")] static extern uint CM_Get_Child(out uint child,uint d,uint flags);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode)] static extern uint CM_Get_Device_IDW(uint d,StringBuilder id,int size,uint flags);
    [DllImport("newdev.dll",SetLastError=true,CharSet=CharSet.Unicode)] static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd,string hardware,string inf,uint flags,out bool reboot);
    static void Log(string t) {output.WriteLine(DateTime.Now.ToString("HH:mm:ss.fff")+" "+t);}
    static void Check(bool ok,string message) {if(!ok) throw new InvalidOperationException(message);}
    static byte[] Data(string file) {
        using(var stream=Assembly.GetExecutingAssembly().GetManifestResourceStream(file)) {
            Check(stream!=null,"Installer is missing "+file+". No changes made.");
            using(var m=new MemoryStream()){stream.CopyTo(m);return m.ToArray();}
        }
    }
    static string Hash(byte[] bytes) {
        using(var sha=SHA256.Create()) return BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-","");
    }
    static string Published() {
        var bytes=Data(files[0]);
        var targetHash=Hash(bytes);
        foreach(var path in Directory.GetFiles(Path.Combine(win,"INF"),"oem*.inf")) {
            if(!System.Text.RegularExpressions.Regex.IsMatch(Path.GetFileName(path),@"^oem[0-9]+\.inf$",System.Text.RegularExpressions.RegexOptions.IgnoreCase)) continue;
            if(new FileInfo(path).Length==bytes.Length && Hash(File.ReadAllBytes(path))==targetHash) return Path.GetFileName(path);
        }
        return null;
    }
    static object Read(string path,string key) {
        using(var k=Registry.LocalMachine.OpenSubKey(path)) return k==null ? null : k.GetValue(key);
    }
    static string Target() {
        using(var k=Registry.LocalMachine.OpenSubKey(enumKey+parent)) {
            Check(k!=null,"Connect the Defender USB dongle first.");
            string target=null;
            foreach(string serial in k.GetSubKeyNames()) {
                uint d;
                string id=parent+@"\"+serial;
                if(CM_Locate_DevNodeW(out d,id,0)!=0)continue;
                var ids=Read(enumKey+id,"HardwareID") as string[];
                if(ids==null || !ids.Contains(hw,StringComparer.OrdinalIgnoreCase)) continue;
                Check(target==null,"Connect only one matching receiver during setup.");
                target=id;
            }
            Check(target!=null,"No connected 2563:0575 receiver with revision 0100.");
            return target;
        }
    }
    static string Driver(string id) {
        string key=(string)Read(enumKey+id,"Driver");
        return key==null ? null : (string)Read(cls+key,"InfPath");
    }
    static bool Ready(string id,string inf,bool verbose) {
        uint d,child,s,p;
        if(CM_Locate_DevNodeW(out d,id,0)!=0 || CM_Get_DevNode_Status(out s,out p,d,0)!=0) return false;
        var name=new StringBuilder(512);
        string driver=Driver(id);
        if(verbose)Log(id+" "+driver+" status "+s.ToString("X")+" problem "+p+" service "+Read(enumKey+id,"Service"));
        if(!string.Equals(driver,inf,StringComparison.OrdinalIgnoreCase)||(s&8)==0||(s&0x100)!=0||p!=0||CM_Get_Child(out child,d,0)!=0) return false;
        if(CM_Get_Device_IDW(child,name,name.Capacity,0)!=0||CM_Get_DevNode_Status(out s,out p,child,0)!=0) return false;
        if(verbose)Log("Child "+name+" status "+s.ToString("X")+" problem "+p);
        return name.ToString().StartsWith("HID\\",StringComparison.OrdinalIgnoreCase)&&(s&8)!=0 && (s&0x100)==0 && p==0;
    }
    static bool WaitReady(string id,string inf) {
        for(int i=0;i<30;i++) {if(Ready(id,inf,false)) break;Thread.Sleep(400);}
        return Ready(id,inf,true);
    }
    static int Run(string args) {
        Log("pnputil "+args);
        var psi=new ProcessStartInfo(Path.Combine(Environment.SystemDirectory,"pnputil.exe"),args);
        psi.UseShellExecute=false;psi.CreateNoWindow=true;psi.RedirectStandardOutput=true;
        using(var proc=Process.Start(psi)) {
            Log(proc.StandardOutput.ReadToEnd());proc.WaitForExit();Log("Exit "+proc.ExitCode);
            return proc.ExitCode;
        }
    }
    static bool Remove() {
        bool pending=false;
        string oem=Published();
        if(oem!=null) {
            int code=Run("/delete-driver "+oem+" /uninstall");
            Check(code==0 || code==3010,"Driver removal failed. See setup log."); pending=(code==3010);
            Check(Published()==null,"The driver is still staged. Restart Windows and retry removal.");
        }
        return pending;
    }
    static string Install() {
        string id=Target();
        var known=Read(enumKey+id,"HardwareID") as string[];
        Check(known!=null && known.Contains(hw,StringComparer.OrdinalIgnoreCase),"No known matching receiver at this port.");
        string previous=Driver(id);
        Log("Before "+id+" "+previous);
        string existing=Published();
        if(existing!=null && Ready(id,existing,true))return "Already installed and started.";
        Check(existing==null,"This package is already staged. Run Remove before reinstalling.");
        Check(string.Equals(previous,winUsb,StringComparison.OrdinalIgnoreCase),"Expected the original Windows USB input driver. No driver changed.");
        string folder=Path.Combine(win,"Temp","RFPressure-"+Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(folder);
        string inf=Path.Combine(folder,files[0]);
        try {
            foreach(string file in files) File.WriteAllBytes(Path.Combine(folder,file),Data(file));
            Check(Target()==id && string.Equals(Driver(id),winUsb,StringComparison.OrdinalIgnoreCase),"The receiver changed before installation.");
            int code=Run("/add-driver \""+inf+"\" /install");
            string oem=Published();
            Check(oem!=null,"Windows did not stage the package.");
            if(code!=3010 && string.Equals(Driver(id),winUsb,StringComparison.OrdinalIgnoreCase)) {
                Check(Target()==id,"Receiver changed.");
                Log("Explicit selection for "+hw);
                bool reboot;
                if(!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero,hw,inf,1|4,out reboot))throw new Win32Exception(Marshal.GetLastWin32Error());
                if(reboot)code=3010;
            }
            if(code==3010)return "Windows requested a restart. The new driver is staged. Reconnect the adapter and verify pressure before playing.";
            if(WaitReady(id,oem))return "Windows started the receiver and HID gamepad. Test pressure before playing.";
            throw new InvalidOperationException("The new gamepad did not start.");
        } catch(Exception ex) {
            Log(ex.ToString());Log("Rolling back.");
            Remove();
            Log("Original driver running: "+WaitReady(id,winUsb));
            throw;
        } finally {
            foreach(string file in files)File.Delete(Path.Combine(folder,file));
            Directory.Delete(folder,false);
        }
    }
    [STAThread] static int Main(string[] args) {
        if(args.Length!=0)return 2; // No unattended install, staging, or removal.
        using(var gate=new Mutex(false,@"Global\Curleh06-DefenderPressure-Setup")) {
            bool acquired=false;
            try {
                try {acquired=gate.WaitOne(0);} catch(AbandonedMutexException){acquired=true;}
                if(!acquired){MessageBox.Show("Another Defender setup is already running.",title);return 2;}
                return ShowSetup();
            } finally {if(acquired)gate.ReleaseMutex();}
        }
    }
    static int ShowSetup() {
        const string question="Yes installs the pressure driver for receiver 2563:0575 revision 0100. No removes this exact driver package. Cancel does nothing. No certificates are installed. Close PCSX2 first.";
        var choice=MessageBox.Show(question,title,MessageBoxButtons.YesNoCancel,MessageBoxIcon.Warning,MessageBoxDefaultButton.Button3);
        if(choice==DialogResult.Cancel)return 2;
        bool remove=choice==DialogResult.No;
        try {
            output=new StreamWriter(new FileStream(log,FileMode.CreateNew,FileAccess.Write,FileShare.Read));output.AutoFlush=true;
            Check(Environment.OSVersion.Version.Build>=22621,"Requires Windows 11 22H2 or later.");
            string result;
            if(remove){
                result=Remove() ? "Package removed. Windows requested a restart to finish unloading the old driver." : "This package was removed. Reconnect the receiver and verify the stock driver.";
            }
            else result=Install();
            Log(result);
            MessageBox.Show(result,title);
            return result.Contains("restart")? 3010 : 0;
        } catch(Exception ex){
            if(output!=null) Log("FAILED "+ex.ToString());
            MessageBox.Show(ex.Message+"\n"+log,title,MessageBoxButtons.OK,MessageBoxIcon.Error);
            return 1;
        } finally {if(output!=null)output.Dispose();}
    }
}
