using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Windows.Forms;
using System.Threading;

class Drag {
    [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr hwnd,int msg,IntPtr wp,IntPtr lp);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hwnd,IntPtr after,int x,int y,int w,int h,uint flags);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("dwmapi.dll")] static extern int DwmFlush();
    [DllImport("user32.dll")] static extern bool GetLayeredWindowAttributes(IntPtr hwnd,out uint key,out byte alpha,out uint flags);

    static Control Find(Control c,string name) {
        foreach(Control child in c.Controls) {
            if(child.Visible && child.Text==name) return child;
            var nested=Find(child,name); if(nested!=null) return nested;
        }
        return null;
    }
    // Read a small glyph area from the composited desktop, without making the
    // window repaint. A DrawToBitmap capture would hide partially presented frames.
    sealed class Landmark {
        readonly Func<Rectangle> bounds;
        readonly Bitmap sample;
        struct Stroke { public Point point; public Color color; }
        readonly List<Stroke> strokes=new List<Stroke>();
        static int Distance(Color a, Color b) {
            return Math.Max(Math.Abs(a.R-b.R),Math.Max(Math.Abs(a.G-b.G),Math.Abs(a.B-b.B)));
        }
        public Landmark(Func<Rectangle> bounds) {
            this.bounds=bounds;
            var r=bounds(); sample=new Bitmap(r.Width,r.Height);
            Read();
            // Select glyph edges on both light and dark controls. Flat button faces
            // cannot establish an anchor, including when a frame is blank.
            for(int y=1;y<sample.Height-1;y+=2) for(int x=1;x<sample.Width-1;x+=2) {
                var c=sample.GetPixel(x,y);
                if(Distance(c,sample.GetPixel(x+1,y))>=45 || Distance(c,sample.GetPixel(x,y+1))>=45)
                    strokes.Add(new Stroke {point=new Point(x,y),color=c});
            }
            if(strokes.Count<12) throw new Exception("Reference glyphs were not visible");
        }
        void Read() {
            using(var g=Graphics.FromImage(sample)) g.CopyFromScreen(bounds().Location,Point.Empty,sample.Size);
        }
        public bool Visible() {
            Read(); int found=0;
            foreach(var stroke in strokes) {
                if(Distance(sample.GetPixel(stroke.point.X,stroke.point.Y),stroke.color)<=24) found++;
            }
            return found>=strokes.Count*0.94;
        }
        public void Dispose() { sample.Dispose(); }
    }
    static Rectangle Center(Control b,int w,int h) {
        return b.RectangleToScreen(new Rectangle((b.Width-w)/2,(b.Height-h)/2,w,h));
    }
    // The anchor stays at the same screen coordinates throughout each gesture.
    // A separate thread checks it at compositor cadence even while the UI thread
    // is inside WM_SIZE, relayout or paint. It does not force a synchronous redraw.
    static bool CheckInFlight(Form form,Func<int,int> u,int ox,int oy) {
        int frames=0, misses=0;
        SendMessage(form.Handle,0x0231,IntPtr.Zero,IntPtr.Zero);
        for(int phase=0;phase<3;phase++) {
            int firstFrame=frames, firstMiss=misses;
            int w=u(504),h=u(316),right=ox+w+u(180),bottom=oy+h+u(120);
            form.Bounds=new Rectangle(phase==1?right-w:ox,phase==2?bottom-h:oy,w,h);
            Application.DoEvents(); DwmFlush(); DwmFlush();
            Rectangle fixedArea = phase==0 ? form.RectangleToScreen(new Rectangle(u(80),u(40),u(105),u(29))) :
                phase==1 ? Center(Find(form,"启用"),u(30),u(20)) : Center(Find(form,"退出程序"),u(58),u(20));
            var fixedMark=new Landmark(()=>fixedArea);
            using(var done=new ManualResetEvent(false)) {
                Exception fault=null;
                var reader=new Thread(delegate() {
                    try {
                        while(!done.WaitOne(0)) {
                            DwmFlush();
                            if(done.WaitOne(0)) break;
                            frames++;
                            if(!fixedMark.Visible()) misses++;
                        }
                    } catch(Exception ex) { fault=ex; }
                });
                reader.Start();
                try {
                    for(int i=0;i<73;i++){
                        int step=i%36, d=step<18 ? step : 36-step;
                        int width=w+(phase==2?0:u(10*d)),height=h+(phase==2?u(7*d):0);
                        SetWindowPos(form.Handle,IntPtr.Zero,phase==1?right-width:ox,phase==2?bottom-height:oy,width,height,0x14);
                        Application.DoEvents();
                        Thread.Sleep(4);
                    }
                } finally {done.Set();reader.Join();fixedMark.Dispose();}
                if(fault!=null) throw fault;
                Console.WriteLine("Gesture {0}: {1}/{2} mismatches",phase,misses-firstMiss,frames-firstFrame);
            }
        }
        SendMessage(form.Handle,0x0232,IntPtr.Zero,IntPtr.Zero);
        Console.WriteLine("Independent in-motion samples: {0}; samples with missing or displaced anchored text: {1}.",frames,misses);
        return frames>0 && misses==0;
    }
    [STAThread] static int Main(string[] args) {
        try {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            var assembly=Assembly.LoadFrom(Path.Combine(Path.GetFullPath(args[0]),"SmartP.Loader.exe"));
            var catalogType=assembly.GetType("LimbusLoader.Catalog");
            using(var catalog=(IDisposable)Activator.CreateInstance(catalogType,new object[]{Path.GetFullPath(args[1]),Path.GetFullPath(args[2])}))
            using(var form=(Form)Activator.CreateInstance(assembly.GetType("LimbusLoader.Dashboard"),new object[]{catalog})) {
                var work=Screen.PrimaryScreen.WorkingArea;
                form.StartPosition=FormStartPosition.Manual;
                form.Location=new Point(work.Left+24,work.Top+24);
                form.ShowInTaskbar=false; form.TopMost=true; form.Show(); Application.DoEvents();
                int dpi=(int)GetDpiForWindow(form.Handle);
                Func<int,int> u=n=>(int)Math.Round(n*dpi/96.0,MidpointRounding.AwayFromZero);
                int ox=work.Left+u(20),oy=work.Top+u(20);
                form.Bounds=new Rectangle(ox,oy,u(504),u(316));
                Application.DoEvents(); DwmFlush(); DwmFlush();
                var first=Find(form,"启用");
                if(first==null) throw new Exception("Test requires a disabled plugin");
                var firstHandle=first.Handle;
                var title=new Landmark(()=>form.RectangleToScreen(new Rectangle(u(80),u(40),u(105),u(29))));
                var footer=new Landmark(()=>Center(Find(form,"退出程序"),u(58),u(20)));
                var action=new Landmark(()=>Center(Find(form,"启用"),u(30),u(20)));
                int disturbed=0, missingTitle=0,missingFooter=0,missingAction=0,frames=0;
                var costs=new List<double>();
                try {
                    SendMessage(form.Handle,0x0231,IntPtr.Zero,IntPtr.Zero); // WM_ENTERSIZEMOVE
                    for(int phase=0;phase<4;phase++) for(int i=0;i<33;i++) {
                        int d=i<17?i:32-i;
                        int x=ox,y=oy,w=u(504),h=u(316);
                        if(phase==0) {x+=u(7*d);y+=u(3*d);}           // Move, fixed size.
                        if(phase==1) w+=u(12*d);                       // Right edge.
                        if(phase==2) {x+=u(192-12*d);w+=u(12*d);}     // Left edge, fixed right.
                        if(phase==3) {y+=u(176-11*d);h+=u(11*d);}     // Top edge, more rows appear.
                        var elapsed=Stopwatch.StartNew();
                        if(!SetWindowPos(form.Handle,IntPtr.Zero,x,y,w,h,0x14)) throw new Exception("SetWindowPos failed");
                        Application.DoEvents(); elapsed.Stop();
                        costs.Add(elapsed.Elapsed.TotalMilliseconds);
                        if(!form.Bounds.Equals(new Rectangle(x,y,w,h))) throw new Exception("Drag bounds diverged");
                        if(Find(form,"启用").Handle!=firstHandle) disturbed++;
                        DwmFlush();
                        if(!title.Visible())missingTitle++;
                        if(!footer.Visible())missingFooter++;
                        if(!action.Visible())missingAction++;
                        frames++;
                    }
                    SendMessage(form.Handle,0x0232,IntPtr.Zero,IntPtr.Zero);
                } finally {title.Dispose();footer.Dispose();action.Dispose();}
                costs.Sort();
                Console.WriteLine("{0} samples at {1} DPI. Missing title/footer/row: {2}/{3}/{4}; frames with a replaced first button: {5}. Window update median {6:F1} ms, p95 {7:F1} ms.",
                    frames,dpi,missingTitle,missingFooter,missingAction,disturbed,costs[costs.Count/2],costs[(int)(costs.Count*0.95)]);
                bool inFlight = CheckInFlight(form,u,ox,oy);
                uint key,flags;byte alpha;
                // Cancel in mid-resize, then interact with the original HWND.
                SendMessage(form.Handle,0x0231,IntPtr.Zero,IntPtr.Zero);
                form.Width+=u(24);Application.DoEvents();
                if(!GetLayeredWindowAttributes(form.Handle,out key,out alpha,out flags) || alpha!=1)
                    throw new Exception("Resize presentation did not start");
                SendMessage(form.Handle,0x001F,IntPtr.Zero,IntPtr.Zero);
                SendMessage(form.Handle,0x0232,IntPtr.Zero,IntPtr.Zero);
                Application.DoEvents();
                if(!GetLayeredWindowAttributes(form.Handle,out key,out alpha,out flags) || alpha!=255)
                    throw new Exception("Native window opacity was not restored");
                var next=Find(form,"下一页") as Button;
                if(next!=null && next.Enabled) {
                    next.PerformClick();Application.DoEvents();
                    if(!Find(form,"上一页").Enabled) throw new Exception("Controls did not accept input after cancellation");
                }
                Console.WriteLine("Cancellation restored the input window and its controls.");
                return inFlight && disturbed==0 && missingTitle+missingFooter+missingAction==0 ? 0:1;
            }
        } catch(Exception e) { Console.Error.WriteLine(e);return 1; }
    }
}
