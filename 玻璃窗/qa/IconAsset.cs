using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

// Run from the repository root after compiling with a reference to System.Drawing.dll.
// IconAsset.exe qa/legacy-icon-seal.png host/loader.ico icon-preview.png
class IconAsset {
    static PointF[] Badge(float pad) {
        return new[] {new PointF(52+pad,8+pad),new PointF(210-pad,8+pad),new PointF(248-pad,47+pad),
            new PointF(248-pad,196-pad),new PointF(205-pad,240-pad),new PointF(122,250-pad),
            new PointF(49+pad,235-pad),new PointF(8+pad,194-pad),new PointF(8+pad,54+pad)};
    }
    static byte[] Render(Image atlas,int size,string preview) {
        using(var bitmap=new Bitmap(size,size,PixelFormat.Format32bppArgb))
        using(var g=Graphics.FromImage(bitmap)) {
            g.SmoothingMode=SmoothingMode.AntiAlias;
            g.InterpolationMode=InterpolationMode.HighQualityBicubic;
            g.ScaleTransform(size/256f,size/256f);
            using(var brush=new LinearGradientBrush(new Rectangle(0,0,256,256),Color.FromArgb(97,44,30),Color.FromArgb(28,23,20),70)) g.FillPolygon(brush,Badge(0));
            using(var pen=new Pen(Color.FromArgb(239,184,108),size<=24?12:5)) g.DrawPolygon(pen,Badge(2));
            if(size>=32) {
                using(var pen=new Pen(Color.FromArgb(161,103,56),2)) g.DrawPolygon(pen,Badge(8));
                // The seal and its interpolation margin retain their original coordinates.
                g.DrawImage(atlas,new Rectangle(42,29,170,194),170,196,100,112,GraphicsUnit.Pixel);
            } else {
                using(var pen=new Pen(Color.FromArgb(255,208,132),16)) {
                    g.DrawEllipse(pen,61,70,134,134);
                    g.DrawLines(pen,new[]{new Point(122,89),new Point(123,137),new Point(157,151)});
                }
                using(var b=new SolidBrush(Color.FromArgb(255,208,132)))
                    g.FillPolygon(b,new[]{new Point(106,65),new Point(127,31),new Point(149,65)});
            }
            if(size==256) bitmap.Save(preview,ImageFormat.Png);
            using(var stream=new MemoryStream()) {bitmap.Save(stream,ImageFormat.Png);return stream.ToArray();}
        }
    }
    static void Main(string[] args) {
        int[] sizes={16,20,24,32,40,48,64,96,128,256};
        using(var atlas=Image.FromFile(args[0]))
        using(var file=new BinaryWriter(File.Create(args[1]))) {
            var blobs=Array.ConvertAll(sizes,n=>Render(atlas,n,args[2]));
            int offset=6+16*sizes.Length;
            file.Write((ushort)0);file.Write((ushort)1);file.Write((ushort)sizes.Length);
            for(int i=0;i<sizes.Length;i++){
                file.Write((byte)(sizes[i]%256)); file.Write((byte)(sizes[i]%256));
                file.Write((byte)0);file.Write((byte)0);file.Write((ushort)1);file.Write((ushort)32);
                file.Write(blobs[i].Length);file.Write(offset);offset+=blobs[i].Length;
            }
            foreach(var data in blobs)file.Write(data);
        }
    }
}