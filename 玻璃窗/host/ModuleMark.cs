using System.Drawing;
using System.Drawing.Drawing2D;

namespace LimbusLoader {
    internal static class ModuleMark {
        internal static void Draw(Graphics g, Rectangle box) {
            Color metal = MenuArt.Gold;
            var state = g.Save();
            g.TranslateTransform(box.Left, box.Top);
            g.ScaleTransform(box.Width/48f, box.Height/48f);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            MenuArt.PaintPanel(g, new Rectangle(1,1,46,46), 8, Color.FromArgb(47,45,39), Color.FromArgb(26,25,24), metal);
            bool small = box.Width <= 24;
            using (var sleepers = new Pen(MenuArt.Rule, small ? 2.5f : 1.5f))
            using (var rail = new Pen(metal, small ? 2.6f : 1.8f)) {
                int step = small ? 12 : 6;
                for (int y = 12; y <= 36; y += step) g.DrawLine(sleepers, 12, y, 27, y);
                g.DrawLine(rail, 15, 10, 15, 38);
                g.DrawLine(rail, 22, 10, 22, 38);
                g.DrawLines(rail, new[] { new Point(22,30), new Point(35,17), new Point(35,10) });
                g.DrawLines(rail, new[] { new Point(22,22), new Point(28,16), new Point(28,10) });
            }
            g.Restore(state);
        }
    }
}
