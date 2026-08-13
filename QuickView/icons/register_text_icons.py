#!/usr/bin/env python
# -*- coding: utf-8 -*-
# 把生成好的文字图标注册到系统：HKCU\Software\Classes\.{ext}\DefaultIcon
# 只改"图标显示"，不改打开方式/ProgID，缩略图 provider 链路不受影响。
# 优先级：.ext\DefaultIcon 高于 ProgID\DefaultIcon，故会覆盖 QuickView.Vector/Image 的 exe 图标。
import os
import winreg
from gen_text_icons import COLOR_MAP

ICONS_DIR = os.path.dirname(os.path.abspath(__file__))
BASE = r"Software\Classes"

def main():
    count = 0
    for ext in COLOR_MAP:
        ico = os.path.join(ICONS_DIR, ext + ".ico")
        if not os.path.exists(ico):
            print("skip (no ico):", ext)
            continue
        # 正确路径：Software\Classes\.{ext}（注意 .ext 前面的反斜杠）
        sub = BASE + "\\." + ext.lower()
        # 清理旧版 bug 写出的歪键 Software\Classes.{ext}
        bogus = BASE + "." + ext.lower()
        try:
            winreg.DeleteKey(winreg.HKEY_CURRENT_USER, bogus)
            print("cleaned bogus key:", bogus)
        except FileNotFoundError:
            pass
        except Exception as e:
            print("clean bogus .%s warn: %s" % (ext.lower(), e))
        try:
            key = winreg.CreateKey(winreg.HKEY_CURRENT_USER, sub)
            winreg.SetValueEx(key, "DefaultIcon", 0, winreg.REG_SZ, ico)
            winreg.CloseKey(key)
            count += 1
            print("registered .%s -> %s" % (ext.lower(), ico))
        except Exception as e:
            print("FAILED .%s : %s" % (ext.lower(), e))
    print("total registered:", count)

if __name__ == "__main__":
    main()
