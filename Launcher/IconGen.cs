// IconGen - renders the ExoWorld Launcher icon (vector ExoWorld mark) into a multi-size .ico file.
// Compiled and run by Launcher/make_icon.ps1; no external dependencies besides System.Drawing.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

internal static class IconGen
{
    private static GraphicsPath RR(RectangleF r, float rad)
    {
        GraphicsPath gp = new GraphicsPath();
        float d = rad * 2f;
        if (d > r.Width) d = r.Width;
        if (d > r.Height) d = r.Height;
        gp.AddArc(r.X, r.Y, d, d, 180, 90);
        gp.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        gp.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        gp.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        gp.CloseFigure();
        return gp;
    }

    private static Bitmap Render(int size)
    {
        Bitmap bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (Graphics g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.Clear(Color.Transparent);
            float s = size;

            // dark rounded tile with subtle glow
            float inset = s * 0.03f, rad = s * 0.21f;
            RectangleF tile = new RectangleF(inset, inset, s - 2f * inset, s - 2f * inset);
            using (GraphicsPath gp = RR(tile, rad))
            {
                using (LinearGradientBrush bg = new LinearGradientBrush(new RectangleF(0, 0, s, s), Color.FromArgb(40, 51, 66), Color.FromArgb(13, 18, 26), 90f))
                    g.FillPath(bg, gp);
                using (GraphicsPath glow = new GraphicsPath())
                {
                    glow.AddEllipse(-s * 0.3f, -s * 0.45f, s * 1.2f, s * 0.95f);
                    using (PathGradientBrush pg = new PathGradientBrush(glow))
                    {
                        pg.CenterColor = Color.FromArgb(95, 255, 122, 26);
                        pg.SurroundColors = new Color[] { Color.FromArgb(0, 255, 122, 26) };
                        g.SetClip(gp, CombineMode.Intersect);
                        g.FillPath(pg, glow);
                        g.ResetClip();
                    }
                }
                using (Pen p = new Pen(Color.FromArgb(84, 104, 130), Math.Max(1f, s * 0.03f))) g.DrawPath(p, gp);
            }

            float cx = s * 0.5f, cy = s * 0.52f, pr = s * 0.235f;

            // ring (behind)
            GraphicsState st = g.Save();
            g.TranslateTransform(cx, cy);
            g.RotateTransform(-22f);
            float rx = s * 0.42f, ry = s * 0.135f;
            using (Pen ring = new Pen(Color.FromArgb(180, 255, 150, 70), Math.Max(1.2f, s * 0.05f)))
                g.DrawEllipse(ring, -rx, -ry, rx * 2f, ry * 2f);
            g.Restore(st);

            // planet
            using (GraphicsPath pc = new GraphicsPath())
            {
                pc.AddEllipse(cx - pr, cy - pr, pr * 2f, pr * 2f);
                using (LinearGradientBrush pg = new LinearGradientBrush(new RectangleF(cx - pr, cy - pr, pr * 2f, pr * 2f), Color.FromArgb(255, 182, 96), Color.FromArgb(196, 70, 10), 52f))
                    g.FillPath(pg, pc);
                GraphicsState sc = g.Save();
                g.SetClip(pc, CombineMode.Intersect);
                using (SolidBrush b1 = new SolidBrush(Color.FromArgb(46, 255, 232, 204))) g.FillEllipse(b1, cx - pr * 1.4f, cy - pr * 0.72f, pr * 2.8f, pr * 0.36f);
                using (SolidBrush b2 = new SolidBrush(Color.FromArgb(40, 90, 30, 8))) g.FillEllipse(b2, cx - pr * 1.1f, cy + pr * 0.02f, pr * 2.6f, pr * 0.42f);
                using (LinearGradientBrush sh = new LinearGradientBrush(new RectangleF(cx - pr, cy - pr, pr * 2f, pr * 2f), Color.FromArgb(0, 8, 4, 2), Color.FromArgb(175, 8, 4, 2), 42f))
                    g.FillRectangle(sh, cx - pr, cy - pr, pr * 2f, pr * 2f);
                g.Restore(sc);
            }

            // ring (front arc)
            st = g.Save();
            g.TranslateTransform(cx, cy);
            g.RotateTransform(-22f);
            using (Pen ring = new Pen(Color.FromArgb(240, 255, 176, 104), Math.Max(1.2f, s * 0.05f)))
                g.DrawArc(ring, -rx, -ry, rx * 2f, ry * 2f, 10f, 160f);
            g.Restore(st);

            // moon
            if (size >= 24)
            {
                using (SolidBrush moon = new SolidBrush(Color.FromArgb(240, 255, 230, 198)))
                    g.FillEllipse(moon, cx + s * 0.255f, cy - s * 0.365f, s * 0.07f, s * 0.07f);
            }
        }
        return bmp;
    }

