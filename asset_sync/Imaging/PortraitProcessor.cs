using SixLabors.ImageSharp;
using SixLabors.ImageSharp.Formats.Png;
using SixLabors.ImageSharp.PixelFormats;
using SixLabors.ImageSharp.Processing;

namespace UnleashedAssetSync.Imaging;

/// <summary>
/// Deterministic C# port of UN V2/V3 build_assets.py portrait pipeline:
/// - UI portrait: alpha>2 bbox crop, associated-alpha Lanczos resize to 248px centered in 256x256, 2px RGB bleed.
/// - Overlay portrait: gamma 0.90, shadow lift 28, minimum luma 46, 3x3 min-filter inner edge light 20, alpha invariant, 2px RGB bleed.
/// </summary>
public static class PortraitProcessor {
    public const int CanvasSize = 256;
    public const int ContentSize = 248;
    public const float Gamma = 0.90f;
    public const float ShadowLift = 28f;
    public const float MinimumLuma = 46f;
    public const float InnerEdgeLight = 20f;
    public const int BleedPixels = 2;

    private static readonly PngEncoder PngEncoder = new() {
        ColorType = PngColorType.RgbWithAlpha,
        BitDepth = PngBitDepth.Bit8,
        CompressionLevel = PngCompressionLevel.BestCompression,
    };

    public static void SavePngAtomic(Image<Rgba32> image, string destinationPath) {
        var dir = Path.GetDirectoryName(destinationPath);
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
        var tmp = destinationPath + $".tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
        try {
            image.SaveAsPng(tmp, PngEncoder);
            File.Move(tmp, destinationPath, overwrite: true);
        } finally {
            if (File.Exists(tmp)) {
                try { File.Delete(tmp); } catch { }
            }
        }
    }

    public static Image<Rgba32> BuildUiPortrait(Image<Rgba32> source) {
        var bbox = FindAlphaBBox(source, threshold: 2);
        if (bbox.Width <= 0 || bbox.Height <= 0) {
            throw new InvalidOperationException("Empty portrait image (no pixels with alpha > 2)");
        }

        // Crop and resize in premultiplied (associated) alpha space to avoid dark haloing
        using var cropped = source.Clone(ctx => ctx.Crop(bbox));
        int targetW, targetH;
        if (cropped.Width >= cropped.Height) {
            targetW = Math.Min(ContentSize, cropped.Width);
            targetH = Math.Max(1, (int)Math.Round(cropped.Height * (targetW / (double)cropped.Width)));
        } else {
            targetH = Math.Min(ContentSize, cropped.Height);
            targetW = Math.Max(1, (int)Math.Round(cropped.Width * (targetH / (double)cropped.Height)));
        }

        using var premul = new Image<RgbaVector>(cropped.Width, cropped.Height);
        cropped.ProcessPixelRows(premul, (src, dst) => {
            for (int y = 0; y < src.Height; ++y) {
                var sr = src.GetRowSpan(y);
                var dr = dst.GetRowSpan(y);
                for (int x = 0; x < src.Width; ++x) {
                    var p = sr[x];
                    float a = p.A / 255f;
                    dr[x] = new RgbaVector((p.R / 255f) * a, (p.G / 255f) * a, (p.B / 255f) * a, a);
                }
            }
        });

        premul.Mutate(ctx => ctx.Resize(new ResizeOptions {
            Size = new Size(targetW, targetH),
            Sampler = KnownResamplers.Lanczos3,
            Mode = ResizeMode.Stretch,
            PremultiplyAlpha = false,
        }));

        var canvas = new Image<Rgba32>(CanvasSize, CanvasSize);
        int ox = (CanvasSize - targetW) / 2;
        int oy = (CanvasSize - targetH) / 2;

        premul.ProcessPixelRows(canvas, (src, dst) => {
            for (int y = 0; y < src.Height; ++y) {
                var sr = src.GetRowSpan(y);
                var dr = dst.GetRowSpan(oy + y);
                for (int x = 0; x < src.Width; ++x) {
                    var v = sr[x];
                    float a = Math.Clamp(v.A, 0f, 1f);
                    byte ab = (byte)MathF.Round(a * 255f);
                    if (ab == 0) {
                        dr[ox + x] = new Rgba32(0, 0, 0, 0);
                    } else {
                        float invA = 1f / a;
                        byte r = (byte)MathF.Round(Math.Clamp(v.R * invA, 0f, 1f) * 255f);
                        byte g = (byte)MathF.Round(Math.Clamp(v.G * invA, 0f, 1f) * 255f);
                        byte b = (byte)MathF.Round(Math.Clamp(v.B * invA, 0f, 1f) * 255f);
                        dr[ox + x] = new Rgba32(r, g, b, ab);
                    }
                }
            }
        });

        BleedInPlace(canvas, BleedPixels);
        return canvas;
    }

