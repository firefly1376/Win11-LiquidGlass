param(
    [switch]$GenerateIcon,
    [string]$EmbedExe = ""
)

$ErrorActionPreference = 'Stop'

$BaseDir = Split-Path -Parent $PSScriptRoot
$AssetsDir = Join-Path $BaseDir 'assets'
$IcoPath = Join-Path $AssetsDir 'liquid_glass.ico'
$Png256Path = Join-Path $AssetsDir 'liquid_glass_256.png'
$Png24Path = Join-Path $AssetsDir 'liquid_glass_24.png'

$csSource = @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;

public static class LiquidGlassIconTool
{
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr BeginUpdateResourceW(string pFileName, bool bDeleteExistingResources);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool UpdateResourceW(IntPtr hUpdate, IntPtr lpType, IntPtr lpName, ushort wLanguage, byte[] lpData, uint cbData);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool EndUpdateResourceW(IntPtr hUpdate, bool fDiscard);

    private static double Clamp(double v, double lo, double hi) {
        if (v < lo) return lo;
        if (v > hi) return hi;
        return v;
    }

    private static double Clamp01(double v) {
        return Clamp(v, 0.0, 1.0);
    }

    private static double Lerp(double a, double b, double t) {
        return a + (b - a) * t;
    }

    private static double SmoothStep(double e0, double e1, double x) {
        double t = Clamp01((x - e0) / (e1 - e0));
        return t * t * (3.0 - 2.0 * t);
    }

    private static double SdRoundedBox(double px, double py, double bx, double by, double r) {
        double qx = Math.Abs(px) - bx + r;
        double qy = Math.Abs(py) - by + r;
        double ox = Math.Max(qx, 0.0);
        double oy = Math.Max(qy, 0.0);
        return Math.Min(Math.Max(qx, qy), 0.0) + Math.Sqrt(ox * ox + oy * oy) - r;
    }

    private static void SdRoundedBoxNormal(double px, double py, double bx, double by, double r, out double nx, out double ny) {
        double sx = px >= 0.0 ? 1.0 : -1.0;
        double sy = py >= 0.0 ? 1.0 : -1.0;
        double qx = Math.Abs(px) - bx + r;
        double qy = Math.Abs(py) - by + r;
        double mx = Math.Max(qx, 0.0);
        double my = Math.Max(qy, 0.0);
        double ml = Math.Sqrt(mx * mx + my * my);
        if (ml > 1e-6) {
            nx = sx * (mx / ml);
            ny = sy * (my / ml);
        } else if (qx > qy) {
            nx = sx;
            ny = 0.0;
        } else {
            nx = 0.0;
            ny = sy;
        }
    }

