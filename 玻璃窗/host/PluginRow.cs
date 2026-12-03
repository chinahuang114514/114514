using System;
using System.Drawing;
using System.Windows.Forms;

namespace LimbusLoader {
    sealed class PluginRow : Panel {
        readonly MenuArt art;
        readonly Installed plugin;
        readonly Manifest manifest;
        readonly bool active;
        readonly string detail;
        readonly MenuButton settings, toggle;
        readonly ToolTip hint = new ToolTip();
        public PluginRow(MenuArt art, Installed plugin, Action configure, Action changeState) {
            this.art = art;
            this.plugin = plugin;
            manifest = plugin.Info;
            active = plugin.Active != null && plugin.Active.Alive;
            detail = Detail(plugin,active);
            AccessibleName = plugin.Info.name + " " + plugin.Info.version;
            AccessibleDescription = detail;
            BackColor = MenuArt.Ground;
            DoubleBuffered = true;
            if (plugin.Has("settings")) {
                settings = new MenuButton(art, "设置", ButtonKind.Standard, configure) {Enabled = active, TabIndex = 0};
                Controls.Add(settings);
            }
            toggle = new MenuButton(art, active ? "停用" : "启用", active ? ButtonKind.Standard : ButtonKind.Enable, changeState) {TabIndex = 1};
            Controls.Add(toggle);
            hint.SetToolTip(this, AccessibleName + Environment.NewLine + detail);
        }
        static string Detail(Installed item,bool on) {
            if (!string.IsNullOrEmpty(item.Error)) return item.Error;
            return item.Active != null && !on ? "插件已停止" : item.Info.description ?? "";
        }
        public bool Matches(Installed item) {
            bool on = item.Active!=null && item.Active.Alive;
            return plugin==item && manifest==item.Info && active==on && detail==Detail(item,on);
        }
        void PlaceButtons() {
            if (toggle == null) return;
            int h = art.U(32), x = Width - art.U(16);
            x -= toggle.NaturalWidth;
            toggle.SetBounds(x, (Height-h)/2, toggle.NaturalWidth, h);
            if (settings != null) {
                x -= art.U(7) + settings.NaturalWidth;
                settings.SetBounds(x, (Height-h)/2, settings.NaturalWidth, h);
            }
        }
        protected override void OnResize(EventArgs e) { base.OnResize(e); PlaceButtons(); Invalidate(); }
        public void Rescale() { PlaceButtons(); Invalidate(true); }
        protected override void WndProc(ref Message m) {
            if (art!=null && art.SkipHiddenPaint(ref m)) return;
            base.WndProc(ref m);
        }
        protected override void OnPaint(PaintEventArgs e) {
            base.OnPaint(e);
            if (Width < 2 || Height < 2) return;
            Graphics g = e.Graphics;
            g.Clear(MenuArt.Ground);
            MenuArt.PaintPanel(g, ClientRectangle, art.U(7),
                Color.FromArgb(43,42,38), Color.FromArgb(33,32,30), active ? MenuArt.Rule : MenuArt.DarkRule);
            int inset = art.U(12), sz = art.U(42), cy = Height/2;
            var key = new Rectangle(inset, cy-sz/2, sz, sz);
            Color metal = active ? MenuArt.Gold : MenuArt.Muted;
            MenuArt.PaintPanel(g,key,art.U(6),MenuArt.Steel,MenuArt.Ground,active ? MenuArt.Rule : MenuArt.DarkRule);
            if (manifest.id == "smart-p") {
                MenuArt.Type(g,"P",art.Key,key,metal,TextFormatFlags.HorizontalCenter);
            } else {
                int x = key.X + art.U(12), y = key.Y + art.U(13);
                int width = art.U(17), height = art.U(12);
                using (var pen = new Pen(metal,Math.Max(1,art.U(1)))) {
                    g.DrawRectangle(pen,x,y,width,height);
                    g.DrawLines(pen,new[] {new Point(x+art.U(3),y+height+art.U(4)),
                        new Point(x+width+art.U(4),y+height+art.U(4)),new Point(x+width+art.U(4),y+art.U(3))});
                }
            }
            int left = key.Right + art.U(13);
            int right = (settings == null ? toggle.Left : settings.Left) - art.U(10);
            int full = Math.Max(0, right-left);
            int gap = art.U(7);
            bool fault = !active && !string.IsNullOrEmpty(plugin.Error);
            string status = active ? "已启用" : fault ? "异常" : "未启用";
            Color signal = active ? MenuArt.Gold : fault ? MenuArt.Fault : MenuArt.Muted;
            int statusWidth = art.TextWidth(status,art.Small)+art.U(14);
            var statusBox = new Rectangle(left,cy-art.U(8),statusWidth,art.U(19));
            MenuArt.PaintPanel(g,statusBox,art.U(3),MenuArt.Ground,MenuArt.Ground,
                active ? MenuArt.Rule : MenuArt.DarkRule);
            MenuArt.Type(g,status,art.Small,statusBox,signal,TextFormatFlags.HorizontalCenter);
            MenuArt.Type(g,plugin.Info.name,art.Name,new Rectangle(left,cy-art.U(31),full,art.U(23)),
                MenuArt.Ivory,TextFormatFlags.EndEllipsis);
            MenuArt.Type(g,plugin.Info.version,art.Code,
                new Rectangle(statusBox.Right+gap,statusBox.Top,Math.Max(0,full-statusWidth-gap),statusBox.Height),
                MenuArt.Muted,TextFormatFlags.EndEllipsis);
            MenuArt.Type(g,detail,art.Body,new Rectangle(left,cy+art.U(12),full,art.U(22)),
                fault ? MenuArt.Fault : MenuArt.Muted,TextFormatFlags.EndEllipsis);
        }
        protected override void Dispose(bool disposing) { if (disposing) hint.Dispose(); base.Dispose(disposing); }
    }
}