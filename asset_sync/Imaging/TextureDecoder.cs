using System.Runtime.CompilerServices;
using AssetRipper.TextureDecoder.Bc;
using AssetRipper.TextureDecoder.Rgb;
using AssetRipper.TextureDecoder.Rgb.Formats;
using SixLabors.ImageSharp;
using SixLabors.ImageSharp.ColorSpaces.Conversion;
using SixLabors.ImageSharp.PixelFormats;
using TankLib;

namespace UnleashedAssetSync.Imaging;

public static class TextureDecoder {
    public static Image<Rgba32>? DecodeTexture(
        ulong textureGuid,
        Func<ulong, Stream?> openFile,
        bool processIcon = false) {
        using var texStream = openFile(textureGuid);
        if (texStream == null) return null;

        var texture = new teTexture(texStream);
        if (texture.Header.IsCubemap || texture.Header.Is3D) return null;
        if (texture.Header.Width == 0 || texture.Header.Height == 0) return null;

        if (texture.PayloadRequired && texture.Payloads.Length > 1) {
            uint topPayload = (uint)texture.Payloads.Length - 1u;
            using var payloadStream = openFile(texture.GetPayloadGUID(textureGuid, topPayload));
            if (payloadStream != null) {
                texture.LoadPayload(payloadStream, topPayload);
            }
        }

        var surfaces = DecodeAllSurfaces(texture);
        if (surfaces.Count == 0) return null;

        try {
            if (processIcon && surfaces.Count >= 2) {
                var alphaImg = surfaces[0];
                var colorImg = surfaces[1];
                int w = Math.Min(alphaImg.Width, colorImg.Width);
                int h = Math.Min(alphaImg.Height, colorImg.Height);

                alphaImg.ProcessPixelRows(colorImg, (src, dst) => {
                    for (int y = 0; y < h; ++y) {
                        var sRow = src.GetRowSpan(y);
                        var dRow = dst.GetRowSpan(y);
                        for (int x = 0; x < w; ++x) {
                            var p = dRow[x];
                            p.R = (byte)(MathF.Pow(p.R / 255f, 1.1f) * 255f);
                            p.G = (byte)(MathF.Pow(p.G / 255f, 1.1f) * 255f);
                            p.B = (byte)(MathF.Pow(p.B / 255f, 1.1f) * 255f);
                            p.A = (byte)((1f - ColorSpaceConverter.ToHsl(sRow[x]).L) * 255f);
                            dRow[x] = p;
                        }
                    }
                });

                var result = colorImg;
                surfaces[1] = null!;
                return result;
            }

            var first = surfaces[0];
            surfaces[0] = null!;
            return first;
        } finally {
            foreach (var img in surfaces) {
                img?.Dispose();
            }
        }
    }

    private static List<Image<Rgba32>> DecodeAllSurfaces(teTexture texture) {
        var format = (TextureTypes.DXGI_PIXEL_FORMAT)texture.Header.Format;
        var inputData = texture.GetData();
        uint surfaceCount = Math.Max(1u, texture.Header.Surfaces);
        int width = texture.Header.Width;
        int height = texture.Header.Height;
        int bytesPerInputSurface = (int)(inputData.Length / surfaceCount);
        int bytesPerOutputSurface = width * height * Unsafe.SizeOf<Rgba32>();

        var result = new List<Image<Rgba32>>((int)surfaceCount);
        var pixelBuf = new byte[bytesPerOutputSurface];

        for (int s = 0; s < surfaceCount; ++s) {
            var src = inputData.Slice(bytesPerInputSurface * s, bytesPerInputSurface);
            Array.Clear(pixelBuf);

            switch (format) {
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R32G32B32A32_FLOAT:
                    RgbConverter.Convert<ColorRGBA<float>, float, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16G16B16A16_FLOAT:
                    RgbConverter.Convert<ColorRGBA<Half>, Half, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16G16_FLOAT:
                    RgbConverter.Convert<ColorRG<Half>, Half, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16_FLOAT:
                    RgbConverter.Convert<ColorR<Half>, Half, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16G16B16A16_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16G16B16A16_SNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16G16B16A16_UINT:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16G16B16A16_SINT:
                    RgbConverter.Convert<ColorRGBA<ushort>, ushort, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8B8A8_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8B8A8_UINT:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8B8A8_SINT:
                    RgbConverter.Convert<ColorRGBA<byte>, byte, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8_UINT:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8G8_SINT:
                    RgbConverter.Convert<ColorRG<byte>, byte, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8_SNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8_UINT:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8_SINT:
                    RgbConverter.Convert<ColorR<byte>, byte, ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC1_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC1_UNORM_SRGB:
                    Bc1.Decompress<ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC2_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC2_UNORM_SRGB:
                    Bc2.Decompress<ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC3_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC3_UNORM_SRGB:
                    Bc3.Decompress<ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC4_UNORM:
                    Bc4.Decompress<ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC5_UNORM:
                    Bc5.Decompress<ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC6H_UF16:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC6H_SF16:
                    Bc6h.Decompress<ColorRGBA<byte>, byte>(src, width, height,
                        format == TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC6H_SF16, pixelBuf);
                    break;
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC7_UNORM:
                case TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC7_UNORM_SRGB:
                    Bc7.Decompress<ColorRGBA<byte>, byte>(src, width, height, pixelBuf);
                    break;
                default:
                    throw new NotSupportedException($"Unsupported DXGI pixel format: {format} ({texture.Header.Format})");
            }

            // Expand single-channel grayscale formats (R8/BC4) to white+alpha or opaque gray matching DataTool TexDecoder
            if (format is TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R16_FLOAT
                or TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8_UNORM
                or TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_R8_SNORM
                or TextureTypes.DXGI_PIXEL_FORMAT.DXGI_FORMAT_BC4_UNORM) {
                for (int i = 0; i < pixelBuf.Length; i += 4) {
                    byte v = pixelBuf[i];
                    pixelBuf[i + 1] = v;
                    pixelBuf[i + 2] = v;
                    pixelBuf[i + 3] = 255;
                }
            }

            result.Add(Image.LoadPixelData<Rgba32>(pixelBuf, width, height));
        }

        return result;
    }
}