    private static void ShadePixel(double u, double v, int size, out double outR, out double outG, out double outB, out double outA) {
        // Coordinates normalized to [-1, 1]
        double px = u * 2.0 - 1.0;
        double py = v * 2.0 - 1.0;

        bool small = size <= 24;
        double half = small ? 0.90 : 0.88;
        double rad = small ? 0.48 : 0.46;

        double d = SdRoundedBox(px, py, half, half, rad);
        double pxUnit = 2.0 / size;

        // Soft outer contact shadow only for larger icons
        double shadowA = 0.0;
        if (size >= 32) {
            double ds = SdRoundedBox(px, py - 0.04, half, half, rad);
            if (ds > -0.02) {
                double ts = Math.Max(ds, 0.0) / 0.14;
                shadowA = 0.30 * Math.Exp(-ts * ts * 2.6);
            }
        }

        // Smooth AA mask for outer squircle
        double edgeW = pxUnit * (small ? 0.72 : 0.65);
        double mask = SmoothStep(edgeW, -edgeW, d);
        if (mask <= 0.0005 && shadowA <= 0.0005) {
            outR = 0.0; outG = 0.0; outB = 0.0; outA = 0.0;
            return;
        }

        double nx, ny;
        SdRoundedBoxNormal(px, py, half, half, rad, out nx, out ny);

        // Deep obsidian-sapphire liquid glass base
        double gradDiag = Clamp01((px * 0.55 + py * 0.72 + 1.0) * 0.5);
        double r = Lerp(0.055, 0.028, gradDiag);
        double g = Lerp(0.095, 0.042, gradDiag);
        double b = Lerp(0.185, 0.105, gradDiag);

        // Curved diagonal cyan (#38BDF8) -> violet-indigo (#818CF8) refractive caustic ribbon
        double curve = px * 0.72 + py * 0.68 - 0.18 * Math.Sin(px * 2.2 - py * 1.1);
        double ribbon = Math.Exp(-(curve * curve) / 0.22);
        double colorMix = Clamp01((px - py) * 0.55 + 0.5);
        double cr = Lerp(0.220, 0.506, colorMix); // #38BDF8 -> #818CF8
        double cg = Lerp(0.741, 0.549, colorMix);
        double cb = Lerp(0.973, 0.973, colorMix);
        double ribStrength = small ? 0.68 : 0.58;
        r = Lerp(r, cr, ribbon * ribStrength);
        g = Lerp(g, cg, ribbon * ribStrength);
        b = Lerp(b, cb, ribbon * ribStrength);

        // Secondary bottom-right cyan-teal refractive bounce
        double brGlow = Math.Exp(-((px - 0.42) * (px - 0.42) + (py - 0.45) * (py - 0.45)) / 0.34);
        r += 0.06 * brGlow;
        g += 0.40 * brGlow;
        b += 0.58 * brGlow;

        // Top-left ice-blue lens dome lift
        double tlGlow = Math.Exp(-((px + 0.38) * (px + 0.38) + (py + 0.40) * (py + 0.40)) / 0.42);
        r += 0.16 * tlGlow;
        g += 0.28 * tlGlow;
        b += 0.38 * tlGlow;

        // Center translucent floating liquid-glass pill / droplet (unmistakable at 24x24)
        double pHalfX = small ? 0.48 : 0.44;
        double pHalfY = small ? 0.29 : 0.26;
        double pRad = pHalfY;
        double dp = SdRoundedBox(px, py + 0.02, pHalfX, pHalfY, pRad);
        double pMask = SmoothStep(edgeW * 1.1, -edgeW * 1.1, dp);
        if (pMask > 0.001) {
            double pnx, pny;
            SdRoundedBoxNormal(px, py + 0.02, pHalfX, pHalfY, pRad, out pnx, out pny);

            // Bright glassy translucent core
            double coreT = Clamp01((-dp) / pHalfY);
            double coreR = Lerp(0.70, 0.26, coreT * 0.55) + 0.18 * (1.0 - gradDiag);
            double coreG = Lerp(0.90, 0.62, coreT * 0.48) + 0.15 * (1.0 - gradDiag);
            double coreB = 1.0;

            // Ice-white top-left inner droplet highlight
            double dropHl = Math.Exp(-((px + 0.18) * (px + 0.18) + (py + 0.12) * (py + 0.12)) / 0.11);
            coreR += 0.40 * dropHl;
            coreG += 0.42 * dropHl;
            coreB += 0.44 * dropHl;

            double pAlpha = small ? 0.56 : 0.44;
            r = Lerp(r, Clamp01(coreR), pMask * pAlpha);
            g = Lerp(g, Clamp01(coreG), pMask * pAlpha);
            b = Lerp(b, Clamp01(coreB), pMask * pAlpha);

            // Sharp crisp inner pill specular rim
            double l1x = -0.55, l1y = -0.835;
            double l2x = 0.55, l2y = 0.835;
            double ndl1p = Clamp01(pnx * l1x + pny * l1y);
            double ndl2p = Clamp01(pnx * l2x + pny * l2y);
            double pRimW = Math.Max(pxUnit * 0.95, 0.045);
            double pRim = Math.Exp(-Math.Abs(dp + pxUnit * 0.35) / pRimW);
            double pSpec = pRim * (0.28 + 0.72 * Math.Pow(ndl1p, 2.2) + 0.45 * Math.Pow(ndl2p, 2.8));
            r += 0.95 * pSpec;
            g += 0.98 * pSpec;
            b += 1.00 * pSpec;
        }

        // Crisp outer Fresnel diagonal white specular rim matching HLSL shader (-0.55, -0.835)
        double rimW = small ? Math.Max(pxUnit * 1.15, 0.080) : Math.Max(pxUnit * 0.95, 0.036);
        double rimOuter = Math.Exp(-Math.Abs(d + pxUnit * 0.45) / rimW);
        double innerCaustic = Math.Exp(-Math.Max(-d, 0.0) / Math.Max(pxUnit * 3.5, 0.09)) * SmoothStep(0.0, 0.24, -d);

        double l1 = Clamp01(nx * -0.55 + ny * -0.835);
        double l2 = Clamp01(nx * 0.55 + ny * 0.835);
        double spec = rimOuter * (0.22 + 0.95 * Math.Pow(l1, 2.8) + 0.55 * Math.Pow(l2, 3.2));
        spec += innerCaustic * (0.06 + 0.20 * Math.Pow(l1, 2.2));
        double specScale = small ? 1.08 : 0.96;

        r += 0.98 * spec * specScale;
        g += 0.99 * spec * specScale;
        b += 1.00 * spec * specScale;

        // Subtle dark outer hairline definition for light backgrounds
        double hair = Math.Exp(-Math.Abs(d + pxUnit * 0.1) / Math.Max(pxUnit * 0.55, 0.015)) * 0.25 * (1.0 - Clamp01(spec));
        r = Lerp(r, 0.02, hair);
        g = Lerp(g, 0.03, hair);
        b = Lerp(b, 0.06, hair);

        // Slight body alpha (crystal translucent feel at large sizes, opaque-crisp at tiny tray sizes)
        double glassAlpha = small ? 0.98 : 0.94;
        double bodyA = mask * glassAlpha;
        double combinedA = bodyA + shadowA * (1.0 - bodyA);
        if (combinedA <= 0.0005) {
            outR = 0.0; outG = 0.0; outB = 0.0; outA = 0.0;
            return;
        }

        // Premultiplied -> straight alpha blend over shadow (0,0,0)
        double pmR = Clamp01(r) * bodyA;
        double pmG = Clamp01(g) * bodyA;
        double pmB = Clamp01(b) * bodyA;
        outR = Clamp01(pmR / combinedA);
        outG = Clamp01(pmG / combinedA);
        outB = Clamp01(pmB / combinedA);
        outA = Clamp01(combinedA);
    }