    public static Image<Rgba32> BuildOverlayPortrait(Image<Rgba32> ui) {
        int w = ui.Width;
        int h = ui.Height;
        var alpha = new byte[w * h];
        var minAlpha = new byte[w * h];

        ui.ProcessPixelRows(accessor => {
            for (int y = 0; y < h; ++y) {
                var row = accessor.GetRowSpan(y);
                for (int x = 0; x < w; ++x) {
                    alpha[y * w + x] = row[x].A;
                }
            }
        });

        // 3x3 MinFilter on alpha (clamped edges, matching Pillow ImageFilter.MinFilter(3))
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                byte m = 255;
                for (int dy = -1; dy <= 1; ++dy) {
                    int ny = Math.Clamp(y + dy, 0, h - 1);
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = Math.Clamp(x + dx, 0, w - 1);
                        byte v = alpha[ny * w + nx];
                        if (v < m) m = v;
                    }
                }
                minAlpha[y * w + x] = m;
            }
        }

        var result = new Image<Rgba32>(w, h);
        ui.ProcessPixelRows(result, (src, dst) => {
            for (int y = 0; y < h; ++y) {
                var sr = src.GetRowSpan(y);
                var dr = dst.GetRowSpan(y);
                for (int x = 0; x < w; ++x) {
                    var p = sr[x];
                    if (p.A == 0) {
                        dr[x] = new Rgba32(0, 0, 0, 0);
                        continue;
                    }
                    float r = 255f * MathF.Pow(p.R / 255f, Gamma);
                    float g = 255f * MathF.Pow(p.G / 255f, Gamma);
                    float b = 255f * MathF.Pow(p.B / 255f, Gamma);

                    float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    float t = 1f - luma / 255f;
                    float lift = ShadowLift * t * t;
                    r += lift; g += lift; b += lift;

                    luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    float floorBoost = MathF.Max(0f, MinimumLuma - luma);
                    r += floorBoost; g += floorBoost; b += floorBoost;

                    int idx = y * w + x;
                    float inner = (alpha[idx] - minAlpha[idx]) / 255f;
                    float edgeBoost = inner * InnerEdgeLight;
                    r += edgeBoost; g += edgeBoost; b += edgeBoost;

                    dr[x] = new Rgba32(
                        (byte)MathF.Round(Math.Clamp(r, 0f, 255f)),
                        (byte)MathF.Round(Math.Clamp(g, 0f, 255f)),
                        (byte)MathF.Round(Math.Clamp(b, 0f, 255f)),
                        p.A);
                }
            }
        });

        BleedInPlace(result, BleedPixels);
        return result;
    }

    public static void BleedInPlace(Image<Rgba32> image, int iterations) {
        int w = image.Width;
        int h = image.Height;
        var buf = new Rgba32[w * h];
        image.CopyPixelDataTo(buf);

        var known = new bool[w * h];
        for (int i = 0; i < buf.Length; ++i) known[i] = buf[i].A > 0;

        var nextKnown = new bool[w * h];
        var nextBuf = new Rgba32[w * h];

        for (int iter = 0; iter < iterations; ++iter) {
            Array.Copy(buf, nextBuf, buf.Length);
            Array.Copy(known, nextKnown, known.Length);

            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    int idx = y * w + x;
                    if (known[idx]) continue;

                    int sr = 0, sg = 0, sb = 0, cnt = 0;
                    if (y > 0 && known[(y - 1) * w + x]) { var p = buf[(y - 1) * w + x]; sr += p.R; sg += p.G; sb += p.B; cnt++; }
                    if (y + 1 < h && known[(y + 1) * w + x]) { var p = buf[(y + 1) * w + x]; sr += p.R; sg += p.G; sb += p.B; cnt++; }
                    if (x > 0 && known[y * w + (x - 1)]) { var p = buf[y * w + (x - 1)]; sr += p.R; sg += p.G; sb += p.B; cnt++; }
                    if (x + 1 < w && known[y * w + (x + 1)]) { var p = buf[y * w + (x + 1)]; sr += p.R; sg += p.G; sb += p.B; cnt++; }

                    if (cnt > 0) {
                        nextBuf[idx] = new Rgba32(
                            (byte)MathF.Round(sr / (float)cnt),
                            (byte)MathF.Round(sg / (float)cnt),
                            (byte)MathF.Round(sb / (float)cnt),
                            buf[idx].A);
                        nextKnown[idx] = true;
                    }
                }
            }

            (buf, nextBuf) = (nextBuf, buf);
            (known, nextKnown) = (nextKnown, known);
        }

        image.ProcessPixelRows(accessor => {
            for (int y = 0; y < h; ++y) {
                buf.AsSpan(y * w, w).CopyTo(accessor.GetRowSpan(y));
            }
        });
    }

    private static Rectangle FindAlphaBBox(Image<Rgba32> image, byte threshold) {
        int minX = image.Width, minY = image.Height, maxX = -1, maxY = -1;
        image.ProcessPixelRows(accessor => {
            for (int y = 0; y < accessor.Height; ++y) {
                var row = accessor.GetRowSpan(y);
                for (int x = 0; x < accessor.Width; ++x) {
                    if (row[x].A > threshold) {
                        if (x < minX) minX = x;
                        if (x > maxX) maxX = x;
                        if (y < minY) minY = y;
                        if (y > maxY) maxY = y;
                    }
                }
            }
        });
        if (maxX < minX || maxY < minY) return Rectangle.Empty;
        return new Rectangle(minX, minY, maxX - minX + 1, maxY - minY + 1);
    }
}
