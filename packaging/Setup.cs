using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyVersion("2.2.0.0")]
[assembly: AssemblyProduct("LumaCut")]
[assembly: AssemblyCompany("八位一组软件开发工作室")]

internal static class Setup {
    const string Name = "LumaCut 轻剪";
    const string Version = "2.2.0";
    const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\LumaCut";
    const string Classes = @"Software\Classes\";
    const string Prog = "LumaCut.Project";
    static readonly string Root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "LumaCut");
    static readonly string App = Path.Combine(Root,"LumaCut.exe");
    static readonly string Uninstaller = Path.Combine(Root,"Uninstall.exe");
    static readonly string Shortcut = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), Name+".lnk");
    static readonly string Manifest = Path.Combine(Root,".installed-files");
    static readonly RegistryKey HKCU = Registry.CurrentUser;

    static string Digest(string path) {
        using (var stream=File.OpenRead(path))
        using (var sha=SHA256.Create()) return Convert.ToBase64String(sha.ComputeHash(stream));
    }
    static string Inside(string root, string name) {
        if (Path.IsPathRooted(name) || name.Contains(":") || name.Split('\\','/').Any(x=>x==".." || x=="." || x==""))
            throw new IOException("无效的文件路径。");
        string path=Path.GetFullPath(Path.Combine(root,name));
        if (!path.StartsWith(root+Path.DirectorySeparatorChar,StringComparison.OrdinalIgnoreCase)) throw new IOException("路径越界。");
        for (var d=new DirectoryInfo(Path.GetDirectoryName(path));d!=null && d.FullName.Length>=root.Length;d=d.Parent)
            if (d.Exists && (d.Attributes & FileAttributes.ReparsePoint)!=0) throw new IOException("目标路径含目录链接。");
        return path;
    }
    static void Link() {
        Type type=Type.GetTypeFromProgID("WScript.Shell");
        dynamic shell=Activator.CreateInstance(type);
        dynamic link=shell.CreateShortcut(Shortcut);
        link.TargetPath=App;link.IconLocation=App+",0";link.WorkingDirectory=Root;link.Save();
    }
    static void Register() {
        using(var key=HKCU.CreateSubKey(UninstallKey)) {
            key.SetValue("DisplayName",Name);key.SetValue("DisplayVersion",Version);
            key.SetValue("Publisher","八位一组软件开发工作室");key.SetValue("InstallLocation",Root);
            key.SetValue("DisplayIcon",App);key.SetValue("UninstallString","\""+Uninstaller+"\"");
            key.SetValue("NoModify",1);key.SetValue("NoRepair",1);
        }
        using(var key=HKCU.CreateSubKey(Classes+Prog)) key.SetValue("","LumaCut 工程");
        using(var key=HKCU.CreateSubKey(Classes+Prog+@"\DefaultIcon")) key.SetValue("","\""+App+"\",0");
        using(var key=HKCU.CreateSubKey(Classes+Prog+@"\shell\open\command")) key.SetValue("","\""+App+"\" \"%1\"");
        using(var key=HKCU.CreateSubKey(Classes+@".lcproj\OpenWithProgids")) key.SetValue(Prog,"");
        using(var key=HKCU.CreateSubKey(Classes+".lcproj")) if (key.GetValue("")==null) key.SetValue("",Prog);
        Link();
    }
    static void RemoveFiles() {
        if (!File.Exists(Manifest)) throw new IOException("无法确认已安装文件，已保留安装目录。");
        var dirs=new HashSet<string>();
        foreach (var line in File.ReadAllLines(Manifest)) {
            var fields=line.Split('\t');
            if (fields.Length!=2) throw new IOException("安装记录无效。");
            string path=Inside(Root,fields[1]);
            if (File.Exists(path) && Digest(path)==fields[0]) File.Delete(path);
            dirs.Add(Path.GetDirectoryName(path));
        }
        File.Delete(Manifest);
        foreach(var dir in dirs.OrderByDescending(x=>x.Length))
            if (Directory.Exists(dir) && !Directory.EnumerateFileSystemEntries(dir).Any()) Directory.Delete(dir);
        using(var key=HKCU.OpenSubKey(Classes+".lcproj",true))
            if (key!=null && (key.GetValue("") as string)==Prog) key.DeleteValue("",false);
        using(var key=HKCU.OpenSubKey(Classes+@".lcproj\OpenWithProgids",true))
            if (key!=null) key.DeleteValue(Prog,false);
        HKCU.DeleteSubKeyTree(Classes+Prog,false);
        HKCU.DeleteSubKeyTree(UninstallKey,false);
        if (File.Exists(Shortcut)) File.Delete(Shortcut);
    }
    static bool Running() {
        foreach(var executable in new[]{"LumaCut","LumaCut-CLI"}) {
            var installed=Path.Combine(Root,executable+".exe");
            foreach(var p in Process.GetProcessesByName(executable)) {
                try { if (String.Equals(p.MainModule.FileName,installed,StringComparison.OrdinalIgnoreCase)) return true; }
                catch {return true;}
                finally {p.Dispose();}
            }
        }
        return false;
    }
    static void VerifyStartup(string temp,bool cli) {
        var app=cli?"LumaCut-CLI":"LumaCut";
        var start=new ProcessStartInfo(Path.Combine(temp,app+".exe"),cli?"capabilities":"--verify-startup") {
            WorkingDirectory=temp, UseShellExecute=false, CreateNoWindow=true, WindowStyle=ProcessWindowStyle.Hidden
        };
        if (cli) {
            start.RedirectStandardOutput=true;
            start.StandardOutputEncoding=Encoding.UTF8;
        }
        // The deployed binaries must work without the build machine's Qt/MinGW
        // and FFmpeg directories. Change only this child process's environment.
        var env=start.EnvironmentVariables;
        env["PATH"]=Environment.SystemDirectory+";"+Environment.GetFolderPath(Environment.SpecialFolder.Windows);
        if (cli) env.Remove("QT_QPA_PLATFORM");
        else env["QT_QPA_PLATFORM"]="windows";
        env.Remove("QT_QPA_FONTDIR");
        env["QT_QPA_PLATFORM_PLUGIN_PATH"]=Path.Combine(temp,"platforms");
        env["QT_PLUGIN_PATH"]=temp;
        env["LUMACUT_CACHE_DIR"]=Path.Combine(temp,"check-cache");
        env["LUMACUT_CLI_HOME"]=Path.Combine(temp,"check-cli");
        env.Remove("LUMACUT_WHISPER_CLI");
        env.Remove("LUMACUT_WHISPER_MODEL");
        using (var child=Process.Start(start)) {
            var output=cli?child.StandardOutput.ReadToEndAsync():null;
            if (!child.WaitForExit(cli?90000:30000)) {
                child.Kill();
                child.WaitForExit();
                throw new IOException(app+" 启动检查超时。");
            }
            if (child.ExitCode!=0) throw new IOException(app+" 启动检查失败，退出码 "+child.ExitCode);
            if (cli) {
                var response=new JavaScriptSerializer().Deserialize<Dictionary<string,object>>(output.Result);
                var data=response!=null && response.ContainsKey("data") ? response["data"] as Dictionary<string,object> : null;
                var commands=data!=null && data.ContainsKey("commands") ? data["commands"] as System.Collections.IEnumerable : null;
                if (response==null || !response.ContainsKey("success") || !Object.Equals(response["success"],true)
                    || !response.ContainsKey("action") || !Object.Equals(response["action"],"capabilities")
                    || commands==null || !commands.Cast<object>().Contains("export"))
                    throw new IOException("CLI capabilities 未返回有效的 JSON 数据。");
            }
        }
    }
    static void Install(bool verify) {
        var temp=Path.Combine(Path.GetTempPath(),"LumaCut-"+Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(temp);
        try {
            var rows=new List<string>();
            using(var stream=Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
            using(var archive=new ZipArchive(stream,ZipArchiveMode.Read)) {
                foreach(var entry in archive.Entries) {
                    var path=Inside(temp,entry.FullName);
                    Directory.CreateDirectory(Path.GetDirectoryName(path));
                    entry.ExtractToFile(path);
                    if (entry.Length!=new FileInfo(path).Length) throw new IOException("载荷文件不完整。");
                    rows.Add(Digest(path)+"\t"+entry.FullName);
                }
            }
            foreach(var name in new[]{"LumaCut.exe","LumaCut-CLI.exe","Uninstall.exe","Qt6Core.dll","ffmpeg.exe","ffprobe.exe",
                                      @"platforms\qwindows.dll",@"platforms\qoffscreen.dll","CLI.md","SKILL.md","schema.json"})
                if (!File.Exists(Path.Combine(temp,name))) throw new IOException("缺少 "+name);
            if (!Directory.EnumerateFiles(Path.Combine(temp,"examples"),"*.json").Any())
                throw new IOException("缺少 CLI 示例。");
            File.WriteAllLines(Path.Combine(temp,".installed-files"),rows,Encoding.UTF8);
            if (verify) { VerifyStartup(temp,false); VerifyStartup(temp,true); return; }
            if (Directory.Exists(Root)) throw new IOException("安装目录已存在。请先卸载旧版本，或移走保留的文件。");
            Directory.CreateDirectory(Path.GetDirectoryName(Root));
            Directory.CreateDirectory(Root);
            foreach (var row in rows) {
                var name=row.Split('\t')[1];
                string target=Inside(Root,name);
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                File.Copy(Inside(temp,name),target);
            }
            File.Copy(Path.Combine(temp,".installed-files"),Manifest);
            Register();
        } finally {
            if (Directory.Exists(temp) && Path.GetDirectoryName(temp).TrimEnd('\\')==Path.GetTempPath().TrimEnd('\\') &&
                Path.GetFileName(temp).StartsWith("LumaCut-") && (File.GetAttributes(temp)&FileAttributes.ReparsePoint)==0)
                Directory.Delete(temp,true);
        }
    }
    [STAThread]
    static int Main(string[] args) {
        Application.EnableVisualStyles();
        bool verify=args.Length==1 && args[0]=="--verify";
        try {
#if UNINSTALL
            if (Running()) throw new IOException("请先关闭 LumaCut。");
            if (args.Length==0) {
                if (!String.Equals(Application.ExecutablePath,Uninstaller,StringComparison.OrdinalIgnoreCase) ||
                    MessageBox.Show("卸载当前用户的 LumaCut？保留工程、个人设置和已修改的文件。",Name,MessageBoxButtons.OKCancel)!=DialogResult.OK) return 0;
                string temp=Path.Combine(Path.GetTempPath(),"LumaCut-Remove-"+Guid.NewGuid().ToString("N")+".exe");
                File.Copy(Uninstaller,temp);
                Process.Start(temp,"--finish "+Process.GetCurrentProcess().Id);
            } else if (args.Length==2 && args[0]=="--finish" && File.Exists(Uninstaller) &&
                       Digest(Application.ExecutablePath)==Digest(Uninstaller)) {
                try { Process.GetProcessById(Int32.Parse(args[1])).WaitForExit(5000); } catch(ArgumentException) {}
                RemoveFiles();
                MessageBox.Show("卸载完成。",Name);
            }
#else
            if (!verify && MessageBox.Show("为当前 Windows 用户安装 LumaCut "+Version+"？\n\n"+Root+
                "\n\n将在开始菜单创建快捷方式，并添加 .lcproj 打开方式。",Name,MessageBoxButtons.OKCancel)!=DialogResult.OK) return 0;
            if (!verify && Running()) throw new IOException("请先关闭 LumaCut。");
            using(var busy=new Form()) {
                if (!verify) {
                    busy.Text=Name;busy.Width=420;busy.Height=115;busy.ControlBox=false;
                    busy.StartPosition=FormStartPosition.CenterScreen;
                    busy.Controls.Add(new Label{Text="正在校验并安装，请稍候…",Top=22,Left=25,AutoSize=true});
                    busy.Show();busy.Refresh();
                }
                Install(verify);
            }
            if (!verify && MessageBox.Show("安装完成，立即打开 LumaCut？",Name,MessageBoxButtons.YesNo)==DialogResult.Yes)
                Process.Start(App);
#endif
            return 0;
        } catch(Exception ex) {
            if (!verify) MessageBox.Show(ex.Message,Name,MessageBoxButtons.OK,MessageBoxIcon.Warning);
            return 1;
        }
    }
}
