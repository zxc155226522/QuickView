#!/usr/bin/env python
# -*- coding: utf-8 -*-
# 生成"文字图标"：和缩略图右上角胶囊同款配色，扩展名文字烤在彩色圆角胶囊上，
# 背景透明。每个扩展名输出一个 .ico（多尺寸），并生成一张预览拼图 _preview_text_icons.png。
import os
from PIL import Image, ImageDraw, ImageFont

OUT = os.path.dirname(os.path.abspath(__file__))

# 与 ThumbnailProvider.cpp 的 BadgeColorForGdi 完全一致 (R,G,B)
COLOR_MAP = {
    # 绿
    "PNG":(16,185,129),"JPG":(16,185,129),"JPEG":(16,185,129),"BMP":(16,185,129),
    "GIF":(16,185,129),"WEBP":(16,185,129),"HEIC":(16,185,129),"TIF":(16,185,129),"TIFF":(16,185,129),
    # 紫 (raw)
    "CR2":(139,92,246),"CR3":(139,92,246),"ARW":(139,92,246),"NEF":(139,92,246),
    "DNG":(139,92,246),"RAF":(139,92,246),"RW2":(139,92,246),"ORF":(139,92,246),
    # 蓝 (矢量)
    "CDR":(59,130,246),"CMX":(59,130,246),"AI":(59,130,246),"SVG":(59,130,246),
    "SVGZ":(59,130,246),"EPS":(59,130,246),
    # 红 (文档)
    "PDF":(239,68,68),"TXT":(239,68,68),"DOC":(239,68,68),"DOCX":(239,68,68),
    "XLS":(239,68,68),"XLSX":(239,68,68),"PPT":(239,68,68),"PPTX":(239,68,68),
    # 青 (cad)
    "PLT":(6,182,212),"DXF":(6,182,212),"DWG":(6,182,212),
    # 粉 (视频)
    "MP4":(244,63,94),"MOV":(244,63,94),"AVI":(244,63,94),"MKV":(244,63,94),"WEBM":(244,63,94),
    # 绿 (音频)
    "MP3":(34,197,94),"WAV":(34,197,94),"FLAC":(34,197,94),"OGG":(34,197,94),"M4A":(34,197,94),
    # 橙 (压缩)
    "ZIP":(245,158,11),"RAR":(245,158,11),"7Z":(245,158,11),"TAR":(245,158,11),
    # 靛 (代码)
    "CPP":(99,102,241),"H":(99,102,241),"PY":(99,102,241),"JS":(99,102,241),
    "TS":(99,102,241),"JSON":(99,102,241),"XML":(99,102,241),"HTML":(99,102,241),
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
    # 字号：先按高度，超宽再收窄
    fs = max(7, int(inner_h * 0.62))
    font = load_font(fs)
    bbox = d.textbbox((0, 0), ext, font=font)
    tw = bbox[2] - bbox[0]
    if tw > inner_w * 0.94:
        fs = max(7, int(fs * (inner_w * 0.94) / tw))
        font = load_font(fs)
    # 胶囊（两端半圆）
    radius = inner_h / 2.0
    d.rounded_rectangle([pad, pad, size - pad, size - pad], radius=radius, fill=rgb + (255,))
    # 文字居中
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
        # 以最大尺寸(256)为基图，PIL 按 sizes 列表自动缩放生成多档
        imgs[-1].save(out_path, sizes=[(s, s) for s in SIZES])
        generated.append((ext, rgb, out_path))
        print("wrote", out_path)
    # 预览拼图
    cols = 6
    cell_w, cell_h = 120, 140
    rows = (len(generated) + cols - 1) // cols
    pw, ph = cols * cell_w, rows * cell_h
    preview = Image.new("RGBA", (pw, ph), (240, 242, 245, 255))
    # 棋盘格背景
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
        pd.text((cx - tw / 2 - tb[0], r * cell_h + 104), ext, font=label_font, fill=(40, 44, 52, 255))
    prev_path = os.path.join(OUT, "_preview_text_icons.png")
    preview.convert("RGB").save(prev_path)
    print("wrote preview", prev_path, "count =", len(generated))

if __name__ == "__main__":
    main()
