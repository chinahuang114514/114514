using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

namespace LimbusLoader {
    sealed class Dashboard : Form {
        internal const string Caption = "玻璃窗";
        const int HeaderBottom = 88, ListTop = 128, RowHeight = 74, RowGap = 8, BottomSpace = 100;
        readonly Catalog catalog;
        readonly MenuArt art = new MenuArt();
        readonly List<PluginRow> rows = new List<PluginRow>();
        readonly System.Windows.Forms.Timer watch = new System.Windows.Forms.Timer();
        readonly ToolTip tips = new ToolTip();
        MenuButton install, refresh, eventsBtn, injectBtn, exit, minimize, maximize, close, previous, next;
        EventLogWindow logWindow;
        ConnectionSnapshot connSnap;
        Installed[] items = new Installed[0];
        int page, capacity, dpi = 96, active;
        string fingerprint, notice;
        bool ready, arranging, sizing, triedSurface;
        ResizeSurface surface;

        public Dashboard(Catalog catalog) {
            this.catalog = catalog;
            Text = AccessibleName = Caption;
            FormBorderStyle = FormBorderStyle.None;
            AutoScaleMode = AutoScaleMode.None;
            StartPosition = FormStartPosition.CenterScreen;
            DoubleBuffered = true;
            ResizeRedraw = true;
            BackColor = MenuArt.Ground;
            using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("loader.ico"))
            using (var embedded = new Icon(stream)) Icon = (Icon)embedded.Clone();
            install = Make("安装插件", ButtonKind.Install, Install);
            refresh = Make("刷新", ButtonKind.Standard, () => { catalog.Scan(); catalog.Monitor.TriggerPollAsync(); Reload(); });
            eventsBtn = Make("事件日志", ButtonKind.Standard, OpenLogWindow);
            injectBtn = Make("注入", ButtonKind.Enable, RunInject);
            exit = Make("退出程序", ButtonKind.Exit, Close);
            minimize = Make("最小化", ButtonKind.Minimize, () => WindowState = FormWindowState.Minimized);
            maximize = Make("最大化", ButtonKind.Maximize, ToggleMaximize);
            close = Make("关闭程序", ButtonKind.Close, Close);
            previous = Make("上一页", ButtonKind.Prev, () => TurnPage(-1));
            next = Make("下一页", ButtonKind.Next, () => TurnPage(1));
            for (int i = 0; i < Controls.Count; i++) Controls[i].TabIndex = 100 + i;
            catalog.ExitRequested += RequestExit;
            watch.Interval = 600;
            watch.Tick += (s,e) => {
                catalog.Monitor.TriggerPollAsync();
                if (Fingerprint() != fingerprint) Reload();
            };
            ready = true;
            Size = new Size(620, InitialHeight());
            Shown += (s,e) => { catalog.Monitor.TriggerPollAsync(); Reload(); watch.Start(); };
        }
        int InitialHeight() { return ListTop + BottomSpace + Math.Max(1, Math.Min(4,catalog.All.Length))*(RowHeight+RowGap) - RowGap; }
        int U(float n) { return art.U(n); }
        MenuButton Make(string text, ButtonKind type, Action action) {
            var button = new MenuButton(art, text, type, () => {
                try { action(); } catch (Exception ex) { ShowNotice(ex.GetBaseException().Message); }
            });
            Controls.Add(button);
            if (type >= ButtonKind.Minimize) tips.SetToolTip(button,text);
            return button;
        }
        void ShowNotice(string message) { notice = message; tips.SetToolTip(this,message); Invalidate(); }
        void ToggleMaximize() {
            if (WindowState == FormWindowState.Maximized) WindowState = FormWindowState.Normal;
            else { MaximizedBounds = Screen.FromHandle(Handle).WorkingArea; WindowState = FormWindowState.Maximized; }
        }
        protected override CreateParams CreateParams {
            get {
                const int WS_EX_LAYERED = 0x00080000;
                var cp = base.CreateParams;
                cp.Style |= 0x40000 | 0x20000 | 0x10000 | 0x80000;
                cp.ExStyle |= WS_EX_LAYERED;
                return cp;
            }
        }
        [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr hwnd);
        [StructLayout(LayoutKind.Sequential)] struct NativeRect { public int Left, Top, Right, Bottom; }
        [StructLayout(LayoutKind.Sequential)] struct WindowPos {
            public IntPtr hwnd, after;
            public int x, y, width, height;
            public uint flags;
        }
        [DllImport("user32.dll")] static extern bool SetLayeredWindowAttributes(IntPtr hwnd,uint key,byte alpha,uint flags);
        protected override void OnHandleCreated(EventArgs e) {
            base.OnHandleCreated(e);
            SetLayeredWindowAttributes(Handle,0,(byte)Math.Round(Opacity*255),2);
            if (!ready) return;
            int detected;
            try { detected = (int)GetDpiForWindow(Handle); }
            catch (EntryPointNotFoundException) { using (var g = CreateGraphics()) detected = (int)g.DpiX; }
            ApplyDpi(detected > 0 ? detected : 96);
            Size = new Size(U(620), U(InitialHeight()));
        }
        void ApplyDpi(int newDpi) {
            dpi = newDpi;
            art.SetDpi(dpi);
            MinimumSize = new Size(U(580), U(ListTop + RowHeight + BottomSpace));
            foreach (var row in rows) row.Rescale();
            Arrange();
        }
        protected override void WndProc(ref Message m) {
            if (art!=null && art.SkipHiddenPaint(ref m)) return;
            const int NcCalc = 0x83, HitTest = 0x84, CaptionDoubleClick = 0xA3, DpiChanged = 0x02E0;
            const int EnterSizeMove=0x0231, ExitSizeMove=0x0232, CancelMode=0x001F, WindowPosChanged=0x47;
            if (m.Msg==EnterSizeMove) { sizing=true; triedSurface=false; }
            if (m.Msg==ExitSizeMove || m.Msg==CancelMode || (m.Msg==0x001C && m.WParam==IntPtr.Zero)) { sizing=false; EndPresentation(); }
            if (m.Msg == NcCalc) { m.Result=IntPtr.Zero; return; }
            const int WindowPosChanging = 0x46;
            const uint NoSize = 0x0001, NoCopyBits = 0x0100;
            if (ready && m.Msg == WindowPosChanging && m.LParam != IntPtr.Zero) {
                var pos = (WindowPos)Marshal.PtrToStructure(m.LParam, typeof(WindowPos));
                if ((pos.flags & NoSize) == 0 && (pos.width != Width || pos.height != Height)) {
                    if (sizing && surface==null && !triedSurface && Visible && Opacity==1 &&
                        WindowState==FormWindowState.Normal) StartPresentation();
                    // A top/left resize changes the screen origin as well as the client
                    // layout. Copying the previous client pixels briefly offsets the contents.
                    if (surface==null) {
                        pos.flags |= NoCopyBits;
                        Marshal.StructureToPtr(pos,m.LParam,false);
                    }
                }
            }
            if (ready && m.Msg == DpiChanged && m.LParam != IntPtr.Zero) {
                var r = (NativeRect)Marshal.PtrToStructure(m.LParam, typeof(NativeRect));
                ApplyDpi((int)(m.WParam.ToInt64() & 0xffff));
                SetBounds(r.Left, r.Top, r.Right-r.Left, r.Bottom-r.Top);
                Arrange();
                if (surface!=null && !surface.Present(true)) EndPresentation();
                m.Result = IntPtr.Zero;
                return;
            }
            if (ready && m.Msg == CaptionDoubleClick && m.WParam.ToInt32() == 2) {
                ToggleMaximize(); m.Result = IntPtr.Zero; return;
            }
            base.WndProc(ref m);
            if (m.Msg==WindowPosChanged && surface!=null &&
                (!Visible || WindowState!=FormWindowState.Normal || !surface.Present(false))) EndPresentation();
            if (!ready || m.Msg != HitTest) return;
            long pt = m.LParam.ToInt64();
            Point p = PointToClient(new Point((short)pt,(short)(pt>>16)));
            int edge = U(5);
            if (WindowState == FormWindowState.Normal) {
                bool l = p.X < edge, r = p.X >= ClientSize.Width-edge, t = p.Y < edge, b = p.Y >= ClientSize.Height-edge;
                if (l || r || t || b) {
                    m.Result = (IntPtr)(t ? (l ? 13 : r ? 14 : 12) : b ? (l ? 16 : r ? 17 : 15) : l ? 10 : 11);
                    return;
                }
            }
            if (p.Y < U(HeaderBottom) && p.X < minimize.Left) m.Result = (IntPtr)2;
        }
        void StartPresentation() {
            triedSurface=true;
            ResizeSurface next=null;
            try {
                next=new ResizeSurface(this);
                if (!next.Present(true)) return;
                // A nonzero alpha keeps the owner's native resize hit testing and capture alive.
                if (!SetLayeredWindowAttributes(Handle,0,1,2)) return;
                surface=next;
                next=null;
                art.PresentingResize=true;
            } catch (System.ComponentModel.Win32Exception) {
                // Keep the native resize path if Windows cannot create the presentation window.
            } finally {
                if (next!=null) next.Dispose();
            }
        }
        void EndPresentation(bool repaint=true) {
            if (surface==null) return;
            var preview=surface;
            surface=null;
            art.PresentingResize=false;
            try {
                if (IsHandleCreated) {
                    SetLayeredWindowAttributes(Handle,0,(byte)Math.Round(Opacity*255),2);
                    if (repaint && !Disposing && !IsDisposed) Refresh();
                }
            } finally { preview.Dispose(); }
        }
        protected override void OnResize(EventArgs e) { base.OnResize(e); if (ready) Arrange(); }
        string Fingerprint() {
            var snap = catalog.Monitor.GetSnapshot(catalog.Problems.Count, catalog.Problems.Count > 0 ? catalog.Problems[0] : "");
            var value = new System.Text.StringBuilder(catalog.ReceivedTurn ? "1" : "0");
            value.Append('|').Append(snap.Fingerprint);
            foreach (var p in catalog.All) value.Append('|').Append(p.Info.id).Append(p.Active!=null && p.Active.Alive).Append(p.Error);
            return value.ToString();
        }
        void OpenLogWindow() {
            if (logWindow == null || logWindow.IsDisposed) {
                logWindow = new EventLogWindow(catalog, AppDomain.CurrentDomain.BaseDirectory);
            }
            if (!logWindow.Visible) logWindow.Show();
            if (logWindow.WindowState == FormWindowState.Minimized) logWindow.WindowState = FormWindowState.Normal;
            logWindow.BringToFront();
            logWindow.Activate();
        }
        void RunInject() {
            ShowNotice("正在注入游戏桥接组件...");
            injectBtn.Enabled = false;
            catalog.Monitor.InjectAsync(AppDomain.CurrentDomain.BaseDirectory, (ok, msg) => {
                if (IsHandleCreated && !IsDisposed) {
                    BeginInvoke((Action)(() => {
                        injectBtn.Enabled = true;
                        Reload();
                        ShowNotice(msg);
                    }));
                }
            });
        }
        protected override void OnMouseClick(MouseEventArgs e) {
            base.OnMouseClick(e);
            if (e.Button == MouseButtons.Left && e.Y >= ClientSize.Height - U(86) && e.Y <= ClientSize.Height - U(56)) {
                OpenLogWindow();
            }
        }
        void RequestExit() {
            if (IsHandleCreated && !IsDisposed) try { BeginInvoke((Action)Close); } catch (InvalidOperationException) { }
        }
        void Install() {
            using (var dlg = new OpenFileDialog {Filter="插件清单 (plugin.json)|plugin.json", Title="选择插件清单"}) {
                if (dlg.ShowDialog(this) != DialogResult.OK) return;
                var name = catalog.Install(dlg.FileName);
                Reload();
                ShowNotice(name + " 已安装");
            }
        }
        void Reload() {
            items = catalog.All;
            active = 0;
            foreach (var p in items) if (p.Active != null && p.Active.Alive) active++;
            connSnap = catalog.Monitor.GetSnapshot(catalog.Problems.Count, catalog.Problems.Count > 0 ? catalog.Problems[0] : "");
            notice = null;
            tips.SetToolTip(this, connSnap.Detail);
            fingerprint = Fingerprint();
            capacity = 0;
            Arrange();
            if (surface!=null && !surface.Present(true)) EndPresentation();
        }
        void TurnPage(int change) {
            int to = Math.Max(0,Math.Min(PageCount-1,page+change));
            if (to == page) return;
            page = to;
            capacity = 0;
            Arrange();
        }
        int PageCount { get { return Math.Max(1,(items.Length+capacity-1)/Math.Max(1,capacity)); } }
        protected override void OnMouseWheel(MouseEventArgs e) { base.OnMouseWheel(e); if (e.Delta != 0) TurnPage(-Math.Sign(e.Delta)); }
        void BuildRows() {
            int first = page * capacity;
            int visible = Math.Min(capacity,items.Length-first);
            for (int i=rows.Count-1; i>=visible; i--) {
                rows[i].Dispose();
                rows.RemoveAt(i);
            }
            for (int i=0; i<visible; i++) {
                var p = items[first+i];
                if (i<rows.Count && rows[i].Matches(p)) continue;
                var row = new PluginRow(art, p, () => {
                    try { catalog.Settings(p.Info.id); } catch (Exception ex) { ShowNotice(ex.GetBaseException().Message); }
                }, () => {
                    try { catalog.Set(p.Info.id, !(p.Active!=null && p.Active.Alive)); Reload(); }
                    catch (Exception ex) { ShowNotice(ex.GetBaseException().Message); }
                });
                row.TabIndex = i;
                if (i<rows.Count) { rows[i].Dispose(); rows[i] = row; }
                else rows.Add(row);
                Controls.Add(row);
            }
        }
        void Arrange() {
            if (!ready || arranging || WindowState == FormWindowState.Minimized || ClientSize.Width < 5) return;
            arranging = true;
            SuspendLayout();
            try {
                int w = ClientSize.Width, h = ClientSize.Height, margin = U(21), gap = U(8);
                int count = Math.Max(1,(h-U(ListTop+BottomSpace)+U(RowGap)+1)/U(RowHeight+RowGap));
                count = Math.Min(count,Math.Max(1,items.Length));
                if (count != capacity) {
                    capacity = count;
                    page = Math.Min(page, PageCount-1);
                    BuildRows();
                }
                for (int i=0; i<rows.Count; i++) rows[i].SetBounds(margin,U(ListTop)+i*U(RowHeight+RowGap),w-2*margin,U(RowHeight));
                int x = w-margin, chrome = U(27);
                foreach (var b in new[] {close,maximize,minimize}) {
                    x -= chrome;
                    b.SetBounds(x,U(17),chrome,U(23));
                    x -= U(4);
                }
                string caption = WindowState==FormWindowState.Maximized ? "还原" : "最大化";
                if (maximize.Text != caption) {
                    maximize.Text = maximize.AccessibleName = caption;
                    tips.SetToolTip(maximize,caption);
                    maximize.Invalidate();
                }
                int foot = h-U(54), bh = U(35);
                install.SetBounds(margin,foot,install.NaturalWidth,bh);
                refresh.SetBounds(install.Right+gap,foot,refresh.NaturalWidth,bh);
                eventsBtn.SetBounds(refresh.Right+gap,foot,eventsBtn.NaturalWidth,bh);
                bool showInject = connSnap != null && connSnap.GamePid > 0 && !connSnap.BridgeLoaded;
                injectBtn.Visible = showInject;
                if (showInject) injectBtn.SetBounds(eventsBtn.Right+gap,foot,injectBtn.NaturalWidth,bh);
                exit.SetBounds(w-margin-exit.NaturalWidth,foot,exit.NaturalWidth,bh);
                bool paging = PageCount>1;
                next.Visible = previous.Visible = paging;
                if (paging) {
                    next.SetBounds(w-margin-U(25),U(96),U(25),U(23));
                    previous.SetBounds(next.Left-U(29),next.Top,U(25),U(23));
                    previous.Enabled = page>0;
                    next.Enabled = page+1<PageCount;
                }
                Invalidate();
            } finally { ResumeLayout(false); arranging = false; }
        }
        protected override void OnPaint(PaintEventArgs e) {
            base.OnPaint(e);
            if (!ready) return;
            Graphics g = e.Graphics;
            int w = ClientSize.Width, h = ClientSize.Height, left = U(21), right = w-left;
            using (var outer = new Pen(MenuArt.Rule)) g.DrawRectangle(outer,0,0,w-1,h-1);
            art.DrawTitlePlate(g,new Rectangle(U(6),U(6),w-2*U(6),U(HeaderBottom-6)),minimize.Left-U(11));
            ModuleMark.Draw(g,new Rectangle(left,U(19),U(49),U(49)));
            int titleX = U(81), titleWidth = minimize.Left-titleX-U(8);
            MenuArt.Type(g,"插件管理",art.Action,new Rectangle(titleX,U(18),titleWidth,U(19)),MenuArt.Gold,0);
            MenuArt.Type(g,Caption,art.Heading,new Rectangle(titleX,U(35),titleWidth,U(36)),MenuArt.Ivory,0);

            string listTitle = "已安装插件";
            int sectionWidth = art.TextWidth(listTitle,art.Action)+U(19);
            var section = new Rectangle(left,U(96),sectionWidth,U(25));
            MenuArt.PaintPanel(g,section,U(4),MenuArt.Steel,MenuArt.Steel,MenuArt.Rule);
            MenuArt.Type(g,listTitle,art.Action,section,MenuArt.Ivory,TextFormatFlags.HorizontalCenter);
            string count = string.Format("已启用  {0} / {1}",active,items.Length);
            if (PageCount > 1) count += string.Format("    {0}/{1} 页",page+1,PageCount);
            int infoRight = PageCount>1 ? previous.Left-U(8) : right;
            int countWidth = art.TextWidth(count,art.Small)+U(3);
            int countLeft = infoRight-countWidth;
            MenuArt.Type(g,count,art.Small,new Rectangle(countLeft,U(94),countWidth,U(28)),MenuArt.Muted,TextFormatFlags.Right);

            int lineY = U(108), ruleY = h-U(87);
            using (var rule = new Pen(MenuArt.DarkRule))
            using (var metal = new Pen(MenuArt.Rule)) {
                int lineStart = section.Right+U(7), lineEnd = countLeft-U(10);
                if (lineEnd > lineStart) g.DrawLine(rule,lineStart,lineY,lineEnd,lineY);
                // The open list is framed with two edge guides, even as its height changes.
                int top = U(ListTop), guide = U(13), leftRail = left-U(7), rightRail = right+U(6);
                g.DrawLine(rule,leftRail,top,leftRail,ruleY-U(8));
                g.DrawLine(rule,rightRail,top,rightRail,ruleY-U(8));
                foreach (int x in new[] {leftRail,rightRail}) {
                    g.DrawLine(metal,x,top,x,top+guide);
                    g.DrawLine(metal,x,ruleY-U(8)-guide,x,ruleY-U(8));
                }
                g.DrawLine(rule,left,ruleY,right,ruleY);
                g.DrawLine(metal,left,ruleY,left+U(27),ruleY);
                g.DrawLine(metal,right-U(27),ruleY,right,ruleY);
            }
            if (items.Length==0)
                MenuArt.Type(g,"未安装插件",art.Body,new Rectangle(left,U(ListTop),right-left,U(RowHeight)),MenuArt.Muted,TextFormatFlags.HorizontalCenter);
            int cy = h-U(71), radius = U(4), cx = left+radius+1;
            var lamp = new[] {new Point(cx,cy-radius),new Point(cx+radius,cy),new Point(cx,cy+radius),new Point(cx-radius,cy)};
            var snap = connSnap ?? catalog.Monitor.GetSnapshot(catalog.Problems.Count, catalog.Problems.Count > 0 ? catalog.Problems[0] : "");
            bool fault = snap.Level == ConnectionLevel.Fault || !string.IsNullOrEmpty(snap.LastReason);
            bool activeOk = snap.Level == ConnectionLevel.ActiveBattle && string.IsNullOrEmpty(snap.LastReason);
            bool filled = snap.Level != ConnectionLevel.NoGame;
            Color okGreen = Color.FromArgb(132, 206, 138);
            Color signal = fault ? MenuArt.Fault : activeOk ? okGreen : MenuArt.Gold;
            if (filled) using (var brush=new SolidBrush(signal)) g.FillPolygon(brush,lamp);
            using (var pen = new Pen(signal)) g.DrawPolygon(pen,lamp);
            string state = notice ?? snap.Summary;
            MenuArt.Type(g,state,art.Body,new Rectangle(left+U(16),cy-U(13),right-left-U(16),U(26)),
                fault ? MenuArt.Fault : activeOk ? okGreen : MenuArt.Muted,TextFormatFlags.EndEllipsis);
        }
        protected override void Dispose(bool disposing) {
            if (disposing) {
                EndPresentation();
                if (logWindow != null && !logWindow.IsDisposed) logWindow.AllowCloseAndDispose();
                watch.Dispose(); tips.Dispose();
                catalog.ExitRequested -= RequestExit;
            }
            base.Dispose(disposing);
            if (disposing) art.Dispose();
        }
    }

    static class Program {
        [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr FindWindow(string cls,string caption);
        [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr window);
        [DllImport("user32.dll")] static extern bool IsIconic(IntPtr window);
        [DllImport("user32.dll")] static extern bool ShowWindowAsync(IntPtr window,int command);
        [STAThread] static int Main() {
            Catalog activeCatalog = null;
            CrashDiag.Install(() => activeCatalog != null ? activeCatalog.Monitor : null);
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            string home = AppDomain.CurrentDomain.BaseDirectory;
            string profile = Environment.GetEnvironmentVariable("SMARTP_LOADER_PROFILE") ??
                Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"SmartP","Loader");
            bool first;
            using (var mutex=new Mutex(true,"Local\\SmartP.Loader.v1",out first)) {
                if (!first) {
                    var window = FindWindow(null,Dashboard.Caption);
                    if (window!=IntPtr.Zero) {
                        if (IsIconic(window)) ShowWindowAsync(window,9);
                        SetForegroundWindow(window);
                    }
                    return 0;
                }
                try {
                    using (var catalog=new Catalog(Path.Combine(home,"plugins"),profile)) {
                        activeCatalog = catalog;
                        using (var bus=new Bus(catalog,Bus.Name))
                        using (var window=new Dashboard(catalog)) {catalog.Restore(); Application.Run(window);}
                    }
                    return 0;
                } catch (Exception ex) {
                    string report = CrashDiag.WriteHostCrash("启动或主循环异常", ex);
                    MessageBox.Show(ex.GetBaseException().Message +
                        (string.IsNullOrEmpty(report) ? "" : ("\r\n\r\n已生成闪退诊断报告：\r\n" + report)),
                        Dashboard.Caption, MessageBoxButtons.OK, MessageBoxIcon.Error);
                    return 1;
                }
            }
        }
    }
}
