# CDR（X4+）位图编码探测结论

探测样本：`E:\项目\看图软件\cdr 测试文件\10-22.X4.cdr`（188MB，服装类 X4 文件）

## 容器与结构（由外到内）
1. **ZIP 容器**：文件头 `PK\x03\x04`（共 14 个 ZIP entry，含 `content/riffData.cdr`、`metadata/thumbnails/*.bmp`、`metadata/container.xml` 等）。
2. **`content/riffData.cdr`**：RIFF 文件（`RIFF` + form `CDRE`），含 `vrsn` 与两个 `LIST`。
3. **`LIST('cmpr')`**：Corel 私有压缩块，标记 `CPng`（=`43 50 6E 67`，Corel 压缩封装，内部为 zlib deflate，`78 9C`）。
4. 解压后得到 `bmpt` 容器（`bmpt` 626D7074），内含若干 `bmp `（626D7020）记录。

## 位图实际编码
- `bmpt`/`bmp ` 记录内部是 **Corel 私有裸像素**（带 colorModel / width / height / bpp），**不是现成 PNG/JPEG 文件**。
- 全局扫描：`\x89PNG`（PNG 魔数）计数 = 0；`FFD8`（JPEG 起始）出现 48 次，但上下文显示是压缩数据里的偶现字节，并非真实 JPEG 文件起始（SOI 后紧跟大量 `FF`）。
- 对照 libcdr：`CDRParser::readRImage` 读出的正是这些裸像素，所以 `CDRStylesCollector::collectBmp` 必须逐像素重排成 BGRA DIB（O(宽×高)），下游再编码成 PNG 嵌 SVG。

## 关键结论
- **「X4+ 位图是不是直接 JPEG/PNG」→ 否。** Corel 用私有封装（CPng + 裸像素），不能直接透传绕过 DIB 转换。
- 早期/特定 Corel 版本可能直接嵌入 JPEG/PNG，但本样本（及服装类 X4）走私有像素，libcdr 必须转换。
- 优化空间：RGB/A 像素直通（跳过 `getBMPColor` 逐像素函数）、重复 imageId 缓存；渲染缓存（首次慢、二次秒开）仍是体验层最大杠杆。

## 探测方法（可复用）
- 解 ZIP → 读 `content/riffData.cdr` → 定位 `LIST('cmpr')` → 跳过 CPng 头后 zlib 解压（`zlib.decompress(data[58:])` 或找 `78 9C` 偏移）→ 扫描 `bmpt`/`bmp ` 记录确认编码。
- `CDR_FOURCC_bmpt = 0x74706D62`，`cmpr`/`CPng` 为 Corel 私有标记；解析注意 RIFF chunk 奇数对齐填充、LIST 子类型。
