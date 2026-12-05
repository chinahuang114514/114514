using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

namespace LimbusLoader {
    sealed class DoubleBufferedListView : ListView {
        public DoubleBufferedListView() {
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint, true);
        }
    }

    sealed class DarkActionButton : Button {
        bool hovered, pressed, accent;
        public bool Accent {
            get { return accent; }
            set { if (accent != value) { accent = value; Invalidate(); } }
        }
        public DarkActionButton(string text, bool isAccent) {
            Text = text;
            accent = isAccent;
            AutoSize = false;
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            Cursor = Cursors.Hand;
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true);
        }
        protected override void OnMouseEnter(EventArgs e) { base.OnMouseEnter(e); hovered = true; Invalidate(); }
        protected override void OnMouseLeave(EventArgs e) { base.OnMouseLeave(e); hovered = false; Invalidate(); }
        protected override void OnMouseDown(MouseEventArgs e) { base.OnMouseDown(e); if (e.Button == MouseButtons.Left) { pressed = true; Invalidate(); } }
        protected override void OnMouseUp(MouseEventArgs e) { base.OnMouseUp(e); pressed = false; Invalidate(); }
        protected override void OnPaint(PaintEventArgs e) {
            var g = e.Graphics;
            var r = ClientRectangle;
            Color bg = !Enabled ? Color.FromArgb(36, 35, 33) :
                pressed ? Color.FromArgb(84, 68, 48) :
                accent ? (hovered ? Color.FromArgb(232, 192, 126) : MenuArt.Gold) :
                (hovered ? Color.FromArgb(62, 57, 48) : Color.FromArgb(44, 43, 39));
            Color border = !Enabled ? MenuArt.DarkRule : (accent || hovered ? MenuArt.Gold : MenuArt.Rule);
            Color fg = !Enabled ? Color.FromArgb(145, 138, 126) :
                (accent && !pressed ? MenuArt.Ink : MenuArt.Ivory);

            using (var br = new SolidBrush(bg)) g.FillRectangle(br, r);
            using (var pen = new Pen(border)) g.DrawRectangle(pen, 0, 0, Math.Max(0, r.Width - 1), Math.Max(0, r.Height - 1));
            TextRenderer.DrawText(g, Text, Font, r, fg,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine | TextFormatFlags.NoPrefix);
        }
    }

    sealed class EventLogWindow : Form {
        static readonly Color OkColor = Color.FromArgb(132, 206, 138);
        static readonly Color InfoBlue = Color.FromArgb(146, 202, 236);
        static readonly Color WarnGold = Color.FromArgb(236, 190, 110);
        static readonly Color ErrRed = Color.FromArgb(234, 132, 114);
        static readonly Color SurfaceBg = Color.FromArgb(34, 34, 32);
        static readonly Color InputBg = Color.FromArgb(44, 43, 40);
        static readonly Color AltRowBg = Color.FromArgb(31, 30, 28);
        static readonly Color SelectedRowBg = Color.FromArgb(64, 54, 38);
        static readonly Color TimeMuted = Color.FromArgb(172, 165, 152);

        const int WmDpiChanged = 0x02E0;
        const int EmSetCueBanner = 0x1501;

        [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr hwnd);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        static extern IntPtr SendMessage(IntPtr hWnd, int msg, IntPtr wParam, string lParam);
        [StructLayout(LayoutKind.Sequential)] struct NativeRect { public int Left, Top, Right, Bottom; }

        readonly Catalog catalog;
        readonly GameMonitor monitor;
        readonly string baseDir;
        readonly System.Windows.Forms.Timer refreshTimer = new System.Windows.Forms.Timer();
        readonly ToolTip tips = new ToolTip();

        float dpiScale = 1f;
        int currentDpi;
        bool ready;
        bool allowClose;

        Font fontTitle, fontSub, fontBtn, fontBtnBold, fontUi, fontHeader, fontList, fontTime;
        ImageList rowHeightKeeper;

        Panel headerPanel;
        Label statusDot;
        Label statusTitle;
        Label statusSub;
        DarkActionButton btnInject;
        DarkActionButton btnExportDiag;
        DarkActionButton btnOpenDir;
        DarkActionButton btnCopy;
        DarkActionButton btnClear;

        Panel filterPanel;
        ComboBox filterBox;
        TextBox searchBox;
        CheckBox chkPause;
        CheckBox chkDumpTurns;
        Label countLabel;

        DoubleBufferedListView listView;
        ColumnHeader colTime, colSource, colCat, colText;

        long renderedVersion = -1;
        string renderedConnFp = "";
        int lastTipIndex = -1;

        public EventLogWindow(Catalog catalog, string baseDir) {
            this.catalog = catalog;
            this.monitor = catalog.Monitor;
            this.baseDir = baseDir;

            Text = "边狱巴士 · 连接状态与事件日志";
            AutoScaleMode = AutoScaleMode.None;
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = MenuArt.Ground;
            ForeColor = MenuArt.Ivory;

            try {
                using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("loader.ico"))
                if (stream != null) using (var embedded = new Icon(stream)) Icon = (Icon)embedded.Clone();
            } catch { }

            BuildControls();
            ready = true;
            ApplyDpi(96, true);

            refreshTimer.Interval = 500;
            refreshTimer.Tick += (s, e) => RefreshView(false);
            VisibleChanged += (s, e) => {
                if (Visible) {
                    monitor.TriggerPollAsync();
                    RefreshView(true);
                    refreshTimer.Start();
                } else {
                    refreshTimer.Stop();
                }
            };
        }

        int U(float px) {
            return (int)Math.Round(px * dpiScale, MidpointRounding.AwayFromZero);
        }

        Font MakeFont(string family, float px, FontStyle style) {
            return new Font(family, Math.Max(9f, px * dpiScale), style, GraphicsUnit.Pixel);
        }

        void ReleaseFonts() {
            var arr = new[] { fontTitle, fontSub, fontBtn, fontBtnBold, fontUi, fontHeader, fontList, fontTime };
            for (int i = 0; i < arr.Length; i++) {
                if (arr[i] != null) arr[i].Dispose();
            }
            fontTitle = fontSub = fontBtn = fontBtnBold = fontUi = fontHeader = fontList = fontTime = null;
        }

        protected override void OnHandleCreated(EventArgs e) {
            base.OnHandleCreated(e);
            if (!ready) return;
            int detected;
            try { detected = (int)GetDpiForWindow(Handle); }
            catch (EntryPointNotFoundException) { using (var g = CreateGraphics()) detected = (int)g.DpiX; }
            ApplyDpi(detected > 0 ? detected : 96, true);
            SetSearchCue();
        }

        void SetSearchCue() {
            try {
                if (searchBox != null && searchBox.IsHandleCreated) {
                    SendMessage(searchBox.Handle, EmSetCueBanner, (IntPtr)1, "搜索关键词...");
                }
            } catch { }
        }

        protected override void WndProc(ref Message m) {
            if (ready && m.Msg == WmDpiChanged && m.LParam != IntPtr.Zero) {
                var r = (NativeRect)Marshal.PtrToStructure(m.LParam, typeof(NativeRect));
                int newDpi = (int)(m.WParam.ToInt64() & 0xffff);
                ApplyDpi(newDpi > 0 ? newDpi : 96, false);
                SetBounds(r.Left, r.Top, r.Right - r.Left, r.Bottom - r.Top);
                LayoutAll();
                m.Result = IntPtr.Zero;
                return;
            }
            base.WndProc(ref m);
        }

        void ApplyDpi(int dpi, bool setDefaultWindowSize) {
            if (dpi <= 0) dpi = 96;
            bool fontChanged = (fontTitle == null || dpi != currentDpi);
            currentDpi = dpi;
            dpiScale = Math.Max(1f, dpi / 96f);

            SuspendLayout();
            headerPanel.SuspendLayout();
            filterPanel.SuspendLayout();
            try {
                if (fontChanged) {
                    var oldFonts = new[] { fontTitle, fontSub, fontBtn, fontBtnBold, fontUi, fontHeader, fontList, fontTime };

                    fontTitle = MakeFont("Microsoft YaHei UI", 16f, FontStyle.Bold);
                    fontSub = MakeFont("Microsoft YaHei UI", 12.5f, FontStyle.Regular);
                    fontBtn = MakeFont("Microsoft YaHei UI", 13f, FontStyle.Regular);
                    fontBtnBold = MakeFont("Microsoft YaHei UI", 13f, FontStyle.Bold);
                    fontUi = MakeFont("Microsoft YaHei UI", 12.5f, FontStyle.Regular);
                    fontHeader = MakeFont("Microsoft YaHei UI", 12.5f, FontStyle.Bold);
                    fontList = MakeFont("Microsoft YaHei UI", 13f, FontStyle.Regular);
                    fontTime = MakeFont("Consolas", 12.5f, FontStyle.Regular);

                    Font = fontUi;
                    headerPanel.Font = fontUi;
                    filterPanel.Font = fontUi;
                    statusDot.Font = fontTitle;
                    statusTitle.Font = fontTitle;
                    statusSub.Font = fontSub;

                    btnInject.Font = btnInject.Accent ? fontBtnBold : fontBtn;
                    btnExportDiag.Font = fontBtn;
                    btnOpenDir.Font = fontBtn;
                    btnCopy.Font = fontBtn;
                    btnClear.Font = fontBtn;

                    filterBox.Font = fontUi;
                    searchBox.Font = fontUi;
                    chkPause.Font = fontUi;
                    chkDumpTurns.Font = fontUi;
                    countLabel.Font = fontUi;
                    listView.Font = fontList;

                    for (int i = 0; i < oldFonts.Length; i++) {
                        if (oldFonts[i] != null) oldFonts[i].Dispose();
                    }

                    var oldImg = rowHeightKeeper;
                    rowHeightKeeper = new ImageList { ImageSize = new Size(1, U(27)), ColorDepth = ColorDepth.Depth32Bit };
                    listView.SmallImageList = rowHeightKeeper;
                    if (oldImg != null) oldImg.Dispose();
                }

                var wa = (IsHandleCreated ? Screen.FromHandle(Handle) : Screen.PrimaryScreen).WorkingArea;
                int minW = Math.Min(U(780), Math.Max(480, wa.Width - 40));
                int minH = Math.Min(U(460), Math.Max(360, wa.Height - 40));
                MinimumSize = new Size(minW, minH);
                if (setDefaultWindowSize) {
                    int w = Math.Min(U(1000), (int)(wa.Width * 0.90));
                    int h = Math.Min(U(620), (int)(wa.Height * 0.88));
                    Size = new Size(Math.Max(minW, w), Math.Max(minH, h));
                }

                colTime.Width = U(114);
                colSource.Width = U(72);
                colCat.Width = U(90);
            } finally {
                filterPanel.ResumeLayout(true);
                headerPanel.ResumeLayout(true);
                ResumeLayout(true);
            }

            LayoutAll();
        }

        public void AllowCloseAndDispose() {
            allowClose = true;
            refreshTimer.Stop();
            Close();
        }

        protected override void OnFormClosing(FormClosingEventArgs e) {
            if (!allowClose && e.CloseReason == CloseReason.UserClosing) {
                e.Cancel = true;
                Hide();
                return;
            }
            refreshTimer.Stop();
            base.OnFormClosing(e);
        }

        protected override void Dispose(bool disposing) {
            if (disposing) {
                refreshTimer.Dispose();
                tips.Dispose();
                if (rowHeightKeeper != null) { rowHeightKeeper.Dispose(); rowHeightKeeper = null; }
                ReleaseFonts();
            }
            base.Dispose(disposing);
        }

        void BuildControls() {
            headerPanel = new Panel {
                Dock = DockStyle.Top,
                BackColor = SurfaceBg
            };
            headerPanel.Paint += (s, e) => {
                using (var pen = new Pen(MenuArt.Rule))
                    e.Graphics.DrawLine(pen, 0, headerPanel.Height - 1, headerPanel.Width, headerPanel.Height - 1);
            };
            headerPanel.Resize += (s, e) => LayoutHeader();

            statusDot = new Label {
                Text = "●",
                AutoSize = false,
                TextAlign = ContentAlignment.MiddleCenter,
                ForeColor = MenuArt.Muted,
                BackColor = SurfaceBg
            };
            statusTitle = new Label {
                Text = "正在检测游戏连接...",
                AutoSize = false,
                AutoEllipsis = true,
                TextAlign = ContentAlignment.MiddleLeft,
                ForeColor = MenuArt.Ivory,
                BackColor = SurfaceBg
            };
            statusSub = new Label {
                Text = "请启动《边狱巴士》并完成桥接注入",
                AutoSize = false,
                AutoEllipsis = true,
                TextAlign = ContentAlignment.MiddleLeft,
                ForeColor = MenuArt.Muted,
                BackColor = SurfaceBg
            };

            btnInject = new DarkActionButton("注入桥接", true);
            btnInject.Click += (s, e) => DoInject();
            btnExportDiag = new DarkActionButton("导出诊断", false);
            btnExportDiag.Click += (s, e) => DoExportDiag();
            btnOpenDir = new DarkActionButton("日志目录", false);
            btnOpenDir.Click += (s, e) => OpenLogFolder();
            btnCopy = new DarkActionButton("复制日志", false);
            btnCopy.Click += (s, e) => CopyVisibleLogs();
            btnClear = new DarkActionButton("清空", false);
            btnClear.Click += (s, e) => { monitor.ClearEvents(); RefreshView(true); };

            tips.SetToolTip(btnInject, "将游戏桥接组件注入正在运行的《边狱巴士》");
            tips.SetToolTip(btnExportDiag, "一键打包日志、闪退报告、配置与环境摘要，方便发给开发者排查闪退");
            tips.SetToolTip(btnOpenDir, "打开本地日志、闪退报告与回合快照所在目录");
            tips.SetToolTip(btnCopy, "复制当前筛选后的全部事件日志");
            tips.SetToolTip(btnClear, "清空当前窗口中的事件列表（不删除本地日志文件）");

            headerPanel.Controls.AddRange(new Control[] {
                statusDot, statusTitle, statusSub, btnInject, btnExportDiag, btnOpenDir, btnCopy, btnClear
            });

            filterPanel = new Panel {
                Dock = DockStyle.Top,
                BackColor = MenuArt.Ground
            };
            filterPanel.Paint += (s, e) => {
                using (var pen = new Pen(MenuArt.DarkRule))
                    e.Graphics.DrawLine(pen, 0, filterPanel.Height - 1, filterPanel.Width, filterPanel.Height - 1);
            };
            filterPanel.Resize += (s, e) => LayoutFilterBar();

            filterBox = new ComboBox {
                DropDownStyle = ComboBoxStyle.DropDownList,
                BackColor = InputBg,
                ForeColor = MenuArt.Ivory,
                FlatStyle = FlatStyle.Flat
            };
            filterBox.Items.AddRange(new object[] {
                "全部事件",
                "连接与注入",
                "回合与决策",
                "目标回读",
                "闪退与诊断",
                "仅告警/错误"
            });
            filterBox.SelectedIndex = 0;
            filterBox.SelectedIndexChanged += (s, e) => RefreshView(true);

            searchBox = new TextBox {
                BackColor = InputBg,
                ForeColor = MenuArt.Ivory,
                BorderStyle = BorderStyle.FixedSingle
            };
            searchBox.HandleCreated += (s, e) => SetSearchCue();
            searchBox.TextChanged += (s, e) => RefreshView(true);

            chkPause = new CheckBox {
                Text = "暂停滚动",
                AutoSize = true,
                ForeColor = MenuArt.Muted,
                BackColor = MenuArt.Ground
            };

            chkDumpTurns = new CheckBox {
                Text = "保存回合快照",
                AutoSize = true,
                ForeColor = MenuArt.Muted,
                BackColor = MenuArt.Ground,
                Checked = monitor.DumpTurnsEnabled
            };
            tips.SetToolTip(chkDumpTurns, "勾选后每次按 P 会将当前战场状态保存为快照文件，便于排查策略问题");
            chkDumpTurns.CheckedChanged += (s, e) => {
                monitor.DumpTurnsEnabled = chkDumpTurns.Checked;
                RefreshView(true);
            };

            countLabel = new Label {
                Text = "显示 0 / 共 0 条",
                AutoSize = false,
                TextAlign = ContentAlignment.MiddleRight,
                ForeColor = MenuArt.Muted,
                BackColor = MenuArt.Ground
            };

            filterPanel.Controls.AddRange(new Control[] {
                filterBox, searchBox, chkPause, chkDumpTurns, countLabel
            });

            listView = new DoubleBufferedListView {
                Dock = DockStyle.Fill,
                View = View.Details,
                FullRowSelect = true,
                GridLines = false,
                HideSelection = false,
                BorderStyle = BorderStyle.None,
                BackColor = MenuArt.Ground,
                ForeColor = MenuArt.Ivory,
                HeaderStyle = ColumnHeaderStyle.Nonclickable,
                OwnerDraw = true
            };
            colTime = new ColumnHeader { Text = "时间" };
            colSource = new ColumnHeader { Text = "来源" };
            colCat = new ColumnHeader { Text = "分类" };
            colText = new ColumnHeader { Text = "事件内容" };
            listView.Columns.AddRange(new[] { colTime, colSource, colCat, colText });

            listView.DrawColumnHeader += OnDrawColumnHeader;
            listView.DrawItem += (s, e) => { /* Drawn per subitem */ };
            listView.DrawSubItem += OnDrawSubItem;
            listView.Resize += (s, e) => ResizeTextColumn();
            listView.KeyDown += (s, e) => {
                if (e.Control && e.KeyCode == Keys.C) CopySelectedOrAll();
            };
            listView.DoubleClick += (s, e) => CopySelectedOrAll();
            listView.MouseMove += OnListMouseMove;

            Controls.Add(listView);
            Controls.Add(filterPanel);
            Controls.Add(headerPanel);
        }

        void OnDrawColumnHeader(object sender, DrawListViewColumnHeaderEventArgs e) {
            var g = e.Graphics;
            var r = e.Bounds;
            using (var br = new SolidBrush(SurfaceBg)) g.FillRectangle(br, r);
            using (var pen = new Pen(MenuArt.Rule)) g.DrawLine(pen, r.Left, r.Bottom - 1, r.Right, r.Bottom - 1);
            using (var sep = new Pen(MenuArt.DarkRule)) g.DrawLine(sep, r.Right - 1, r.Top + U(4), r.Right - 1, r.Bottom - U(5));

            var textRect = new Rectangle(r.Left + U(8), r.Top, Math.Max(1, r.Width - U(12)), r.Height);
            TextRenderer.DrawText(g, e.Header.Text, fontHeader, textRect, MenuArt.Gold,
                TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
        }

        void OnDrawSubItem(object sender, DrawListViewSubItemEventArgs e) {
            var g = e.Graphics;
            var r = e.Bounds;
            bool selected = (e.ItemState & ListViewItemStates.Selected) != 0;
            Color bg = selected ? SelectedRowBg : ((e.ItemIndex & 1) == 1 ? AltRowBg : MenuArt.Ground);

            using (var br = new SolidBrush(bg)) g.FillRectangle(br, r);

            Font f = e.ColumnIndex == 0 ? fontTime : fontList;
            Color fg = e.ColumnIndex == 0 ? TimeMuted :
                e.ColumnIndex == 1 ? MenuArt.Muted :
                e.Item.ForeColor;

            var textRect = new Rectangle(r.Left + U(8), r.Top, Math.Max(1, r.Width - U(12)), r.Height);
            TextRenderer.DrawText(g, e.SubItem.Text, f, textRect, fg,
                TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
        }

        void OnListMouseMove(object sender, MouseEventArgs e) {
            var hit = listView.HitTest(e.Location);
            int idx = hit.Item != null ? hit.Item.Index : -1;
            if (idx == lastTipIndex) return;
            lastTipIndex = idx;
            if (idx >= 0 && idx < listView.Items.Count) {
                var item = listView.Items[idx];
                string tip = string.Format("{0} [{1} · {2}]\r\n{3}\r\n（双击或按 Ctrl+C 可复制）",
                    item.SubItems[0].Text, item.SubItems[1].Text, item.SubItems[2].Text, item.SubItems[3].Text);
                tips.SetToolTip(listView, tip);
            } else {
                tips.SetToolTip(listView, "");
            }
        }

        int MeasureButtonWidth(DarkActionButton btn) {
            var sz = TextRenderer.MeasureText(btn.Text, btn.Font, new Size(int.MaxValue, int.MaxValue),
                TextFormatFlags.SingleLine | TextFormatFlags.NoPrefix);
            return Math.Max(U(58), sz.Width + U(24));
        }

        void LayoutAll() {
            if (!ready) return;
            headerPanel.Height = U(78);
            filterPanel.Height = U(46);
            LayoutHeader();
            LayoutFilterBar();
            ResizeTextColumn();
        }

        void LayoutHeader() {
            if (!ready || headerPanel == null) return;
            int padX = U(16);
            int gap = U(8);
            int bh = U(32);
            int by = (headerPanel.ClientSize.Height - bh) / 2;

            btnClear.Size = new Size(MeasureButtonWidth(btnClear), bh);
            btnCopy.Size = new Size(MeasureButtonWidth(btnCopy), bh);
            btnOpenDir.Size = new Size(MeasureButtonWidth(btnOpenDir), bh);
            btnExportDiag.Size = new Size(MeasureButtonWidth(btnExportDiag), bh);
            btnInject.Size = new Size(MeasureButtonWidth(btnInject), bh);

            int right = headerPanel.ClientSize.Width - padX;
            btnClear.Location = new Point(right - btnClear.Width, by);
            right = btnClear.Left - gap;
            btnCopy.Location = new Point(right - btnCopy.Width, by);
            right = btnCopy.Left - gap;
            btnOpenDir.Location = new Point(right - btnOpenDir.Width, by);
            right = btnOpenDir.Left - gap;
            btnExportDiag.Location = new Point(right - btnExportDiag.Width, by);
            right = btnExportDiag.Left - gap;
            btnInject.Location = new Point(right - btnInject.Width, by);

            int dotSize = U(22);
            statusDot.SetBounds(padX, U(14), dotSize, U(26));
            int textX = statusDot.Right + U(6);
            int textW = Math.Max(U(160), btnInject.Left - textX - U(14));
            statusTitle.SetBounds(textX, U(12), textW, U(28));
            statusSub.SetBounds(textX, U(42), textW, U(24));
        }

        void LayoutFilterBar() {
            if (!ready || filterPanel == null) return;
            int padX = U(14);
            int gap = U(10);
            int h = filterPanel.ClientSize.Height;

            filterBox.Width = U(126);
            filterBox.Location = new Point(padX, (h - filterBox.Height) / 2);

            searchBox.Width = U(190);
            searchBox.Location = new Point(filterBox.Right + gap, (h - searchBox.Height) / 2);

            chkPause.Location = new Point(searchBox.Right + U(14), (h - chkPause.Height) / 2);
            chkDumpTurns.Location = new Point(chkPause.Right + U(14), (h - chkDumpTurns.Height) / 2);

            int countLeft = chkDumpTurns.Right + U(12);
            int countRight = filterPanel.ClientSize.Width - padX;
            int countW = Math.Max(U(90), countRight - countLeft);
            countLabel.SetBounds(countRight - countW, (h - U(24)) / 2, countW, U(24));
            countLabel.Visible = countRight > chkDumpTurns.Right + U(60);
        }

        void ResizeTextColumn() {
            if (!ready || listView == null) return;
            int avail = listView.ClientSize.Width - colTime.Width - colSource.Width - colCat.Width - U(4);
            colText.Width = Math.Max(U(360), avail);
        }

        void DoInject() {
            btnInject.Enabled = false;
            btnInject.Text = "注入中...";
            LayoutHeader();
            monitor.InjectAsync(baseDir, (ok, msg) => {
                if (IsHandleCreated && !IsDisposed) {
                    BeginInvoke((Action)(() => {
                        btnInject.Enabled = true;
                        btnInject.Text = "注入桥接";
                        LayoutHeader();
                        RefreshView(true);
                    }));
                }
            });
        }

        void DoExportDiag() {
            btnExportDiag.Enabled = false;
            btnExportDiag.Text = "打包中...";
            LayoutHeader();
            try {
                string zip = CrashDiag.ExportBundle(baseDir, monitor, catalog);
                RefreshView(true);
                MessageBox.Show(this,
                    "诊断包已导出并在资源管理器中选中：\r\n" + zip + "\r\n\r\n请直接将该压缩包发给开发者定位闪退原因。",
                    "玻璃窗 · 导出诊断包", MessageBoxButtons.OK, MessageBoxIcon.Information);
            } catch (Exception ex) {
                monitor.Record("ERROR", "管理器", "crash", "导出诊断包失败：" + ex.Message);
                RefreshView(true);
                MessageBox.Show(this, "导出诊断包失败：" + ex.Message, "玻璃窗 · 导出诊断包",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
            } finally {
                btnExportDiag.Enabled = true;
                btnExportDiag.Text = "导出诊断";
                LayoutHeader();
            }
        }

        void OpenLogFolder() {
            try {
                Directory.CreateDirectory(monitor.SmartPDir);
                Process.Start("explorer.exe", monitor.SmartPDir);
            } catch (Exception ex) {
                monitor.Record("ERROR", "管理器", "system", "打开日志目录失败：" + ex.Message);
            }
        }

        void CopyVisibleLogs() {
            var sb = new StringBuilder();
            foreach (ListViewItem item in listView.Items) {
                sb.Append(item.SubItems[0].Text).Append(" [").Append(item.SubItems[1].Text)
                  .Append("] [").Append(item.SubItems[2].Text).Append("] ")
                  .AppendLine(item.SubItems[3].Text);
            }
            if (sb.Length > 0) {
                try { Clipboard.SetText(sb.ToString()); } catch { }
            }
        }

        void CopySelectedOrAll() {
            if (listView.SelectedItems.Count == 0) {
                CopyVisibleLogs();
                return;
            }
            var sb = new StringBuilder();
            foreach (ListViewItem item in listView.SelectedItems) {
                sb.Append(item.SubItems[0].Text).Append(" [").Append(item.SubItems[1].Text)
                  .Append("] [").Append(item.SubItems[2].Text).Append("] ")
                  .AppendLine(item.SubItems[3].Text);
            }
            if (sb.Length > 0) {
                try { Clipboard.SetText(sb.ToString()); } catch { }
            }
        }

        bool MatchesFilter(EventEntry e, int mode, string query) {
            if (mode == 1 && e.Category != "connect") return false;
            if (mode == 2 && e.Category != "turn" && e.Category != "auto-p" && e.Category != "keyword") return false;
            if (mode == 3 && e.Category != "apply") return false;
            if (mode == 4 && e.Category != "crash" && e.Level != "ERROR") return false;
            if (mode == 5 && e.Level != "WARN" && e.Level != "ERROR") return false;
            if (!string.IsNullOrEmpty(query)) {
                string catLabel = CategoryLabel(e.Category);
                if (e.Text.IndexOf(query, StringComparison.OrdinalIgnoreCase) < 0 &&
                    catLabel.IndexOf(query, StringComparison.OrdinalIgnoreCase) < 0 &&
                    e.Source.IndexOf(query, StringComparison.OrdinalIgnoreCase) < 0)
                    return false;
            }
            return true;
        }

        static Color ColorFor(EventEntry e) {
            if (e.Level == "ERROR") return ErrRed;
            if (e.Level == "WARN") return WarnGold;
            if (e.Category == "turn" || e.Category == "apply" || e.Category == "keyword") return OkColor;
            if (e.Category == "connect") return InfoBlue;
            return MenuArt.Ivory;
        }

        static string CategoryLabel(string cat) {
            if (cat == "crash") return "闪退诊断";
            if (cat == "connect") return "连接状态";
            if (cat == "turn") return "回合决策";
            if (cat == "apply") return "目标回读";
            if (cat == "auto-p") return "自动按P";
            if (cat == "keyword") return "技能印记";
            return "系统事件";
        }

        void RefreshView(bool forceList) {
            if (!Visible) return;
            monitor.TriggerPollAsync();

            var snap = monitor.GetSnapshot(catalog.Problems.Count, catalog.Problems.Count > 0 ? catalog.Problems[0] : "");
            if (snap.Fingerprint != renderedConnFp || forceList) {
                renderedConnFp = snap.Fingerprint;
                statusTitle.Text = snap.Summary;
                statusSub.Text = snap.Detail;
                if (snap.Level == ConnectionLevel.ActiveBattle && string.IsNullOrEmpty(snap.LastReason))
                    statusDot.ForeColor = OkColor;
                else if (snap.Level == ConnectionLevel.Fault || !string.IsNullOrEmpty(snap.LastReason))
                    statusDot.ForeColor = ErrRed;
                else if (snap.Level == ConnectionLevel.NotInjected || snap.Level == ConnectionLevel.InjectedIdle)
                    statusDot.ForeColor = WarnGold;
                else
                    statusDot.ForeColor = MenuArt.Muted;

                bool needInject = snap.Level == ConnectionLevel.NotInjected;
                btnInject.Accent = needInject;
                btnInject.Font = needInject ? fontBtnBold : fontBtn;
            }

            if (chkDumpTurns.Checked != monitor.DumpTurnsEnabled) {
                chkDumpTurns.Checked = monitor.DumpTurnsEnabled;
            }

            long ver = monitor.Version;
            if (!forceList && ver == renderedVersion) return;

            EventEntry[] all = monitor.SnapshotEvents(out ver);
            renderedVersion = ver;

            int mode = filterBox.SelectedIndex;
            string query = (searchBox.Text ?? "").Trim();
            var matched = new List<EventEntry>(all.Length);
            for (int i = 0; i < all.Length; i++) {
                if (MatchesFilter(all[i], mode, query)) matched.Add(all[i]);
            }

            listView.BeginUpdate();
            try {
                listView.Items.Clear();
                for (int i = 0; i < matched.Count; i++) {
                    var ev = matched[i];
                    var item = new ListViewItem(ev.LocalTime.ToString("HH:mm:ss.fff"));
                    item.SubItems.Add(ev.Source);
                    item.SubItems.Add(CategoryLabel(ev.Category));
                    item.SubItems.Add(ev.Text);
                    item.ForeColor = ColorFor(ev);
                    listView.Items.Add(item);
                }
                if (!chkPause.Checked && listView.Items.Count > 0) {
                    listView.EnsureVisible(listView.Items.Count - 1);
                }
            } finally {
                listView.EndUpdate();
            }
            countLabel.Text = string.Format("显示 {0} / 共 {1} 条", matched.Count, all.Length);
        }
    }
}
