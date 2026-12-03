using System;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace LimbusLoader {
    // During a sizing gesture the input remains on the real form. This owned
    // surface presents the new screen position, size and pixels in one operation.
    sealed class ResizeSurface : NativeWindow, IDisposable {
        const int Print = 0x0317, PrintFlags = 0x0004 | 0x0008 | 0x0010; // CLIENT, ERASEBKGND, CHILDREN
        const uint Opaque = 4;
        readonly Form owner;
        IntPtr memory, bitmap, original;
        int capacityWidth, capacityHeight;
        Rectangle presented;

        [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr window);
        [DllImport("user32.dll")] static extern int ReleaseDC(IntPtr window,IntPtr dc);
        [DllImport("gdi32.dll")] static extern IntPtr CreateCompatibleDC(IntPtr dc);
        [DllImport("gdi32.dll")] static extern IntPtr CreateCompatibleBitmap(IntPtr dc,int width,int height);
        [DllImport("gdi32.dll")] static extern IntPtr SelectObject(IntPtr dc,IntPtr obj);
        [DllImport("gdi32.dll")] static extern bool DeleteDC(IntPtr dc);
        [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr obj);
        [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr hwnd,int message,IntPtr w,IntPtr l);
        [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr hwnd,int cmd);
        [DllImport("user32.dll")] static extern bool UpdateLayeredWindow(IntPtr hwnd,IntPtr dest,
            ref Point position,ref Size size,IntPtr source,ref Point origin,uint key,IntPtr blend,uint flags);
        [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hwnd,IntPtr after,int x,int y,int w,int h,uint flags);

        public ResizeSurface(Form owner) {
            this.owner = owner;
            CreateHandle(new CreateParams {
                Parent=owner.Handle, Style=unchecked((int)0x80000000), // owned WS_POPUP
                ExStyle=0x08000000 | 0x00080000 | 0x80 | 0x20 // NOACTIVATE, LAYERED, TOOLWINDOW, TRANSPARENT
            });
        }
        bool EnsureBuffer(Size size) {
            if (bitmap!=IntPtr.Zero && size.Width<=capacityWidth && size.Height<=capacityHeight) return true;
            int width = Math.Max(capacityWidth,(size.Width+127)&~127);
            int height = Math.Max(capacityHeight,(size.Height+127)&~127);
            IntPtr desktop = GetDC(IntPtr.Zero);
            if (desktop==IntPtr.Zero) return false;
            try {
                if (memory==IntPtr.Zero) memory=CreateCompatibleDC(desktop);
                if (memory==IntPtr.Zero) return false;
                IntPtr next=CreateCompatibleBitmap(desktop,width,height);
                if (next==IntPtr.Zero) return false;
                IntPtr previous=SelectObject(memory,next);
                if (previous==IntPtr.Zero || previous==new IntPtr(-1)) { DeleteObject(next); return false; }
                if (bitmap==IntPtr.Zero) original=previous; else DeleteObject(previous);
                bitmap=next; capacityWidth=width; capacityHeight=height;
                return true;
            } finally { ReleaseDC(IntPtr.Zero,desktop); }
        }
        public bool Present(bool force) {
            var bounds = owner.RectangleToScreen(owner.ClientRectangle);
            if (!force && bounds.Size==presented.Size) {
                if (bounds.Location!=presented.Location &&
                    !SetWindowPos(Handle,IntPtr.Zero,bounds.X,bounds.Y,0,0,0x0015)) return false;
                presented=bounds;
                return true;
            }
            if (bounds.Width<=0 || bounds.Height<=0 || !EnsureBuffer(bounds.Size)) return false;
            SendMessage(owner.Handle,Print,memory,(IntPtr)PrintFlags);
            Point position=bounds.Location, origin=Point.Empty;
            Size size=bounds.Size;
            if (!UpdateLayeredWindow(Handle,IntPtr.Zero,ref position,ref size,memory,ref origin,0,IntPtr.Zero,Opaque)) return false;
            if (presented.IsEmpty) ShowWindow(Handle,4); // SW_SHOWNOACTIVATE
            presented=bounds;
            return true;
        }
        public void Dispose() {
            if (Handle!=IntPtr.Zero) DestroyHandle();
            if (memory!=IntPtr.Zero) {
                if (original!=IntPtr.Zero) SelectObject(memory,original);
                if (bitmap!=IntPtr.Zero) DeleteObject(bitmap);
                DeleteDC(memory);
                memory=original=bitmap=IntPtr.Zero;
            }
        }
    }
}
