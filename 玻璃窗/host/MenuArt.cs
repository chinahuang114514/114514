using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Windows.Forms;

namespace LimbusLoader {
    // All design dimensions and font sizes use the same 96 DPI coordinate system.
    sealed class MenuArt : IDisposable {
        public static readonly Color Ground = Color.FromArgb(26, 25, 24);
        public static readonly Color Steel = Color.FromArgb(34, 34, 32);
        public static readonly Color Gold = Color.FromArgb(214, 170, 105);
        public static readonly Color Ivory = Color.FromArgb(246, 235, 216);
        public static readonly Color Muted = Color.FromArgb(188, 177, 158);
        public static readonly Color Rule = Color.FromArgb(105, 88, 64);
        public static readonly Color DarkRule = Color.FromArgb(64, 59, 51);
        public static readonly Color Ink = Color.FromArgb(38, 32, 24);
        public static readonly Color Fault = Color.FromArgb(218, 143, 116);
        public float Scale { get; private set; }
        public Font Heading, Name, Body, Action, Small, Code, Key;
        public const TextFormatFlags Letters = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix |
            TextFormatFlags.SingleLine | TextFormatFlags.VerticalCenter | TextFormatFlags.PreserveGraphicsClipping;

        public bool PresentingResize;
        [System.Runtime.InteropServices.DllImport("user32.dll")]
        static extern bool ValidateRect(IntPtr window,IntPtr rectangle);
        public bool SkipHiddenPaint(ref Message m) {
            if (!PresentingResize || m.Msg!=0x000F || m.WParam!=IntPtr.Zero) return false;
            ValidateRect(m.HWnd,IntPtr.Zero);
            m.Result=IntPtr.Zero;
            return true;
        }
        public MenuArt() { SetDpi(96); }
        Font Face(string family, float pixels, FontStyle style) {
            return new Font(family, pixels * Scale, style, GraphicsUnit.Pixel);
        }
        public void SetDpi(int dpi) {
            Scale = dpi / 96f;
            ReleaseFonts();
            Heading = Face("Microsoft YaHei UI", 28, FontStyle.Bold);
            Name = Face("Microsoft YaHei UI", 17, FontStyle.Bold);
            Body = Face("Microsoft YaHei UI", 13, FontStyle.Regular);
            Action = Face("Microsoft YaHei UI", 14, FontStyle.Bold);
            Small = Face("Microsoft YaHei UI", 12, FontStyle.Regular);
            Key = Face("Bahnschrift", 25, FontStyle.Bold);
            Code = Face("Bahnschrift", 13, FontStyle.Bold);
        }
        public int U(float v) { return (int)Math.Round(v * Scale, MidpointRounding.AwayFromZero); }
        public int TextWidth(string text, Font font) {
            return TextRenderer.MeasureText(text, font, new Size(int.MaxValue, int.MaxValue), Letters).Width;
        }
        public void DrawTitlePlate(Graphics g, Rectangle box, int ornamentEnd) {
            PaintPanel(g, box, U(9), Color.FromArgb(48, 46, 42), Color.FromArgb(31, 30, 28), Rule);
            using (var tick = new Pen(Rule))
            using (var major = new Pen(Gold))
            using (var etched = new Pen(Color.FromArgb(61, 56, 47))) {
                int baseline = box.Bottom - U(10);
                int start = box.Left + U(15);
                for (int x = start; x <= box.Right-U(16); x += U(8)) {
                    bool primary = (x-start) % (U(8)*8) == 0;
                    g.DrawLine(primary ? major : tick, x, baseline, x, baseline + U(primary ? 5 : 3));
                }

                // Restrict the architectural linework to the open band beside the title.
                var strip = Rectangle.FromLTRB(box.Left+U(248), box.Top+U(11), ornamentEnd, baseline-U(5));
                if (strip.Width <= U(24)) return;
                var saved = g.Save();
                g.SetClip(strip, CombineMode.Intersect);
                g.SmoothingMode = SmoothingMode.AntiAlias;
                int xEnd = strip.Right-U(6), y = strip.Bottom-U(9), joint = xEnd-U(79);
                for (int offset = 0; offset <= U(6); offset += U(6)) {
                    g.DrawLine(etched, strip.Left, y+offset, xEnd, y+offset);
                    g.DrawLines(etched, new[] {new Point(joint-U(30),y+offset),
                        new Point(joint,y-U(24)+offset), new Point(xEnd,y-U(24)+offset)});
                }
                for (int x = xEnd-U(11); x > strip.Left; x -= U(13))
                    g.DrawLine(etched, x, y-U(3), x, y+U(9));
                g.Restore(saved);
            }
        }
        public static void PaintPanel(Graphics g, Rectangle bounds, int cut, Color top, Color bottom, Color edge) {
            if (bounds.Width <= 1 || bounds.Height <= 1) return;
            var corners = Corners(bounds,cut);
            using (var fill = new LinearGradientBrush(bounds, top, bottom, 90f))
                g.FillPolygon(fill,corners);
            using (var outline = new Pen(edge)) g.DrawPolygon(outline,corners);
        }
        public static void Type(Graphics g, string text, Font font, Rectangle box, Color color, TextFormatFlags extra) {
            if (box.Width > 0 && box.Height > 0)
                TextRenderer.DrawText(g, text, font, box, color, Letters | extra);
        }
        public static Point[] Corners(Rectangle r, int cut) {
            int l = r.Left, t = r.Top, x = r.Right - 1, y = r.Bottom - 1;
            return new[] {new Point(l + cut, t), new Point(x, t), new Point(x, y - cut),
                new Point(x - cut, y), new Point(l, y), new Point(l, t + cut)};
        }
        void ReleaseFonts() {
            foreach (var f in new[] {Heading, Name, Body, Action, Small, Code, Key})
                if (f != null) f.Dispose();
        }
        public void Dispose() { ReleaseFonts(); }
    }

