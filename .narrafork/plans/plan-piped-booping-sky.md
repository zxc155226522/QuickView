# 顶部类型条改版：去圆角（全直角）+ 放大约 25%

## 一、背景与目标

当前工作区有一批**未提交的在飞改动**，已把原来的「右上角胶囊角标」换成「顶部整宽玻璃类型条」，两处同步实现：

- 应用内胶卷/网格视图：[GalleryOverlay.cpp](QuickView/GalleryOverlay.cpp#L1981-L2059) `DrawGlassTypeBar()`
- 资源管理器缩略图 + `--thumbnail` CLI：[ThumbnailProvider.cpp](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L594-L707) `CreateSquareFrameBmp()`

现状参数：条高 `20px`（小格子 `16px`，按 140px 单元格基准）、字号 `9pt`、图标 `11px`、**顶角圆角 `6px`**。

本次要求（已与用户确认）：

1. **不要圆角** —— 类型条改为全直角矩形（含边缘高光描边、顶部镜面线一并跟直角）
2. **改大点** —— 整体放大约 +25%
3. **范围** —— 上述两处都改，保持应用内与 Explorer 视觉一致；右侧缩略图面板（`ImageListThumbnailPanel.cpp`）的旧胶囊**不动**

### 尺寸对照表（140px 单元格基准）

| 参数 | 现状 | 改为 |
|---|---|---|
| 条高（常规 / 小格子） | 20 / 16 px | **25 / 20 px** |
| 字号 | 9 pt | **11 pt** |
| 图标边长 | 11 px | **14 px** |
| 图标左内边距 | 8 px | **10 px** |
| 图标与文字间距 | 7 px | **8 px** |
| 文字右侧留白 | 6 px | **7 px** |
| 顶角圆角 | 6 px | **0（直角）** |

---

## 二、改动清单

### 文件 1：`QuickView/GalleryOverlay.cpp`

| 位置 | 改动 |
|---|---|
| [L752](QuickView/GalleryOverlay.cpp#L752) | `barH`：`(ch < 110.0f * scale ? 16.0f : 20.0f)` → `? 20.0f : 25.0f` |
| [L606](QuickView/GalleryOverlay.cpp#L606) | `m_textFormatBar` 字号 `9.0f * g_uiScale` → `11.0f * g_uiScale` |
| [L1990-L1999](QuickView/GalleryOverlay.cpp#L1990-L1999) | 删除 `r` / `rrBar` / `sqPatch`，改为单一 `D2D1_RECT_F barRect`；`fillLayer` 里两层填充（`FillRoundedRectangle` + `FillRectangle` 补角）合并为一次 `FillRectangle` |
| [L2017-L2024](QuickView/GalleryOverlay.cpp#L2017-L2024) | 边缘高光：`DrawRoundedRectangle(rrEdge, …)` → `DrawRectangle(同 0.5*scale 内缩矩形, …)` |
| [L2025-L2028](QuickView/GalleryOverlay.cpp#L2025-L2028) | 顶部镜面线端点：`cellRect.left + r` / `right - r` → `+ 1.0f * scale` / `- 1.0f * scale` |
| [L2032-L2034](QuickView/GalleryOverlay.cpp#L2032-L2034) | 图标 `ic` 11→14、`ix` 8→10（`iy` 仍按 `(barH-ic)*0.5f` 自动居中） |
| [L2053](QuickView/GalleryOverlay.cpp#L2053) | 文字起点 `ix + ic + 7.0f * scale` → `+ 8.0f * scale` |

要点：

- 图标内部 `1.8px` 小圆角**保留** —— 那是「图片」图形本身（与原型 `rx="1.5"` 一致），不是角标外形。
- 图标内部几何全部以 `m = ic / 12.0f` 换算，`ic` 变大后自动等比放大，无需逐点改。
- `EnsureBarBrushes()` / `GetBarColorBrush()` 的缓存键已含 `barH`，条高一变自动重建，无需手动清缓存。
- 图片区让位逻辑（[L814](QuickView/GalleryOverlay.cpp#L814) `innerH = cellH - barH - …`、[L844](QuickView/GalleryOverlay.cpp#L844) `fitY = cellRect.top + barH + …`）无需改，自动跟随新条高。

### 文件 2：`QuickView/ThumbnailProvider/ThumbnailProvider.cpp`

| 位置 | 改动 |
|---|---|
| [L601-L602](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L601-L602) | `barH`：`16.0f : 20.0f` → `20.0f : 25.0f` |
| [L603-L618](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L603-L618) | 删除 `r` / `d` 与两段 `AddArc` 圆弧路径，改为 `Gdiplus::RectF barRect(0, 0, cx, barH)` |
| [L620-L662](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L620-L662) | 三层填充（底色渐变 / 光泽 / 反光光带）由 `FillPath(&path)` 改为 `FillRectangle(&brush, barRect)`，色标与透明度**一律不变** |
| [L664-L668](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L664-L668) | 边缘高光 `DrawPath` → `DrawRectangle(0, 0, cx, barH)`；顶部镜面线起点 `r` → `1.0f * scale` |
| [L671-L674](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L671-L674) | 图标 `ic` 11→14、`ix` 8→10 |
| [L692-L700](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L692-L700) | 文字起点间距 7→8、右侧留白 6→7；字号 9→11（`idealFont` 与 `MeasureString` 超宽回退 `sizePt` **两处都要改**） |
| [L809](QuickView/ThumbnailProvider/ThumbnailProvider.cpp#L809) | `ComposeSquareThumbnail()` 内 `barH` 同步 `20.0f : 25.0f`，保证图片区让位量与烤入画框一致 |

要点：三层色标（`0.36/0.10/0/0.08/0.15`、`0.30/0.44/0.53/0.66`）与 `+16%/-14%` 提亮压暗算法全部保持原样，只换几何形状，保证「玻璃」质感不变。

### 无需改动

- `QuickView/FormatBarColors.h` —— 颜色表与尺寸无关
- `QuickView/GalleryOverlay.h` —— 成员签名不变
- `QuickView/ImageListThumbnailPanel.cpp` —— 右侧缩略图面板旧胶囊不在本次范围
- 卡片圆角 `6px`、选中态 DodgerBlue 圆角描边、图片 `4px` 圆角边框 —— 均属卡片而非角标，保持原样

---

## 三、验证步骤

1. **编译**：`powershell -ExecutionPolicy Bypass -File _build_only.ps1`
   （内部走 junction `E:\qv_build_tmp` 规避中文路径 NASM 问题，成功后自动重注册 DLL）
2. **缩略图单测导出**：`tests\test_glassbar_provider.exe <样例图> <out.bmp> 256`
   - 用 `jpg` / `png` / `cdr` 各出一张，目视确认：顶部条**四角直角**、更高、字更大
   - 重点看长标签（如 `CR3+RAW`）不溢出卡片
3. **应用内**：启动 `QuickView.exe` 打开样例目录，切胶卷视图 + 网格视图，确认类型条直角放大且不遮挡图片主体
4. **Explorer 端到端**：先清缩略图缓存（`QuickView彻底清缓存.ps1` 或 `_clear_thumbs.ps1`），再打开同目录确认 Explorer 卡片同款
5. **稳定性**：确认无 `0xc0000005` 崩溃；`--thumbnail` CLI 返回前 4 字节为 0

---

## 四、风险与红线

- **[红线] 编译失败必须还原注册文件**：`_build_only.ps1` 的 `Unlock-Products` 会把注册中的 `QuickViewThumbnailProvider.dll` / `QuickView.exe` 改名成 `.bak`。脚本 `finally` 里已有 `Restore-RegisteredProducts`；若出现异常退出导致未还原，**必须先手动把 `.bak` 改回原名**，再处理编译错误，绝不能让系统注册指向缺失文件。
- **卡片与类型条圆角不一致**：卡片本身仍是 6px 圆角，直角类型条会盖住卡片顶部两角圆弧 —— 这正是「不要圆角」的预期视觉效果，不改卡片。
- **长标签溢出**：11pt 下最长标签（`CR3+RAW` 等）约 51px，可用宽约 108px（140px 单元格），不会溢出；若极小格子出现挤压，Explorer 侧已有自动缩字号回退。
- **缩略图缓存**：类型条是**烤进**缩略图位图的，改完必须在 Explorer 侧清缓存才能看到新样式，否则会误判为「没生效」。

---

## 五、提交规范

按项目约定：

1. **改动前**：Git 备份提交（备注含精确时间戳 + 本计划要点），快照包含当前在飞的玻璃类型条改动
2. **改动后**：全部验证通过后二次提交，留存完成态快照

Implementation Plan, Task List and Thought in Chinese
