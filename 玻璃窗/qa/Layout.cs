using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Windows.Forms;

class Layout {
    const BindingFlags All = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
    [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h,int msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr h);
    [StructLayout(LayoutKind.Sequential)] struct Area { public int l,t,r,b; }
    static void Check(bool condition,string error) { if(!condition)throw new Exception(error); }
    static List<Button> Buttons(Control parent) {
        var result = new List<Button>();
        foreach(Control c in parent.Controls) {
            if (c is Button && c.Visible) result.Add((Button)c);
            result.AddRange(Buttons(c));
        }
        return result;
    }
    static Button Find(Control root,string name) { return Buttons(root).Find(b=>b.Text==name); }
    static void SetDpi(Form view,int dpi,int logicalWidth) {
        int w=(int)Math.Round(logicalWidth*dpi/96.0), h=(int)Math.Round(302*dpi/96.0);
        var rectangle=new Area {l=view.Left,t=view.Top,r=view.Left+w,b=view.Top+h};
        var addr=Marshal.AllocHGlobal(Marshal.SizeOf(typeof(Area)));
        try{
            Marshal.StructureToPtr(rectangle,addr,false);
            SendMessage(view.Handle,0x2e0,(IntPtr)(dpi|(dpi<<16)),addr);
            Application.DoEvents();
        } finally {Marshal.FreeHGlobal(addr);}
    }
    static void Validate(Form view,int dpi) {
        string[] actions={"设置","停用","安装插件","刷新","退出程序","最小化","最大化","关闭程序"};
        var rects=new List<Rectangle>();
        using(var f=new Font("Microsoft YaHei UI",14*dpi/96f,FontStyle.Bold,GraphicsUnit.Pixel)){
            foreach(string action in actions){
                Button b=Find(view,action); Check(b!=null,"Missing action "+action);
                var rect=view.RectangleToClient(b.RectangleToScreen(b.ClientRectangle));
                Check(view.ClientRectangle.Contains(rect),"Outside client: "+action);
                foreach(var other in rects)Check(!other.IntersectsWith(rect),"Overlapping controls: "+action);
                rects.Add(rect);
                if(Array.IndexOf(actions,action)>4)continue;
                var extent=TextRenderer.MeasureText(action,f,new Size(int.MaxValue,int.MaxValue),TextFormatFlags.SingleLine|TextFormatFlags.NoPadding);
                Check(extent.Width+8*dpi/96<=rect.Width && extent.Height+2*dpi/96<=rect.Height,"Clipped text: "+action);
            }
        }
    }
    static void CheckResizeEdges(Form view,int dpi,string qa) {
        int edge=(int)Math.Round(16*dpi/96.0);
        int rows=(int)Math.Round(88*dpi/96.0);
        int[] reference=null;
        foreach(int width in new[]{474,556,901,1100,556}) {
            view.Width=(int)Math.Round(width*dpi/96.0);
            Application.DoEvents();
            Validate(view,dpi);
            using(var image=new Bitmap(view.Width,view.Height)){
                view.DrawToBitmap(image,new Rectangle(Point.Empty,view.Size));
                int[] sample=new int[2*edge*rows];
                int i=0;
                for(int y=0;y<rows;y++)
                    for(int x=0;x<edge;x++){
                        sample[i++]=image.GetPixel(x,y).ToArgb();
                        sample[i++]=image.GetPixel(image.Width-1-x,y).ToArgb();
                    }
                if(reference==null) reference=sample;
                else for(i=0;i<sample.Length;i++) {
                    if(reference[i]==sample[i]) continue;
                    // GDI+ may round a subpixel antialias blend up or down by one level.
                    Color a=Color.FromArgb(reference[i]), b=Color.FromArgb(sample[i]);
                    Check(Math.Abs(a.R-b.R)<=1 && Math.Abs(a.G-b.G)<=1 && Math.Abs(a.B-b.B)<=1,
                        "Title edge changed at "+dpi+" DPI / "+width+" DIP, sample "+i);
                }
                if(dpi==168 && (width==474 || width==901))
                    image.Save(Path.Combine(qa,"resize-"+width+".png"));
            }
        }
    }
    [STAThread] static int Main(string[] args) {
        try {
            Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
            string app=Path.GetFullPath(args[0]),qa=Path.GetFullPath(args[1]);Directory.CreateDirectory(qa);
            var asm=Assembly.LoadFrom(Path.Combine(app,"玻璃窗.exe"));
            foreach (string file in new[]{"玻璃窗.exe",Path.Combine("plugins","smart-p","玻璃窗.智能P键.exe")}) {
                var version=System.Diagnostics.FileVersionInfo.GetVersionInfo(Path.Combine(app,file));
                Check(version.ProductName=="玻璃窗" && version.OriginalFilename==Path.GetFileName(file),"Windows product name or filename");
            }
            var profilePath=asm.GetType("LimbusLoader.Program").GetMethod("DefaultProfile",BindingFlags.Static|BindingFlags.NonPublic);
            var localData=Path.Combine(qa,"profile-path-"+Guid.NewGuid().ToString("N"));
            var current=Path.Combine(localData,"玻璃窗","Loader");
            var legacy=Path.Combine(localData,"SmartP","Loader");
            Func<string> selected=()=>(string)profilePath.Invoke(null,new object[]{localData});
            Check(selected()==current,"New profile path");
            Directory.CreateDirectory(legacy);
            Check(selected()==legacy,"Keep existing plugin settings");
            Directory.CreateDirectory(current);
            Check(selected()==current,"Prefer current profile");
            var type=asm.GetType("LimbusLoader.Catalog");
            using(var catalog=(IDisposable)Activator.CreateInstance(type,new object[]{Path.Combine(app,"plugins"),qa}))
            using(var view=(Form)Activator.CreateInstance(asm.GetType("LimbusLoader.Dashboard"),new object[]{catalog})){
                type.GetMethod("Restore").Invoke(catalog,null);
                Check(view.Text=="玻璃窗" && view.AccessibleName=="玻璃窗","Application title");
                view.ShowInTaskbar=false;view.Opacity=0;view.Show();Application.DoEvents();
                Check(view.Icon!=null && view.FormBorderStyle==FormBorderStyle.None,"Window chrome or icon");
                int actual=(int)GetDpiForWindow(view.Handle);
                Console.WriteLine("Actual monitor: "+actual+" DPI. Initial client "+view.ClientSize);
                Check(Math.Abs(view.ClientSize.Width-Math.Round(556*actual/96.0))<=1 &&
                      Math.Abs(view.ClientSize.Height-Math.Round(302*actual/96.0))<=1,"Unexpected startup dimensions");
                Validate(view,actual);
                using(var shot=new Bitmap(view.Width,view.Height)) {
                    view.DrawToBitmap(shot,new Rectangle(Point.Empty,view.Size));shot.Save(Path.Combine(qa,"manager-initial.png"));
                }
                foreach(var sample in new[]{new[]{90,35,2},new[]{1,60,10}}) {
                    var screen=view.PointToScreen(new Point(sample[0]*actual/96,sample[1]*actual/96));
                    var packed=(IntPtr)((screen.X&0xffff)|((screen.Y&0xffff)<<16));
                    Check(SendMessage(view.Handle,0x84,IntPtr.Zero,packed).ToInt32()==sample[2],"Drag or resize hit test");
                }
                using(var icon=Icon.ExtractAssociatedIcon(Path.Combine(app,"玻璃窗.exe")))
                    Check(icon!=null && icon.Width>=16,"Missing shell icon");
                foreach(int dpi in new[]{96,120,144,168,192}){
                    foreach(int width in new[]{474,556}){
                        SetDpi(view,dpi,width); Validate(view,dpi);
                        if(width==556)using(var bitmap=new Bitmap(view.ClientSize.Width,view.ClientSize.Height)){
                            view.DrawToBitmap(bitmap,new Rectangle(Point.Empty,view.Size));bitmap.Save(Path.Combine(qa,"manager-"+dpi+".png"));
                        }
                    }
                    CheckResizeEdges(view,dpi,qa);
                    Console.WriteLine("Verified fixed title edges, size, spacing and label extents at "+dpi+" DPI, normal and minimum width.");
                }
                // Exercise the real actions from the shipping form.
                Find(view,"停用").PerformClick();Application.DoEvents();
                Check(Find(view,"启用")!=null && !Find(view,"设置").Enabled,"Disable state");
                Find(view,"启用").PerformClick();Application.DoEvents();Check(Find(view,"设置").Enabled,"Enable state");
                Find(view,"刷新").PerformClick();
                Find(view,"最大化").PerformClick();Application.DoEvents();Check(view.WindowState==FormWindowState.Maximized,"Maximize");
                Find(view,"还原").PerformClick();Application.DoEvents();Check(view.WindowState==FormWindowState.Normal,"Restore");
                Find(view,"最小化").PerformClick();Application.DoEvents();Check(view.WindowState==FormWindowState.Minimized,"Minimize");
                view.WindowState=FormWindowState.Normal;Application.DoEvents();
                Find(view,"退出程序").PerformClick();Application.DoEvents();Check(view.IsDisposed,"Exit");
                Console.WriteLine("Disable, enable, refresh, maximize, restore and exit passed.");
            }
            string modules=Path.Combine(qa,"many");
            Directory.CreateDirectory(modules);
            for(int i=0;i<6;i++) {
                string dir=Path.Combine(modules,"sample"+i);
                Directory.CreateDirectory(dir);
                File.WriteAllText(Path.Combine(dir,"plugin.json"),"{\"api\":1,\"id\":\"sample"+i+"\",\"name\":\"用于排版测试的很长的插件名称 "+i+"\",\"version\":\"2.0.30-preview.10\",\"description\":\"用于测试截断和按钮位置的描述。\",\"entry\":\"sample.exe\",\"capabilities\":[\"turn\"]}");
                File.WriteAllBytes(Path.Combine(dir,"sample.exe"),new byte[0]);
            }
            using(var cat=(IDisposable)Activator.CreateInstance(type,new object[]{modules,Path.Combine(qa,"many-profile")}))
            using(var view=(Form)Activator.CreateInstance(asm.GetType("LimbusLoader.Dashboard"),new object[]{cat})) {
                view.Opacity=0;view.ShowInTaskbar=false;view.Show();Application.DoEvents();
                SetDpi(view,168,474);
                Check(Find(view,"下一页")!=null && !Find(view,"上一页").Enabled,"Paging state");
                for(int page=0;page<5;page++)Find(view,"下一页").PerformClick();
                Check(!Find(view,"下一页").Enabled && Find(view,"上一页").Enabled,"Last page");
                for(int page=0;page<5;page++)Find(view,"上一页").PerformClick();
                Check(!Find(view,"上一页").Enabled,"First page");
            }
            Console.WriteLine("Six installed plugins passed the paged-list test.");
            return 0;
        }catch(Exception e){ Console.Error.WriteLine(e);return 1; }
    }
}
