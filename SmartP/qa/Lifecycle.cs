using System;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Diagnostics;
using System.Threading;
using System.Windows.Forms;
using System.Collections.Generic;
namespace LimbusLoader {
 class Lifecycle {
    [DllImport("user32.dll",CharSet=CharSet.Unicode)]static extern IntPtr FindWindowEx(IntPtr parent,IntPtr after,string cls,string title);
    [DllImport("user32.dll")]static extern uint GetWindowThreadProcessId(IntPtr wnd,out int id);
    [DllImport("user32.dll")]static extern bool PostMessage(IntPtr wnd,uint msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll")]static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")]static extern int GetDpiForWindow(IntPtr wnd);
    [DllImport("user32.dll")]static extern bool EnumChildWindows(IntPtr parent,EnumProc cb,IntPtr l);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)]static extern int GetWindowText(IntPtr hwnd,System.Text.StringBuilder buf,int size);
    delegate bool EnumProc(IntPtr hwnd,IntPtr l);
    static void Ensure(bool ok,string text){if(!ok)throw new Exception(text);}
    static void EndViaButton(Process manager){
        IntPtr button=IntPtr.Zero;IntPtr main=manager.MainWindowHandle;
        EnumChildWindows(main,(w,l)=>{var text=new System.Text.StringBuilder(64);GetWindowText(w,text,64);
            if(text.ToString()=="退出程序"){button=w;return false;}return true;},IntPtr.Zero);
        Ensure(button!=IntPtr.Zero,"Exit button missing");PostMessage(button,0xF5,IntPtr.Zero,IntPtr.Zero);
    }
    static bool IsUnder(Process process,string path){
        try{return string.Equals(process.MainModule.FileName,path,StringComparison.OrdinalIgnoreCase);}catch{return false;}
    }
    [STAThread]static int Main(string[] args){
        try{
            string app=Path.GetFullPath(args[0]),sandbox=Path.GetFullPath(args[1]);
            string exe=Path.Combine(app,"SmartP.Loader.exe");
            string workerExe=Path.Combine(app,"plugins","smart-p","SmartP.Strategy.exe");
            foreach(bool viaSettings in new[]{false,true}){
                var start=new ProcessStartInfo(exe){UseShellExecute=false,CreateNoWindow=true};
                start.EnvironmentVariables["SMARTP_LOADER_PROFILE"]=sandbox;
                using(var manager=Process.Start(start)){
                    Ensure(SpinWait.SpinUntil(()=>{manager.Refresh();return manager.MainWindowHandle!=IntPtr.Zero;},7000),"Manager window missing");
                    Process worker=null;
                    Ensure(SpinWait.SpinUntil(()=>{foreach(var p in Process.GetProcessesByName("SmartP.Strategy"))if(IsUnder(p,workerExe)){worker=p;return true;}return false;},3000),"Worker missing");
                    using(worker){
                        Console.WriteLine(viaSettings ? "Testing overlay exit" : "Testing manager exit");
                        if(!viaSettings)EndViaButton(manager);
                        else{
                            IntPtr hwnd=IntPtr.Zero;int pid=worker.Id;
                            do{hwnd=FindWindowEx(IntPtr.Zero,hwnd,"SmartP_OverlayWnd_v2",null);
                                int owner;GetWindowThreadProcessId(hwnd,out owner);if(owner==pid)break;
                            }while(hwnd!=IntPtr.Zero);
                            Ensure(hwnd!=IntPtr.Zero,"Overlay missing");
                            PostMessage(hwnd,0x8000+101,new IntPtr(1),IntPtr.Zero);
                            Ensure(SpinWait.SpinUntil(()=>IsWindowVisible(hwnd),3000),"Settings did not open");
                            int dpi=GetDpiForWindow(hwnd);
                            var xy=new IntPtr((((int)(52*dpi/96.0))<<16)|(int)(350*dpi/96.0));
                            PostMessage(hwnd,0x201,new IntPtr(1),xy);PostMessage(hwnd,0x202,IntPtr.Zero,xy);
                        }
                        Ensure(manager.WaitForExit(5500) && manager.ExitCode==0,"Manager failed to exit");
                        Ensure(worker.WaitForExit(2500),"Child remained after exit");
                    }
                }
            }
            using(var cat=new Catalog(Path.Combine(app,"plugins"),sandbox))
            using(var view=new Dashboard(cat)){
                cat.Restore();view.ShowInTaskbar=false;view.Opacity=0;view.Show();Application.DoEvents();
                using(var image=new Bitmap(view.Width,view.Height)){view.DrawToBitmap(image,new Rectangle(Point.Empty,view.Size));image.Save(Path.Combine(sandbox,"manager.png"));}
                view.Close();
            }
            Console.WriteLine("Shipping application: both exit buttons terminate the manager and its plugin");return 0;
        }catch(Exception ex){Console.Error.WriteLine(ex.Message);return 1;}
    }
 }
}