    private static byte[] MakeDib(Bitmap bmp)
    {
        int w = bmp.Width, h = bmp.Height;
        BitmapData bd = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        byte[] px = new byte[w * h * 4];
        try
        {
            for (int y = 0; y < h; y++)
            {
                System.Runtime.InteropServices.Marshal.Copy(IntPtr.Add(bd.Scan0, (h - 1 - y) * bd.Stride), px, y * w * 4, w * 4);
            }
        }
        finally { bmp.UnlockBits(bd); }
        int maskRow = ((w + 31) / 32) * 4;
        int maskSize = maskRow * h;
        using (MemoryStream ms = new MemoryStream())
        using (BinaryWriter bw = new BinaryWriter(ms))
        {
            bw.Write((int)40);              // biSize
            bw.Write((int)w);               // biWidth
            bw.Write((int)(h * 2));         // biHeight (XOR + AND)
            bw.Write((short)1);             // biPlanes
            bw.Write((short)32);            // biBitCount
            bw.Write((int)0);               // biCompression = BI_RGB
            bw.Write((int)(px.Length + maskSize));
            bw.Write((int)0); bw.Write((int)0); bw.Write((int)0); bw.Write((int)0);
            bw.Write(px);
            bw.Write(new byte[maskSize]);
            bw.Flush();
            return ms.ToArray();
        }
    }

    private static byte[] MakePng(Bitmap bmp)
    {
        using (MemoryStream ms = new MemoryStream())
        {
            bmp.Save(ms, ImageFormat.Png);
            return ms.ToArray();
        }
    }

    public static int Main(string[] args)
    {
        if (args.Length < 1) { Console.WriteLine("usage: IconGen <out.ico>"); return 1; }
        int[] sizes = new int[] { 16, 20, 24, 32, 40, 48, 64, 128, 256 };
        List<byte[]> images = new List<byte[]>();
        foreach (int sz in sizes)
        {
            using (Bitmap bmp = Render(sz))
            {
                images.Add(sz >= 256 ? MakePng(bmp) : MakeDib(bmp));
            }
        }
        using (FileStream fs = new FileStream(args[0], FileMode.Create, FileAccess.Write))
        using (BinaryWriter bw = new BinaryWriter(fs))
        {
            bw.Write((short)0); bw.Write((short)1); bw.Write((short)sizes.Length);
            int offset = 6 + 16 * sizes.Length;
            for (int i = 0; i < sizes.Length; i++)
            {
                bw.Write((byte)(sizes[i] >= 256 ? 0 : sizes[i]));
                bw.Write((byte)(sizes[i] >= 256 ? 0 : sizes[i]));
                bw.Write((byte)0); bw.Write((byte)0);
                bw.Write((short)1); bw.Write((short)32);
                bw.Write((int)images[i].Length);
                bw.Write((int)offset);
                offset += images[i].Length;
            }
            for (int i = 0; i < sizes.Length; i++) bw.Write(images[i]);
        }
        Console.WriteLine("ICON_OK " + args[0] + " sizes=" + sizes.Length);
        return 0;
    }
}