    enum ButtonKind { Standard, Install, Enable, Exit, Minimize, Maximize, Close, Prev, Next }

    sealed class MenuButton : Button {
        readonly MenuArt art;
        readonly ButtonKind kind;
        bool hovered, pressed;
        Font measuredFont;
        string measuredText;
        int measuredWidth;
        public MenuButton(MenuArt art, string text, ButtonKind kind, Action action) {
            this.art = art;
            this.kind = kind;
            Text = AccessibleName = text;
            AutoSize = false;
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            BackColor = MenuArt.Ground;
            Cursor = Cursors.Hand;
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true);
            Click += (s, e) => action();
        }
        protected override void OnSizeChanged(EventArgs e) {
            base.OnSizeChanged(e);
            if (art == null || Width < 3 || Height < 3) return;
            // The unused corners reveal the painted parent, including the title plate.
            using (var path = new GraphicsPath()) {
                path.AddPolygon(MenuArt.Corners(new Rectangle(0,0,Width+1,Height+1),
                    art.U(kind >= ButtonKind.Minimize ? 3 : 5)));
                Region = new Region(path);
            }
        }
        public int NaturalWidth {
            get {
                if (art.Action != measuredFont || Text != measuredText) {
                    measuredFont = art.Action;
                    measuredText = Text;
                    measuredWidth = Math.Max(art.U(62),art.TextWidth(measuredText,measuredFont)+art.U(34));
                }
                return measuredWidth;
            }
        }
        protected override void OnMouseEnter(EventArgs e) { base.OnMouseEnter(e); hovered = true; Invalidate(); }
        protected override void OnMouseLeave(EventArgs e) { base.OnMouseLeave(e); hovered = false; Invalidate(); }
        protected override void OnMouseDown(MouseEventArgs e) { base.OnMouseDown(e); pressed = e.Button == MouseButtons.Left; Invalidate(); }
        protected override void OnMouseUp(MouseEventArgs e) { base.OnMouseUp(e); pressed = false; Invalidate(); }
        protected override void OnMouseCaptureChanged(EventArgs e) { base.OnMouseCaptureChanged(e); if (!Capture) pressed = false; Invalidate(); }
        protected override void OnGotFocus(EventArgs e) { base.OnGotFocus(e); Invalidate(); }
        protected override void OnLostFocus(EventArgs e) { base.OnLostFocus(e); Invalidate(); }
        protected override void WndProc(ref Message m) {
            if (art!=null && art.SkipHiddenPaint(ref m)) return;
            base.WndProc(ref m);
        }
        protected override void OnPaint(PaintEventArgs e) {
            if (Width < 3 || Height < 3) return;
            Graphics g = e.Graphics;
            g.Clear(BackColor);
            bool glyph = kind >= ButtonKind.Minimize;
            bool accent = Enabled && (kind == ButtonKind.Install || kind == ButtonKind.Enable);
            bool hot = hovered && Enabled;
            bool danger = kind == ButtonKind.Exit || kind == ButtonKind.Close;
            Color fill = !Enabled ? Color.FromArgb(34, 33, 31) :
                pressed ? Color.FromArgb(78, 63, 45) :
                accent ? (hot ? Color.FromArgb(235, 195, 130) : MenuArt.Gold) :
                danger ? (hot ? Color.FromArgb(91, 53, 43) : Color.FromArgb(53, 38, 33)) :
                hot ? Color.FromArgb(65, 59, 48) : Color.FromArgb(44, 43, 39);
            Color edge = !Enabled ? MenuArt.DarkRule : accent || hot ? MenuArt.Gold :
                danger ? Color.FromArgb(133, 82, 64) : MenuArt.Rule;
            Color lower = accent && !pressed ? Color.FromArgb(191, 144, 84) : ControlPaint.Dark(fill,0.12f);
            MenuArt.PaintPanel(g, ClientRectangle, art.U(glyph ? 3 : 5), fill, lower, edge);
            Color ink = !Enabled ? Color.FromArgb(151, 143, 129) :
                accent && !pressed ? MenuArt.Ink : danger ? MenuArt.Fault : MenuArt.Ivory;
            if (glyph) PaintGlyph(g, ink);
            else MenuArt.Type(g, Text, art.Action, ClientRectangle, ink, TextFormatFlags.HorizontalCenter);
            if (Focused && ShowFocusCues) {
                var r = ClientRectangle;
                r.Inflate(-art.U(4), -art.U(4));
                ControlPaint.DrawFocusRectangle(g, r, ink, fill);
            }
        }
        void PaintGlyph(Graphics g, Color ink) {
            int x = Width/2, y = Height/2, m = art.U(4);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using (var p = new Pen(ink, Math.Max(1, art.U(1.4f)))) {
                if (kind == ButtonKind.Minimize) g.DrawLine(p, x-m, y+m/2, x+m, y+m/2);
                else if (kind == ButtonKind.Close) {
                    g.DrawLine(p, x-m, y-m, x+m, y+m); g.DrawLine(p, x+m, y-m, x-m, y+m);
                } else if (kind == ButtonKind.Maximize) {
                    var form = FindForm();
                    if (form != null && form.WindowState == FormWindowState.Maximized) {
                        g.DrawRectangle(p, x-m+2, y-m-1, 2*m-1, 2*m-1);
                        using (var b = new SolidBrush(BackColor)) g.FillRectangle(b, x-m-1, y-m+2, 2*m-1, 2*m-1);
                        g.DrawRectangle(p, x-m-1, y-m+2, 2*m-1, 2*m-1);
                    } else g.DrawRectangle(p, x-m, y-m, 2*m, 2*m);
                } else {
                    int d = kind == ButtonKind.Next ? 1 : -1;
                    g.DrawLines(p, new[] {new Point(x-d*m/2, y-m), new Point(x+d*m/2, y), new Point(x-d*m/2, y+m)});
                }
            }
        }
    }
}