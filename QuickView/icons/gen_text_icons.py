#!/usr/bin/env python
# -*- coding: utf-8 -*-
# 生成"文字图标"：和缩略图右上角胶囊同款配色，扩展名文字烤在彩色圆角胶囊上，
# 背景透明。每个扩展名输出一个 .ico（多尺寸），并生成一张预览拼图 _preview_text_icons.png。
# 配色与 QuickView/SupportedExtensions.h 的分段一致（标准/现代/专业遗留/相机RAW/压缩）。
import os
from PIL import Image, ImageDraw, ImageFont

OUT = os.path.dirname(os.path.abspath(__file__))

# 与 QuickView/ThumbnailProvider/ThumbnailProvider.cpp 的 BadgeColorForGdi 同款色系，
# 并按 SupportedExtensions.h 的分段归类（共 74 个，覆盖 SUPPORTED_EXTENSIONS）。
COLOR_MAP = {
    # 绿 — 标准/Web/现代/专业遗留 栅格
    "JPG":(16,185,129),"JPEG":(16,185,129),"JPE":(16,185,129),"JFIF":(16,185,129),
    "PNG":(16,185,129),"BMP":(16,185,129),"DIB":(16,185,129),"GIF":(16,185,129),
    "TIF":(16,185,129),"TIFF":(16,185,129),"ICO":(16,185,129),
    "WEBP":(16,185,129),"AVIF":(16,185,129),"AVIFS":(16,185,129),"HEIC":(16,185,129),
    "HEIF":(16,185,129),"JXL":(16,185,129),"APNG":(16,185,129),
    "PIC":(16,185,129),"VDA":(16,185,129),"VST":(16,185,129),"ICB":(16,185,129),
    "TGA":(16,185,129),"PCX":(16,185,129),"QOI":(16,185,129),"WBMP":(16,185,129),
    "PAM":(16,185,129),"PBM":(16,185,129),"PGM":(16,185,129),"PPM":(16,185,129),
    "PNM":(16,185,129),"WDP":(16,185,129),"HDP":(16,185,129),"JXR":(16,185,129),"HIF":(16,185,129),
    # 紫 — 相机 RAW
    "ARW":(139,92,246),"CR2":(139,92,246),"CR3":(139,92,246),"CRW":(139,92,246),
    "DNG":(139,92,246),"NEF":(139,92,246),"ORF":(139,92,246),"RAF":(139,92,246),
    "RW2":(139,92,246),"SRW":(139,92,246),"X3F":(139,92,246),"MRW":(139,92,246),
    "MOS":(139,92,246),"KDC":(139,92,246),"DCR":(139,92,246),"SR2":(139,92,246),
    "PEF":(139,92,246),"ERF":(139,92,246),"3FR":(139,92,246),"MEF":(139,92,246),
    "NRW":(139,92,246),"RAW":(139,92,246),
    # 蓝 — 矢量
    "CDR":(59,130,246),"CMX":(59,130,246),"AI":(59,130,246),"SVG":(59,130,246),"SVGZ":(59,130,246),
    # 红 — 文档
    "PDF":(239,68,68),"PSD":(239,68,68),"PSB":(239,68,68),
    # 青 — CAD
    "PLT":(6,182,212),"DXF":(6,182,212),"DWG":(6,182,212),
    # 橙 — 压缩/漫画包
    "ZIP":(245,158,11),"RAR":(245,158,11),"CBZ":(245,158,11),"CBR":(245,158,11),
    # 粉 — HDR
    "EXR":(244,63,94),"HDR":(244,63,94),
}

FONT_PATHS = [
    "C:/Windows/Fonts/arialbd.ttf",   # Arial Bold
    "C:/Windows/Fonts/segoeuib.ttf",  # Segoe UI Bold
    "C:/Windows/Fonts/seguiemj.ttf",
]

def load_font(size):
    for fp in FONT_PATHS:
        if os.path.exists(fp):
            try:
                return ImageFont.truetype(fp, size)
            except Exception:
                pass
    return ImageFont.load_default()

SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]

def make_icon(ext, rgb, size):
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    pad = max(2, int(size * 0.14))
    inner_w = size - 2 * pad
    inner_h = size - 2 * pad
    fs = max(7, int(inner_h * 0.62))
    font = load_font(fs)
    bbox = d.textbbox((0, 0), ext, font=font)
    tw = bbox[2] - bbox[0]
    if tw > inner_w * 0.94:
        fs = max(7, int(fs * (inner_w * 0.94) / tw))
        font = load_font(fs)
    radius = inner_h / 2.0
    d.rounded_rectangle([pad, pad, size - pad, size - pad], radius=radius, fill=rgb + (255,))
    tb = d.textbbox((0, 0), ext, font=font)
    tx = (size - (tb[2] - tb[0])) / 2 - tb[0]
    ty = (size - (tb[3] - tb[1])) / 2 - tb[1]
    d.text((tx, ty), ext, font=font, fill=(255, 255, 255, 255))
    return img

def main():
    generated = []
    for ext, rgb in COLOR_MAP.items():
        imgs = [make_icon(ext, rgb, s) for s in SIZES]
        out_path = os.path.join(OUT, ext + ".ico")
        imgs[-1].save(out_path, sizes=[(s, s) for s in SIZES])
        generated.append((ext, rgb, out_path))
        print("wrote", out_path)
    # 预览拼图
    cols = 8
    cell_w, cell_h = 120, 150
    rows = (len(generated) + cols - 1) // cols
    pw, ph = cols * cell_w, rows * cell_h
    preview = Image.new("RGBA", (pw, ph), (240, 242, 245, 255))
    c = 14
    for yy in range(0, ph, c):
        for xx in range(0, pw, c):
            if ((xx // c) + (yy // c)) % 2 == 0:
                preview.paste((228, 231, 236, 255), (xx, yy, xx + c, yy + c))
    pd = ImageDraw.Draw(preview)
    label_font = load_font(18)
    for i, (ext, rgb, _) in enumerate(generated):
        r, col = divmod(i, cols)
        cx = col * cell_w + cell_w // 2
        cy = r * cell_h + 56
        icon = make_icon(ext, rgb, 72)
        preview.alpha_composite(icon, (cx - 36, cy - 36))
        tb = pd.textbbox((0, 0), ext, font=label_font)
        tw = tb[2] - tb[0]
        pd.text((cx - tw / 2 - tb[0], r * cell_h + 108), ext, font=label_font, fill=(40, 44, 52, 255))
    prev_path = os.path.join(OUT, "_preview_text_icons.png")
    preview.convert("RGB").save(prev_path)
    print("wrote preview", prev_path, "count =", len(generated))

if __name__ == "__main__":
    main()
