using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Drawing;
using System.Windows.Forms;
using System.Runtime.InteropServices;
namespace LimbusLoader {
 class Tests {
    static void Check(bool ok,string what){if(!ok)throw new Exception(what);}
    static string Run(string exe,string file,string mode){
        var s=new ProcessStartInfo(exe,"\""+file+"\" "+mode){UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true};
        using(var p=Process.Start(s)){
            var t=p.StandardOutput.ReadToEndAsync();Check(p.WaitForExit(4000),"Client timeout");
            Check(p.ExitCode==0,exe);return t.Result.Trim();
        }
    }
    [DllImport("user32.dll",CharSet=CharSet.Unicode)]static extern IntPtr FindWindowEx(IntPtr parent,IntPtr after,string cls,string title);
    [DllImport("user32.dll")]static extern uint GetWindowThreadProcessId(IntPtr wnd,out int id);
    [DllImport("user32.dll")]static extern int GetDpiForWindow(IntPtr wnd);
    [DllImport("user32.dll")]static extern bool PostMessage(IntPtr wnd,uint msg,IntPtr w,IntPtr l);
    static IntPtr WorkerWindow(int pid){
        IntPtr hwnd=IntPtr.Zero;
        do{hwnd=FindWindowEx(IntPtr.Zero,hwnd,"SmartP_OverlayWnd_v2",null);
            int owner;GetWindowThreadProcessId(hwnd,out owner);if(hwnd!=IntPtr.Zero && owner==pid)return hwnd;
        }while(hwnd!=IntPtr.Zero);return IntPtr.Zero;
    }
    [STAThread] static int Main(string[] args){try{return Test(args);}catch(Exception ex){Console.Error.WriteLine(ex.Message);return 1;}}
    static int Test(string[] args){
        string src=Path.GetFullPath(args[0]),app=Path.GetFullPath(args[1]),sandbox=Path.GetFullPath(args[2]);
        var pluginRoot=Path.Combine(sandbox,"plugins");var profile=Path.Combine(sandbox,"profile");
        string baseline=Path.Combine(src,"qa","baseline.exe"), client=Path.Combine(src,"qa","turn-client.exe");
        string sample=Path.Combine(src,"tests","fixtures","clash_single_coin.json");
        var fixtures=Directory.GetFiles(Path.Combine(src,"tests","fixtures"),"*.json");
        var countFile=Path.Combine(profile,"qa-observer","rounds.txt");
        var observer=Path.Combine(sandbox,"observer");Directory.CreateDirectory(observer);
        File.WriteAllText(Path.Combine(observer,"plugin.json"),"{\"api\":1,\"id\":\"qa-observer\",\"name\":\"统计测试\",\"version\":\"1\",\"entry\":\"Observer.exe\",\"capabilities\":[\"turn\"]}");
        File.Copy(Path.Combine(src,"qa","Observer.exe"),Path.Combine(observer,"Observer.exe"));
        using(var catalog=new Catalog(pluginRoot,profile))using(var bus=new Bus(catalog,Bus.Name)){
            catalog.Install(Path.Combine(app,"plugins","smart-p","plugin.json"));
            catalog.Install(Path.Combine(observer,"plugin.json"));
            Check(catalog.All.Length==2 && catalog.All.All(p=>p.Active==null),"Install must not start plugins");
            catalog.Set("smart-p",true);catalog.Set("qa-observer",true);
            foreach(var mode in new[]{"win","damage"})foreach(var f in fixtures){
                var expected=Run(baseline,f,mode);var actual=Run(client,f,mode);
                if(expected!=actual){
                    var worker=catalog.All.First(z=>z.Info.id=="smart-p").Active;
                    Console.Error.WriteLine("worker alive "+worker.Alive);
                    if(worker.Alive)Console.Error.WriteLine("reply "+worker.Call(File.ReadAllText(countFile+".frame"),2000).Split('\t')[0]);
                    File.WriteAllText(Path.Combine(sandbox,"expected.json"),expected);
                    File.WriteAllText(Path.Combine(sandbox,"actual.json"),actual);
                    throw new Exception("Plan mismatch "+Path.GetFileName(f)+" "+mode);
                }
            }
            Console.WriteLine("8 complete TurnPlan comparisons passed");
            catalog.Set("smart-p",false);
            int n=File.ReadAllLines(countFile).Length;
            Check(Run(client,sample,"win").Contains("LOADER_NATIVE"),"Native fallback on disable");
            Check(SpinWait.SpinUntil(()=>File.ReadAllLines(countFile).Length>n,1500),"Independent observer");
            catalog.Set("qa-observer",false);
            catalog.Set("smart-p",true);
            using(var panel=new Dashboard(catalog)){
                panel.ShowInTaskbar=false;panel.Opacity=0;panel.Show();Application.DoEvents();using(var bmp=new Bitmap(panel.Width,panel.Height)){
                    panel.DrawToBitmap(bmp,new Rectangle(Point.Empty,panel.Size));bmp.Save(Path.Combine(sandbox,"manager.png"));
                }panel.Hide();
            }
            using(var gotExit=new ManualResetEvent(false)){
                catalog.ExitRequested+=()=>gotExit.Set();
                catalog.Settings("smart-p");
                var w=catalog.All.First(p=>p.Info.id=="smart-p").Active;
                var hwnd=WorkerWindow(w.Pid);Check(hwnd!=IntPtr.Zero,"Native settings window");
                int dpi=GetDpiForWindow(hwnd);
                int x=(int)(350*dpi/96.0),y=(int)(52*dpi/96.0);
                var xy=new IntPtr((y<<16)|x);
                PostMessage(hwnd,0x201,new IntPtr(1),xy);PostMessage(hwnd,0x202,IntPtr.Zero,xy);
                Check(gotExit.WaitOne(2500),"Settings exit request");
            }
        }
        using(var next=new Catalog(pluginRoot,profile)){
            next.Restore();
            Check(next.All.First(p=>p.Info.id=="smart-p").Active.Alive &&
                  next.All.First(p=>p.Info.id=="qa-observer").Active==null,"Persist independent enable state");
        }
        Check(Run(client,sample,"win").Contains("LOADER_NATIVE"),"Native fallback after exit");
        Console.WriteLine("Install / independent enable / observer / persistence / native menu exit / loader-off fallback passed");
        return 0;
    }
 }
}