    private static byte[] RenderBgra(int size) {
        byte[] bgra = new byte[size * size * 4];
        const int SS = 4;
        double inv = 1.0 / (SS * SS);
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                double sumPmR = 0.0, sumPmG = 0.0, sumPmB = 0.0, sumA = 0.0;
                for (int sy = 0; sy < SS; sy++) {
                    double v = (y + (sy + 0.5) / SS) / size;
                    for (int sx = 0; sx < SS; sx++) {
                        double u = (x + (sx + 0.5) / SS) / size;
                        double r, g, b, a;
                        ShadePixel(u, v, size, out r, out g, out b, out a);
                        sumPmR += r * a;
                        sumPmG += g * a;
                        sumPmB += b * a;
                        sumA += a;
                    }
                }
                double avgA = sumA * inv;
                byte ba = (byte)Math.Round(Clamp01(avgA) * 255.0);
                byte br = 0, bg = 0, bb = 0;
                if (avgA > 1e-5) {
                    br = (byte)Math.Round(Clamp01((sumPmR * inv) / avgA) * 255.0);
                    bg = (byte)Math.Round(Clamp01((sumPmG * inv) / avgA) * 255.0);
                    bb = (byte)Math.Round(Clamp01((sumPmB * inv) / avgA) * 255.0);
                }
                int idx = (y * size + x) * 4;
                bgra[idx + 0] = bb;
                bgra[idx + 1] = bg;
                bgra[idx + 2] = br;
                bgra[idx + 3] = ba;
            }
        }
        return bgra;
    }

    private static Bitmap BgraToBitmap(byte[] bgra, int size) {
        Bitmap bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        BitmapData bd = bmp.LockBits(new Rectangle(0, 0, size, size), ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
        try {
            int rowBytes = size * 4;
            for (int y = 0; y < size; y++) {
                Marshal.Copy(bgra, y * rowBytes, new IntPtr(bd.Scan0.ToInt64() + y * bd.Stride), rowBytes);
            }
        } finally {
            bmp.UnlockBits(bd);
        }
        return bmp;
    }

    private static byte[] EncodeDibFrame(byte[] bgraTopDown, int size) {
        int andRowStride = ((size + 31) / 32) * 4;
        int andSize = andRowStride * size;
        int xorSize = size * size * 4;
        using (var ms = new MemoryStream())
        using (var bw = new BinaryWriter(ms)) {
            bw.Write((uint)40);              // biSize
            bw.Write((int)size);             // biWidth
            bw.Write((int)(size * 2));       // biHeight (XOR + AND)
            bw.Write((ushort)1);             // biPlanes
            bw.Write((ushort)32);            // biBitCount
            bw.Write((uint)0);               // biCompression (BI_RGB)
            bw.Write((uint)(xorSize + andSize)); // biSizeImage
            bw.Write((int)0);                // biXPelsPerMeter
            bw.Write((int)0);                // biYPelsPerMeter
            bw.Write((uint)0);               // biClrUsed
            bw.Write((uint)0);               // biClrImportant

            // Bottom-up BGRA pixels
            int rowBytes = size * 4;
            for (int y = size - 1; y >= 0; y--) {
                bw.Write(bgraTopDown, y * rowBytes, rowBytes);
            }
            // Zeroed 1-bpp AND mask (alpha channel controls transparency on 32-bit DIB icons)
            byte[] andMask = new byte[andSize];
            bw.Write(andMask);
            bw.Flush();
            return ms.ToArray();
        }
    }

    private static byte[] EncodePngFrame(byte[] bgraTopDown, int size) {
        using (var bmp = BgraToBitmap(bgraTopDown, size))
        using (var ms = new MemoryStream()) {
            bmp.Save(ms, ImageFormat.Png);
            return ms.ToArray();
        }
    }

    public static void Generate(string icoPath, string png256Path, string png24Path) {
        string dir = Path.GetDirectoryName(icoPath);
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);

        int[] sizes = new int[] { 16, 24, 32, 48, 64, 128, 256 };
        var frames = new List<byte[]>();

        foreach (int sz in sizes) {
            byte[] bgra = RenderBgra(sz);
            if (sz == 256 && !string.IsNullOrEmpty(png256Path)) {
                using (var bmp = BgraToBitmap(bgra, sz)) bmp.Save(png256Path, ImageFormat.Png);
            }
            if (sz == 24 && !string.IsNullOrEmpty(png24Path)) {
                using (var bmp = BgraToBitmap(bgra, sz)) bmp.Save(png24Path, ImageFormat.Png);
            }
            if (sz <= 48) {
                frames.Add(EncodeDibFrame(bgra, sz));
            } else {
                frames.Add(EncodePngFrame(bgra, sz));
            }
        }

        using (var fs = new FileStream(icoPath, FileMode.Create, FileAccess.Write))
        using (var bw = new BinaryWriter(fs)) {
            bw.Write((ushort)0);             // idReserved
            bw.Write((ushort)1);             // idType (1 = icon)
            bw.Write((ushort)sizes.Length);  // idCount

            uint offset = (uint)(6 + 16 * sizes.Length);
            for (int i = 0; i < sizes.Length; i++) {
                int sz = sizes[i];
                byte dim = sz >= 256 ? (byte)0 : (byte)sz;
                bw.Write(dim);                   // bWidth
                bw.Write(dim);                   // bHeight
                bw.Write((byte)0);               // bColorCount
                bw.Write((byte)0);               // bReserved
                bw.Write((ushort)1);             // wPlanes
                bw.Write((ushort)32);            // wBitCount
                bw.Write((uint)frames[i].Length);// dwBytesInRes
                bw.Write(offset);                // dwImageOffset
                offset += (uint)frames[i].Length;
            }
            for (int i = 0; i < frames.Count; i++) {
                bw.Write(frames[i]);
            }
        }
    }

    public static void Embed(string exePath, string icoPath, ushort groupId) {
        if (!File.Exists(exePath)) throw new FileNotFoundException("Target EXE not found", exePath);
        if (!File.Exists(icoPath)) throw new FileNotFoundException("ICO not found", icoPath);

        byte[] icoBytes = File.ReadAllBytes(icoPath);
        using (var ms = new MemoryStream(icoBytes))
        using (var br = new BinaryReader(ms)) {
            ushort reserved = br.ReadUInt16();
            ushort type = br.ReadUInt16();
            ushort count = br.ReadUInt16();
            if (reserved != 0 || type != 1 || count == 0) {
                throw new InvalidDataException("Invalid ICO header");
            }

            var w = new byte[count];
            var h = new byte[count];
            var colorCount = new byte[count];
            var entryRes = new byte[count];
            var planes = new ushort[count];
            var bitCount = new ushort[count];
            var bytesInRes = new uint[count];
            var imgOffset = new uint[count];

            for (int i = 0; i < count; i++) {
                w[i] = br.ReadByte();
                h[i] = br.ReadByte();
                colorCount[i] = br.ReadByte();
                entryRes[i] = br.ReadByte();
                planes[i] = br.ReadUInt16();
                bitCount[i] = br.ReadUInt16();
                bytesInRes[i] = br.ReadUInt32();
                imgOffset[i] = br.ReadUInt32();
            }

            // Build PE RT_GROUP_ICON payload (GRPICONDIR + 14-byte GRPICONDIRENTRY[])
            byte[] groupBytes;
            using (var gms = new MemoryStream())
            using (var gbw = new BinaryWriter(gms)) {
                gbw.Write((ushort)0);
                gbw.Write((ushort)1);
                gbw.Write((ushort)count);
                for (int i = 0; i < count; i++) {
                    gbw.Write(w[i]);
                    gbw.Write(h[i]);
                    gbw.Write(colorCount[i]);
                    gbw.Write(entryRes[i]);
                    gbw.Write(planes[i]);
                    gbw.Write(bitCount[i]);
                    gbw.Write(bytesInRes[i]);
                    gbw.Write((ushort)(i + 1)); // nID matches RT_ICON resource ID
                }
                gbw.Flush();
                groupBytes = gms.ToArray();
            }

            IntPtr hUpdate = BeginUpdateResourceW(exePath, false);
            if (hUpdate == IntPtr.Zero) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "BeginUpdateResourceW failed");
            }
            bool discard = true;
            try {
                const ushort LANG_EN_US = 0x0409;
                for (int i = 0; i < count; i++) {
                    byte[] img = new byte[bytesInRes[i]];
                    Array.Copy(icoBytes, (int)imgOffset[i], img, 0, (int)bytesInRes[i]);
                    if (!UpdateResourceW(hUpdate, new IntPtr(3), new IntPtr(i + 1), LANG_EN_US, img, (uint)img.Length)) {
                        throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResourceW(RT_ICON) failed");
                    }
                }
                if (!UpdateResourceW(hUpdate, new IntPtr(14), new IntPtr(groupId), LANG_EN_US, groupBytes, (uint)groupBytes.Length)) {
                    throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResourceW(RT_GROUP_ICON) failed");
                }
                discard = false;
            } finally {
                if (!EndUpdateResourceW(hUpdate, discard) && !discard) {
                    throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "EndUpdateResourceW failed");
                }
            }
        }
    }
}
'@

Add-Type -TypeDefinition $csSource -ReferencedAssemblies System.Drawing

if ($GenerateIcon) {
    [LiquidGlassIconTool]::Generate($IcoPath, $Png256Path, $Png24Path)
    Write-Host "GENERATED_ICON: $IcoPath ($((Get-Item $IcoPath).Length) bytes)"
    Write-Host "GENERATED_PNG256: $Png256Path ($((Get-Item $Png256Path).Length) bytes)"
    Write-Host "GENERATED_PNG24: $Png24Path ($((Get-Item $Png24Path).Length) bytes)"
}

if (-not [string]::IsNullOrWhiteSpace($EmbedExe)) {
    [LiquidGlassIconTool]::Embed($EmbedExe, $IcoPath, 101)
    Write-Host "EMBEDDED_ICON_OK: $EmbedExe (RT_GROUP_ICON=101)"
}
