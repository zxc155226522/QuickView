# Changelog

## [6.30.24] - 修胶卷缩略图去重失效：每帧重复排队同一张图，翻页像整窗冻住
**Release Date**: 2026-10-14

### 🔧 Fix
- **`ImageListThumbnailPanel::EnqueueThumb` 的去重集合从来没生效过**。原顺序是
  `m_thumbQueue.push(std::move(job));` 再 `m_thumbPending.insert(job.path);` —— `job` 已被 move 走，
  `job.path` 是空串，于是 pending 集合里永远只有 `L""` 这一个键，真实路径一个都没登记。
  `count(job.path)` 恒为 0 ⇒ 只要某个格子还没出图，**每个重绘帧都把它重新塞回队列一次**。
  - 后果：队列被同一批图的重复解码任务占满（实测单张图排队 **5150 次**、队列深度 **54429**），
    4 个 worker 全在重复解码；后面的格子要等前面几百个重复任务跑完才轮得到 ——
    一个 300px 的格子实测等 **28 秒**才出图，期间底部胶卷整排空白（用户截图里 IMG_0008 之后全白）。
  - 同时 `OnIsLoading()` 因"可见格既无缓存又未排队"长期为真，主线程满帧率重绘 +
    `WM_IMAGE_THUMB_READY` 洪泛（实测 15 秒内 **13657** 批 `ProcessAsyncResults`），
    表现为"整个窗口冻住、好像一直等画廊加载缩略图"。
  - 修复：先用路径登记再移动入队（两行调换）。
- **pending 的释放时机从 worker 挪到 UI 消费点**。原来 worker 解码完立刻
  `m_thumbPending.erase(result.path)`，而结果此刻还没写进缓存，"已解码待消费"这段窗口照样会被
  重复排队。现在改为 `ProcessAsyncResults` 取到结果时（含丢弃/建图失败的分支）才放开该路径，
  每个路径在"排队 + 在途 + 待消费"全程只占一个队列名额。

### 📊 实测（`E:\qv_nav_repro`，150 个本地 jpg/png，混合 0.09–5.5MB；`QV_NAV_DEBUG=1` → `E:\qv_nav_diag.log`）
| 指标（打开文件夹后静置 15 秒） | 修复前 | 修复后 |
| --- | --- | --- |
| 探针日志行数 | 2289 | 28 |
| 单格排队次数 | 5150（队列深度 54429） | ≤1 |
| 单格重复解码 ≥200ms 的张数 | 846（全是同一个 `IMG_0004.png`） | 0 |
| `ProcessAsyncResults` 批次 | 13657 | 5 |
| 可见格缓存填充 | 28 秒后才填到第 6 格 | 约 1 秒填到 11/12 格 |
- 连按 12 次右方向键（700ms 间隔，`SendInput` 真实按键）：`NAV Next` 选文件 **0.0ms**，
  `LoadImageAsync` 全程 **8.8–14.2ms**（含 Phase1 占位图的 Shell 缓存查询 5–11ms），
  整段翻页期间 UI 线程最重的两条 HANG 只有 **45.1ms / 59.5ms**（`WM_ENGINE_EVENT`），
  未再出现修复前那种一次按键 **2725–3064ms** 的整窗卡死。
- 探针本身按环境变量门控（与 `QV_TIME_CDR`、`QV_PSD_DEBUG` 同风格），不设 `QV_NAV_DEBUG` 时零输出。

### 🧪 新增探针与工具
- `QuickView/QvNavDiag.h`：环境变量门控的文件日志 + QPC 计时 + `WndProc` 包装层
  （`main.cpp` 原 `WndProc` 改名 `WndProcInner`，包装层单条消息 ≥40ms 打 `HANG <ms> <消息名>`），
  消息号→名字表覆盖 `WM_ENGINE_EVENT`/`WM_IMAGE_THUMB_READY`/`WM_NAVIGATOR_DIR_CHANGED` 等自定义消息。
- `StartNavigation` 五段计时（挂起缩略图 / Titan 判定 / Phase1 占位图 / 光标 / 派发解码）、
  `Navigate()` 选文件与跨夹 `Initialize` 计时、胶卷面板列表重建/重排定位/结果消费计时、
  两条缩略图 lane（filmstrip、gallery fast/slow）单张 ≥200ms 记录。
- `tools/nav_ui_probe.ps1`（外部观察：标题切换 + `SendMessageTimeout` 延迟 + 每线程 CPU）、
  `tools/qv_press_right.ps1`（`SendInput` 扩展方向键驱动翻页；`PostMessage WM_KEYDOWN` 在本机不触发翻页，
  `keybd_event` 带 scan=0x4D 会被派生成 `'O'` 而弹出"打开"模态框，测出过 7.7 秒假 HANG）、
  `tools/run_qv_nav_probe.ps1`（带 `QV_NAV_DEBUG=1` 启动）、`tools/enum_qv_windows.ps1`。

### ⚠️ 诚实说明
- 复现夹是我用本机 `Pictures` 里的图复制成的 150 张本地 jpg/png，**不是你实际卡住的那个夹子**；
  重复排队这个缺陷与目录内容无关（任何 >1 张图的胶卷都会中招），但"卡多久"取决于单张解码耗时，
  你机器上若更慢，收益只会更大。
- 顺带量到但**本次没改**：启动后 1 秒的一次性注册表自愈定时器（`TIMER_ID_REGISTRY_CHECK`=993）
  实测在 UI 线程上跑 **2803ms**，表现为"刚打开窗口时先顿一下"，与翻页无关。
- 胶卷面板 `GetItemBitmap()` 会从缓存里把位图指针摘走（`it->second = nullptr`），目前全项目无人调用，
  属于死代码；将来若有人接上，格子会永久空白且不再重试，需要留意。

## [6.30.23] - PSD/PSB 缩略图补齐 ZIP 合成解码，并放行 8BPB（PSB）签名
**Release Date**: 2026-10-09

### 🔧 Fix
- **ZIP / ZIP+prediction 压缩的 PSD 合成图不再只能拿内嵌预览**。6.30.22 的 `PsdComposite` 只支持 compression 0(Raw)/1(RLE)，ZIP 系（2/3）直接 `E_NOTIMPL` 落回那张 64~128px 的预览，所以看着糊。
  - 新增 `ZipRowReader`：按行 inflate，≤1MB 分块从内存映射视图喂 `next_in`；`Z_STREAM_END` 且还有行没解时调 `inflateReset()`（保留 `next_in/avail_in`），所以"每行一条独立 zlib 流"和"整段一条连续流靠行长度表切片"两种成帧走同一份代码；首次失败一次性回退到 raw deflate（`inflateInit2(&zs,-15)`）重试。
  - 新增 `UnfilterPredictionRow`：compression 3 的 PNG 预测 filter 0/1/2/3/4（None/Sub/Up/Average/Paeth，8bit 下 bpp=1）。
  - 解码仍在 `PsdComposite::Load` 里按 `targetWidth/Height` 做跳行缩放，只写目标行，不解整画布。
  - 预算闸 `kZipScaledPixelBudget = 60MP`：ZIP 没有随机访问，缩放请求也得把每一行 inflate 完，实测约 **4ms/百万像素**，超过 60MP 的缩略图请求改走内嵌预览；主画面（`target=0`）不设闸。
- **`.psb` 大文档格式此前根本没被认出来**（顺带发现的真 bug）。`PsdComposite::ParseHeader`、`PopulateHdrInfoFromPsdHeader`、`GetImageInfoFast`、`DetectFormatFromContent`、`PreviewExtractor::ExtractFromPSD` 五处签名判断都只比 `"8BPS"`，而 PSB 的文件签名是 **`8BPB`**（version 字段才是 2）。也就是说代码里写好的 v2 分支（层与蒙版段 8 字节长度、行长度表 4 字节）对真实 PSB 永远进不去。
  - 修复：统一放行 `8BP`+(`S`|`B`)，格式表补 `sig_psb` 一条，仍映射为 `L"PSD"` 派发。
  - A/B 实测（同一份代码只把签名改回"只认 8BPS"再编一版）：六个 `.psb` 样本 300/128 档全部 **NOOUT（一张缩略图都出不来）**；放行后 300/256/128 = **300×225 / 256×192 / 128×96**，与同名 `.psd` 样本逐指标一致。
- **`LoadToMemory` 里第二次 `PsdComposite` 调用没传 target**（PSB/后备分支），缩略图请求会解整张画布进 WIC 位图：42MP ZIP PSD 出一张 300px 的格子要 **168MB**、64MP 要 256MB。补 `decodeCtx.targetWidth/targetHeight`，三处调用点现在都带 `target=300x300`（`QV_PSD_DEBUG=1` 可看）。
- **超预算的大 PSD 不再"干脆没缩略图"**：`kPsdScaledOverBudget`（`FACILITY_ITF 0x421`）派发层据此跳过 Stb 全画布回退（Stb 没有缩放路径，inflate 完还是拿不到）；最后一级预览放宽为"非空 JPEG 即可"，因为 `ExtractedData::IsValid()` 的 `size > 512` 会把 Photoshop 给超大文档写的那张 64×48（约 370 字节）预览丢掉。

### 📊 实测（`QuickView.exe --thumbnail --input … --size …`，同一构建）
- 清晰度（`tools/psd_thumb_metric.py`，8px 周期条纹块的 Michelsen 对比度；PIL BOX 参考 300 档=1.000、128 档=0.333）：`raw / rle / ziprows / zipcont / predrows / predcont` 六个 PSD 与六个同名 PSB 全部 **300: 300×225 stripeC=0.796 / 256: 256×192 stripeC=1.0 / 128: 128×96 stripeC=0.281** —— ZIP 样本修复前是 64×48、stripeC=0.304。
- 耗时（`tools/psd_thumb_time.py`，300/256/128 三档取最大波动）：800×600 各压缩 **21–26ms**（与 raw/rle 同档，未变慢）；18MP **97–99ms**；36MP **172–173ms**；42MP **194–197ms** ⇒ 约 4ms/MP；>60MP 走预览 **24–28ms**（连跑 5 次一致；首次 631/716ms 是冷启动离群值）。
- 全图一致性：`--export-png _samples/psd_tests/psd_predcont_psb.psb` → 800×600，与 `reference.png` 逐像素 **maxdiff=0 / meanabs=0.000**。
- 非 PSD 回归未受影响：`TIFFTEST.tif` 58×300、`JXG71649烫画打版(1).cdr` 与 `jtn_thumb_probe.cdr` 256×256、`colors.psd` 48×48、`seine.psd` 320×240，单次 28–61ms。

### 🧪 测试样本与工具
- `tools/make_psd_test.py` 新增 `PSD_FORMAT=psb`（写 8BPB/version2/8 字节层段/4 字节行长度表）、`PSD_PREVIEW=WxH`、`PSD_PREVIEW_Q`，尺寸参数化到 42/64/68MP；`tools/psb_thumb_check.py`、`tools/qv_thumb_regression.py`、`tools/qv_thumb_repeat.py` 为本次新增。
- `QV_PSD_DEBUG=1` 输出 `[psd] comp/canvas/depth/mode/target`、`[psd] over budget …`、`[thumb] hr/尺寸/loader`（与 `QV_TIME_CDR` 同样的环境变量门控风格，默认无输出）。

### ⚠️ 诚实说明
- ZIP / ZIP+prediction / PSB 的样本全是 `make_psd_test.py` 合成的，手上没有真实 Photoshop 存的 ZIP PSD 或 PSB（库里的 `colors.psd` 是 32bit、`seine.psd` 是 16bit，都不是 ZIP）。两种成帧、五种 filter 都按文档实现并互相验证过，但真实文件若带图层/蒙版段落、白底切片之类的额外数据，仍需拿真机样本复核。
- 128 档仍有锯齿：缩放合成用的是最近邻跳采（stripeC 0.281 vs 面积平均参考 0.333）。改成面积平均会同时改到主画面的合成解码，本次没动。
- CMYK(mode 4) 与 32bit 合成仍然 `E_NOTIMPL`，这类文件照旧只能拿内嵌预览。
- `ExtractFromPSD` 依旧只取第一张 1036/1033 的 JPEG 预览，未处理 format==2 的裸 RGB 预览和 1026/1027/1037 资源。

## [6.30.22] - PSD 缩略图发糊消除：内嵌预览不再按 1/8 塌缩，小预览让位给合成图缩放解码
**Release Date**: 2026-10-08

### 🔧 Fix
- **PSD/PSB 缩略图在小内嵌预览的文件上糊成一团**。
  - 现象：`--thumbnail --size 300` 对 200×200、内嵌 48×48 预览的 colors.psd 输出 **6×6 像素**（BMP 198 字节），128 档位同样 6×6；缩略面板 300px 格子里等于是把 6 个像素拉满整格。
  - 为什么：两层叠加。① `LoadThumbJPEGFromMemory` 找"最小的 ≥target 的 DCT 缩放因子"，找不到时**强制 1/8**（注释写的是"to minimize decode time"）——只要 target > 2×预览最长边就命中，48px 预览→6px、128px 预览→16px。② `LoadThumbnail` 里 PSD 分支调 `tryEmbeddedPreview` 没传 `enforceMinSize`（TIFF 分支 6.30 已加过同一道闸），所以哪怕预览只有 48px 也直接返回，永远不会走合成图解码。
  - 修复：① 该分支改为按 **1/1（预览原始尺寸）**解码，交给渲染层拉伸。这条分支只在 `2×maxDim < target` 时进入，所以解码尺寸天然 ≤target/2（300 档 ≤150px），多解的那点像素是微秒级。② PSD/PSB 传入 `enforceMinSize=true`：预览短于 `min(target,256)` 时落到统一派发，`PsdComposite` 带 `targetWidth/Height` 做**按行跳采的缩放解码**（raw/RLE 的行长度表可 seek，非目标行不解码），拿到的就是真像素；若合成图层不被支持（ZIP 压缩、CMYK、16bit 以上）`PsdComposite` 直接 `E_NOTIMPL`，统一分支内部仍会按原始尺寸重试内嵌预览——不会出现"干脆没缩略图"的回退。
  - 实测（同一构建，`QuickView.exe --thumbnail --input … --size …` 输出 BMP 头）：colors.psd 6×6 → **48×48**（300/256/128 三档一致，3 次调用共 0.71s）；seine.psd（256×192 预览）保持 320×240 / 256×192 / 128×96 不变；回归样本 TIFFTEST.tif 58×300、两张 CDR 256×256 未受影响，单次 0.06–0.12s。
  - 已知仍受限于源头：Photoshop 的缩略图尺寸是保存时定死的，ZIP/CMYK/32bit 合成的 PSD 只能拿到那张预览，本次改完最多是"按原始尺寸给满"，不是重新清晰。要再上一层得给 `PsdComposite` 补 ZIP(inflate) 与 CMYK 通道合成。
  - 顺带留了 `tools/psd_thumb_probe.py`：打印 PSD 画布尺寸与 1036/1033 资源里的预览格式和长宽，判断"糊是源头小还是解码塌"用它一眼就分得清。

## [6.30.21] - 透明底超大图放大后笔画"发光"消除：瓦片铺满视口即隐藏底图层
**Release Date**: 2026-09-25

### 🔧 Fix
- **透明底工艺图（CMYK+alpha TIF）放大后中文笔画带白色光晕**。
  - 现象：5765×30012 名片 TIF 放大到 6-15%，高清笔画外围有一圈 10-20px 的柔和白光；源文件 alpha 是二值的（全图只有 0/255），Python 按 1/8 面积平均复现则完全清晰 → 光晕不是内容自带，是渲染叠出来的。
  - 为什么：Titan 双层结构里 `baseVisual`（屏幕尺寸底图，被 LINEAR 拉回全幅）永远画在所有 LOD 瓦片下面。不透明照片无所谓（瓦片不透明直接盖住），但透明底图的瓦片背景也是透明的，premultiplied 叠加时底图里被拉伸糊开的笔画就从瓦片透明处透出来——锐利笔画 = 瓦片层，光晕 = 底下那张糊的。
  - 修复：`TileManager::ViewportFullyCovered()`（当前 LOD 覆盖上次调度视口的每一块都已 Ready 才算覆盖）+ `CompositionEngine::SetBaseVisible()`（经 `IDCompositionVisual3::SetOpacity` 控底图层，与交叉淡入用的层视觉不冲突）。`OnPaint` 里 `UpdateVirtualTiles` 之后按 `hrTile != S_FALSE && covered` 决定隐藏/恢复底图。瓦片未齐（放大动画中、快速平移、lod 未建）时底图照常显示，不会出现空洞。
  - 实测（当前构建 + PrintWindow 抓屏）：同一文件 12% 缩放，修复前笔画边缘 38→255 过渡 ~20px，修复后 ~2px；6% 整屏中文书法字全部锐利，无光晕。

## [6.30.20] - 超大图放大后瓦片不再"缺席"，重入/保留缩放场景不再发虚
**Release Date**: 2026-09-25

### 🔧 Fix
- **超大图（Titan）放大发虚的第二根源：瓦片管线从未按"当前缩放"调度**。6.30.19 修好了整张查看（底图降采样），本版修放大链路。
  - 现象：打开 5765×30012 CMYK TIF 后放大，或浏览到别的文件再切回来（保留缩放），画面一直停留在被拉伸的低清底图上（放大字有辉光、发虚），高清瓦片永远不出现。
  - 为什么：Titan 图像可以**仅靠 DComp 提交完整上屏**（底图渲染、窗口同步、缩放变换都不经过 WM_PAINT），而瓦片调度（`TileManager::Update`）只在 `OnPaint` 里评估。凡是"最终缩放没有伴随一次 Image 层绘制"的场景——保留缩放重入、软刷新、窗口尺寸不变的同步——TileGate 就一次都不跑，瓦片自然一张都不到。SVG/矢量路径在加载完成后早已强制 `InvalidateRect`，位图 Titan 路径缺同样的动作。
  - 修复 1（`main.cpp`）：加载完成（`g_isLoading` 清零）后强制 `RequestRepaint(PaintLayer::Image)`，保证 TileGate 至少按最终缩放评估一次；此后瓦片就绪 → `Main_TileReady` → 再次重绘，管线自续。
  - 修复 2（`ZoomAnimation.cpp`）：滚轮平滑缩放动画（16ms 定时器只推 DComp 变换、全程零重绘）在**结束**与**中止**两个出口各补一次 `RequestRepaint(Image)`，动画停下时最终缩放必然进入瓦片管线。
  - 逐级验证（插桩 + 截图）：5765×30012 未压缩 CMYK TIF，缩放 0.038→LOD4（4 块）、0.073→LOD3（6 块）、0.143→LOD2（12 块）全部构建并在 50-70ms 内上传上屏，对应档位截图文字锐利；底图/LOD 视觉的 DComp LINEAR 插值未改。
- **遗留观察（本机复现环境受限，未定性）**：连续缩放交互中偶发 UI 线程停止绘制（自写全量转储显示全部线程空闲等待、无死锁栈），伴随个别边界瓦片停留 missing 状态；与远程桌面虚拟显示适配器环境相关性强。已注册 WER LocalDumps（QuickView.exe → C:\qvdiag\dumps），下次复现可直接取栈。

## [6.30.19] - 超大图底图降采样改为面积平均，TIFF 整张查看不再发糊
**Release Date**: 2026-09-24

### 🔧 Fix
- **超大图（>8192px，主要是 TIF）整张查看时糊**：底图与 LOD 的软件降采样从双线性换成真面积平均。
  - 为什么糊：糊是**解码时**烙进去的，不是渲染时。Titan 底图只解到屏幕尺寸，全分辨率→屏幕尺寸这一步用双线性，每个输出像素只读 4 个源像素，倍率 15:1 时其余 ~99% 的像素直接被丢掉，细线和小字整条消失；而 `TileManager.cpp:130` 在 `absoluteZoom <= basePreviewRatio` 时根本不调度高清瓦片，所以这块软底图就是最终画面，缩放也救不回来。
  - 新增 `ImageLoaderSimd::ResizeAreaAverageStreaming`：按输出行分带的面积平均。不直接用现成的 `ResizeAreaAverage`，因为它要 `dstW*4*srcH` 的 int32 中间缓冲（30000×20000 源在 LOD1 约 4.8GB，分配必然失败），本函数额外内存只有 O(dstW)；累加用 int64（单个输出像素覆盖 >2000 源像素时 int32 会溢出）；请求不是降采样时退回双线性。
  - 并行用 `std::thread` 手动分带（最多 8 带），**不是** `#pragma omp`：本目标没有开 `-fopenmp`、产物里也没有 libomp/vcomp 符号，文件里既有的 omp pragma 实际是空转的，写上去只会静默串行。
  - 替换 7 个调用点：`HeavyLanePool.cpp` 底图(:1315)、级联 LOD(:3235)、直降 LOD(:3246)、MasterRoute(:3346)、FullDecodeAndCacheLOD(:3483)；`ImageLoader.cpp` 统一解码后软降采样(:16847) 与 WIC 分支(:17563，JPEG 压缩的 TIF 走这里)。Titan 分档/瓦片/DComp 双层结构一律未动。

### 📊 实测（把同一份算法单独编译，12000×8000 → 1920×1080，16 逻辑核）
- **细线保真**（这就是用户看到的"糊"）：每 8px 一条 1px 黑线做 8:1 降采样 —— 双线性输出 `[255,255]`，整条线全丢；面积平均输出 `[223,223]`，线全部保留且无断裂。
- **正确性**：奇数倍率随机图上与 double 参考框滤波逐像素比对，最大误差 **0**。
- **耗时**：单带 234ms / 4 带 70ms / 8 带 48ms。相对原双线性（同机标量版 45ms）多出的量级在几秒级的超大图解码路径里可忽略。

### ⚠️ 仍未处理
- JPEG 压缩的 TIF 依旧过不了 `MiniTiff.cpp:401` 的 CapabilityGate，落到 WIC 兜底（本次只保证 WIC 那条分支的降采样也用面积平均）。
- 没有接 TIF 文件自带的 sub-IFD 金字塔 / 跳条带预览路径（`MiniTiff.cpp:1108/:1287/:1562`，目前只服务缩略图），那才是省掉"先整张解码"的根本路子。
- DComp 层的插值仍是 LINEAR，未改。
- 真实大图上的观感与打开耗时需肉眼复核（本次只做到编译通过 + 算法级实测）。

## [6.30.18] - CAD 解析缓存改为字节预算 + LRU，内存不再无界增长
**Release Date**: 2026-09-01

### 🧹 Changes
- **CAD 解析共享缓存（`ImageLoader.cpp`）的容量策略从"满 24 条整表清空"改为 64MB 字节预算 + LRU 逐条淘汰**:
  - 为什么改：一张工程图的 SVG 就有数 MB（实测 DWG 达 7.15MB），按条数封顶意味着最坏情况要累积到约 170MB 才一次性全清（24 条 × 7MB 的算术推算），而且整表清空会把**正在被使用的条目**连同刚解析完的结果一起丢掉，翻文件夹时容易反复全量重解析。
  - 怎么做：每条缓存记账自己的 SVG 字节数和最近使用序号，超出 64MB 预算时按 LRU 逐条淘汰。**仍在解析中的条目不参与淘汰**（`bytes == 0`），否则并发挂接的等待者会拿不到结果；若某一刻在途条目本身就超预算，允许暂时超出，等它们完成后立即收敛。
  - 淘汰只影响"下次打开要不要重算"，不影响任何渲染输出；进程退出时缓存整体释放（本就是纯内存结构，不落盘）。

### 📊 实测（缩略图服务连续喂 12 份 DWG 副本，每份缓存约 7.4MB）
- 服务基线 13MB → 每新增一份涨约 7.4MB → **第 9 份起稳定在 92MB 不再增长**，预算生效。
- 淘汰确认：重问最早那份（已被挤出）耗时 **2284ms**，即完整重新解析；重问最新那份 **620ms**，即正常命中。快路径没有被误伤。
- 回归确认：`--export-png` 四种格式的 `rc`、耗时与非白像素数全部与 6.30.17 **逐项相同**（DWG 158731 / DXF 240981 / 合身款 1592242 / PLT 158962），渲染输出零变化。

### ⚠️ 仍未处理
- `%TEMP%` 下 `qvstream_*` 落盘临时文件在累积（本机实测 676 个 / 17.1GB，跨 8-21 至 9-01，`.tif` 与 `.pdf` 占九成）。那是缩略图处理器把 Shell 的 `IStream` 转成真实文件的中转，属**磁盘**占用而非本次的内存问题，清理逻辑存在但会静默失败，需单独定位。

## [6.30.17] - 修复 DWG 预览打不开：样条离散失控（SVG 68MB → 7MB）
**Release Date**: 2026-09-01

### 🐛 Bug Fixes
- **修复：`DNTS30062(1).dwg` 打开后一片空白 / 被判为加载失败**:
  - 根因：`DwgRenderer::Render()` 里 SPLINE 的离散策略写死成"每个控制点采 20 个点"（`numSamples = max(100, num_ctrl_pts * 20)`）。工程图/向量化底图的样条控制点总数动辄数万，乘以 20 后离散出上百万个顶点，SVG 膨胀到 **68MB**、渲染耗时 **13.7 秒**，直接超过 `kDwgTimeoutMs = 8000` 的加载超时——主视图与资源管理器缩略图同时判死，用户看到的就是"这个 DWG 打不开"。HATCH 的样条边界另有 `max(50, n * 10)` 同款问题。
  - 修复：改为**按曲线自身尺寸的相对弦高自适应细分**（`FlattenSpline` / `FlattenSegment`）。先在每个 knot 区间两端点之间取中点，测该点到弦的法向偏差；偏差小于容差即视为平直、一个区间只出一个点，否则递归二分。容差取**控制点包围盒对角线 × 1e-4**（凸包性质保证包围盒是曲线尺寸的安全上界），因此纯直段样条退化为 2 个点、弯曲处自动加密，放大若干倍仍看不出折线化。
  - 三个关键细节：
    1. **容差必须是纯几何量**。早期版本取 `max(包围盒对角线, 参数区间长度) × 相对容差`，把参数空间混进了长度容差——"参数跨度大而绘图尺寸小"的样条会被当成完全平直处理，真实曲率整段丢失。改为只用包围盒对角线后 DNTS 输出 6614KB → 7150KB，多出的 500KB 全是被错误抹掉的弯曲细节。
    2. **深度上限 5 是代价闸门**。实测深度 6 与深度 5 输出**逐字节一致**（容差已收敛），继续放开深度只会让向量化底图这类锯齿样条一路细分到上限。单条样条另有 6000 点硬上限防御畸形数据。
    3. **平直性只看中点会漏判**。带拐点的 S 形区间中点恰好落在弦上、两端却外鼓，故在 1/4、1/2、3/4 三处都测偏差取最大值。本语料上字节输出不变、耗时 +8%，保留。
  - 顺带修掉一个顶点冗余：`FmtFloat` 是 `%.3f` 去尾零，容差足够小时相邻采样点会落到**同一个输出字符串**上——这类重合点只放大路径体积、不改外形，新增 `EmitFlatPoints` 按 `llround(x * 1000)` 去重后跳过。

### 📊 实测对比（同一套独立基准，仅换 DwgLoader.cpp）
| 文件 | 修复前 | 修复后 |
| --- | --- | --- |
| `DNTS30062(1).dwg` | 68361KB / 13770ms（超时→空白） | **7150KB / 1593ms** |
| `合身款G24673-0808-Joanna-烫画T(2).dwg` | 652KB / 34ms | 12KB / 1ms |
| `DNTS30062(1).dxf` | 2461KB | 2461KB（逐字节一致，图中无样条） |
| `DNTS30064.dxf` | 一致 | 一致 |
| `zdf.dwg` / `文件-20260811-212341.dwg` / `文件-20260820-140409.dwg` | 1KB / 0KB / 23KB | 逐字节一致 |

体积 9.6 倍缩小、耗时 8.6 倍下降，且从超时线外 13.7 秒回到 1.6 秒——距 8 秒超时还有 5 倍余量。

### ✅ 端到端验证（应用自身链路，Release-LTO）
- `--export-png` / `--export-svg`：DWG `rc=0`，7150KB SVG / 1795ms，光栅 2869×4000、非白像素 158731，裁片布局、轮廓线与标注文字完整可见（修复前该文件导出直接失败）；DXF 保持 2461KB / 238ms 且 6.30.16 的文字轮廓不受影响；PLT 1696KB / 155ms。
- 缩略图服务（`--thumbnail-server` 命名管道，取 `C:\Windows\Temp\qvthumb_server.log` 服务端计时）：DWG **冷 2129ms / 热 525ms**，返回 `status=OK`、188470 字节 BMP（184×256，长宽比与原图一致）；DXF 256ms、PLT 240ms。修复前 DWG 走不到这一步。
- 像素级复核（Chrome headless 光栅化两版 SVG 后逐像素比对）：`garment` 差异像素 0.846%、墨量 300318 → 301526；`dnts` 差异 0.319%、墨量 77904 → 87822（新版更多，即找回的曲率），6400px 放大重测差异稳定在 0.70% 以内，且差异集中在描边抗锯齿边缘而非形状缺失。
- 说明：`合身款…dwg` 652KB → 12KB 一度疑似丢数据，实测该样条 76 个控制点只有 25 个 knot 区间（AutoCAD 大量重复节点），1 点/区间本就是保真下限；光栅对比与人工看图均确认图形完整、无多边形化。

### ⚠️ 未在本次范围内
- `zdf.dwg`、`文件-20260811-212341.dwg`、`文件-20260820-140409.dwg` 生成 0~1KB 空 SVG 是**另一类既有问题**（解码侧无几何输出，与离散策略无关），本次逐字节未改变其行为。

## [6.30.16] - DXF/DWG 文字轮廓化，文字终于显示出来了
**Release Date**: 2026-09-01

### 🐛 Bug Fixes
- **修复：DXF/DWG 大图所有文字（TEXT/MTEXT/DIMENSION）不显示**:
  - 根因：PLT/DXF/DWG 走 Direct2D 原生 `ID2D1DeviceContext5::CreateSvgDocument`，而 D2D 实现的 SVG 1.1 子集**不做任何 `<text>` 排版**（不取字体、不算字距、不支持 `textPath`）。原先发出的 `<text>` 元素被静默丢弃，图纸几何画得出来、标注和标题栏文字全部消失。
  - 修复（按选定路线：生成 SVG 时把文字转成 path 轮廓，D2D 后端不动）：`DwgLoader.cpp` 新增 `TextOutliner`，用 GDI `GetGlyphOutlineW(GGO_NATIVE)` 取字体二次贝塞尔轮廓，转三次曲线写成 `<path d=...>`；按字形基线推进 `advanceX` 排版，支持旋转、倾斜、镜像与字宽/字高缩放，`<mtext>` 的段落换行与 `dim` 的测量文本同样走该路径。本地坐标 `(u,v)`（u 沿基线、v 向下）映射回 CAD 为 `(u·cosθ+v·sinθ, u·sinθ−v·cosθ)`，SVG 再取负 y。字形映射表按 (字体, 字号) 缓存，同一字符串不重复取轮廓。
  - 顺带修掉一个**潜伏的 XML 合法性 bug**：文字分组与 INSERT 块引用两处 `<g transform="translate(x,y)"` 的 `transform` 属性**少写了闭合引号**，生成的 SVG 不是合法 XML。前者是本次新代码，后者自 6.30.14 起就存在——任何含块引用的 CAD 文件都会整份渲染失败（`CreateSvgDocument` 直接返回 `E_INVALIDARG 0x80070057`）。两处均已补齐。
  - 验证：`DNTS30062(1).dxf` 210 个文字对象全部出轮廓，无一个丢失；离屏光栅化对比加字前后像素 `ink 34447 → 45279`（全图）/ `10742 → 34058`（标题栏裁剪），字形形状、字腔（hollow counter）与中英文混排均正确；`--export-png` 走应用自身加载链路输出结果一致。

### ⚡ Performance（轮廓化的代价，实测）
- 应用内 CAD 加载 126ms → 约 180ms（`libredwg_read=92ms`、`svg_render=88ms`，其中 210 个文字取轮廓）；SVG 体积 686KB → 2461KB；`CreateSvgDocument` 5.5ms → 18.4ms。
- 相对 6.30.15 之前的 3123ms 仍是约 17 倍提速，文字可见性远值得这点开销。

### 🧹 Changes
- 移除开发期把生成的 SVG 与计时落盘到 `%TEMP%\qv_cad_dump.*.svg` / `qv_cad_diag.txt` 的临时诊断，`LoadCadToSVG` 只保留 `OutputDebugStringA` 的 `[CAD-DIAG]` 计时行。

## [6.30.15] - DXF 大文件解析提速约 30 倍（LibreDWG 表控制索引）
**Release Date**: 2026-08-31

### ⚡ Performance
- **1.8MB 工程图 DXF 加载 3123ms → 126ms（实测）**：28609 对象的 AutoCAD 图纸打开耗时从 3.1 秒降到 0.13 秒，加载环基本不再出现。
  - 根因：LibreDWG 的 `dwg_find_table_control()` 只缓存**命中**的表控制对象，未命中时退化为对 `dwg->object[0..num_objects)` 的全量线性名字扫描。本图有 57426 次表句柄解析，其中绝大多数查询的表（VISUALSTYLE、PLOTSTYLENAME 等）在图中根本不存在 → 57426 × 28609 ≈ 16 亿次字符串比较，独占 3133ms 中的 2997ms。
  - 修复：`custom-ports/libredwg/perf_dxf_table_control_probe.patch` 在 `Dwg_Data` 内新增 POD 增量游标表 `ctrl_probe[32]`（零分配，随现有 memset 清零），按表名记住"已扫到第几个对象"，下次从游标续扫而非从头重扫。导入过程中对象只追加不删除，故后出现的表控制对象仍会被发现；**未命中永不被写入缓存**，因此不会伪造或抑制任何有效命中。
  - 验证：补丁前后 `err=0x1`、`objects=28609` 完全一致（解码结果零变化），仅耗时下降；独立基准 3134ms → 87~95ms，应用内 `[CAD-DIAG]` 126ms / 119ms（其中 LibreDWG 解析 88~92ms、SVG 生成 26ms、D2D `CreateSvgDocument` 6ms）。

### 🧰 Port 维护
- 该补丁与已有的 `perf_dxf_ascii_strlen`（DXF 字符串读取 O(n²)）、`libredwg_memory_cancel`（内存解析 + 取消钩子）一并固化在 overlay port `custom-ports/libredwg`，`portfile.cmake` 已登记，重建端口即自动生效。

### 🧹 Changes（承接 6.30.14）
- DXF/DWG 改走 HeavyLane 后台线程池加载，解析不再阻塞 UI 线程；SVG 搬运补拷 `formatDetails`（修复上一版 MuPDF 降级问题）并改用移动语义省掉数十 MB memcpy。
- `LoadCadToSVG` 消除"写临时文件再让 LibreDWG 读回"的中转，改为内存流直接解析；DWG 超时经 `cancel_check` 钩子真正中断解码。
- 移除开发期写死 `E:\qv_cad_debug.log` 的临时文件日志，计时诊断统一保留在 `OutputDebugString` / `Cad_Timing` ETW。

## [6.30.11] - 加大缩略图右上角类型胶囊
**Release Date**: 2026-08-30

### ✨ Features & UX
- **右上角类型胶囊直径从画布 26% 加大到 38%**：小尺寸缩略图下也能一眼认出格式（白字缩写随圆同步放大，放不下仍自动缩字号）；距边距 5%→4%。需重新生成缩略图后可见（部署脚本自动清缓存）。

## [6.30.10] - 关闭系统"缩略图类型图标"叠加，缩略图仅保留右上角胶囊章
**Release Date**: 2026-08-30

### 🧹 Changes
- **撤销缩略图右下角自绘字母章**（6.30.10 开发中尝试后按需求移除）：缩略图恢复为"原图 + 右上角胶囊章"。
- **关闭 Windows"在缩略图上显示文件图标"**（`ShowTypeOverlay=0`）:
  - 该系统功能会把文件的类型图标叠加到缩略图右下角，但其图标来自删不掉的 iconcache，一直显示已废弃的旧版 logo 且无法更新（重启、清缓存均无效）。关闭后缩略图右下角不再出现任何旧图标。
- **每格式专属文件图标（列表/详细信息视图的圆形字母章）不受影响**；IconHandler 动态图标章保留。

### 🧹 Maintenance
- 排查并记录本机 SageThumbs（32 位壳扩展，指向已删除的 `E:\项目\win7 看图软件\SageThumbs\`）残留注册的影响：其老式 IExtractImage/PropertyHandler 槽位为惰性残留（DLL 已不存在，不执行）。

## [6.30.9] - 图标资源 ID 迁移至 200 起（规避 Explorer 图标缓存残留）
**Release Date**: 2026-08-30

### 🐛 Bug Fixes
- **修复：部分文件右下角仍显示旧版"logo+字母章"图标**:
  - 根因：6.30.6 旧图标被 Explorer 图标缓存（iconcache_*.db）留住——`iconcache_*.db` 即使杀掉 Explorer 也常被系统进程占用而无法删除；而图标注册位置（`DefaultIcon = "exe,-<ID>"`）在 6.30.6→6.30.8 间从未变化，缓存键不变导致 Explorer 永不重新提取。
  - 修复：全部格式图标资源 ID 从 100–169 迁移到 200–269，注册表 DefaultIcon 随版本全量重注册刷新为 `",-2xx"`——缓存键改变，Explorer 强制重新提取新图标。此后任何旧版本升级到本版都会自动拿到正确的圆形字母章图标。

## [6.30.8] - 文件类型覆盖图标（IconHandler 动态字母章）
**Release Date**: 2026-08-30

### ✨ Features & UX
- **IconHandler（IExtractIconW）文件类型覆盖图标**:
  - 缩略图 DLL 新增第二个 COM 类（CLSID `{DAA561A2-0EEA-478F-9C2E-DBC41B59056B}`，注册于各 ProgID 与 `.ext` 级 `ShellEx\{00021401-…}`）：Explorer 显示"图标"（列表/详细信息/小图标/无缩略图场景）时**实时按扩展名合成**类别色圆形字母章，与静态 DefaultIcon/缩略图右上角胶囊同一套类别色语义。
  - 与缩略图 provider 同一套注册管道：`SettingsOverlay::RegisterAssociations`、DLL 自注册 `DllRegisterServer`、`QuickView缩略图重注册.ps1` 三处同步；反注册三处同步清理。
  - 视觉与静态图标一致，但实现动态化——以后调整章样式无需重新编译 exe 图标资源；缩略图显示完全不受影响。

## [6.30.7] - 文件图标改为纯圆形字母章（去 logo 底图）
**Release Date**: 2026-08-30

### ✨ Features & UX
- **每格式专属文件图标重新设计——整枚图标就是字母章**:
  - 图标 = 类别色实心圆 + 白字格式缩写（JPG/PNG 绿、CR3/DNG 紫、CDR/SVG 蓝、PDF 红、PLT/DXF 青、PSD 靛…），与缩略图右上角类型胶囊同一套配色语义；去掉此前的 QuickView logo 底图（Adobe "Ps" 方块同款思路，章即图标，更大更醒目）。
  - 16–256px 各尺寸单独合成；纯色圆形经调色板压缩，70 枚共约 1.6MB（较上版减半）。
  - 资源 ID 与注册表 DefaultIcon 不变（",-<资源ID>"），启动重注册广播自动刷新 Explorer 图标缓存。
- **缩略图保持 6.30.6 形态**：右上角类型胶囊章保留；试行的"右下角悬浮格式章"方案撤销，未进入提交。

## [6.30.6] - 每格式专属文件图标（右下角格式字母章，Ps/Ai 风格）
**Release Date**: 2026-08-30

### ✨ Features & UX
- **70 个受支持格式各一枚专属文件图标**:
  - 图标 = QuickView logo 底图 + **右下角类别色圆角字母章**（格式缩写：JPG/PNG 绿、CR3/DNG 紫、CDR/SVG 蓝、PDF 红、PLT/DXF 青、PSD 靛……），不同格式字母+颜色不同，列表/详细信息/小图标视图一眼区分格式（Adobe Ps/Ai 风格）。
  - 由 `_gen_format_icons.py` 从 SupportedExtensions.h 派生，生成 `QuickView/icons/*.ico`（16–256px 各尺寸单独合成，≤48 BMP 帧、≥64 调色板 PNG 帧，共约 2.2MB）+ `FormatIcons.h`（扩展名→资源 ID 表）+ `format_icons.rc`（QuickView.rc include 编入 exe，资源 ID 100 起）。
  - 每扩展名 ProgID 的 `DefaultIcon` 改为 `",-<资源ID>"` 按资源 ID 引用（不受图标增删的索引漂移影响）；`QuickView.Image`/`QuickView.Vector` 通用 ProgID 保持主图标。
  - 版本升至 6.30.6 触发 `IsRegistrationNeeded` 全量重注册，DefaultIcon 自动刷新。
- **缩略图行为不变**：缩略图上的右上角类型胶囊角标保持原样。

## [6.30.5] - 未勾选的格式绝不自动关联
**Release Date**: 2026-08-30

### 🐛 Bug Fixes
- **严格尊重「打开关联」勾选，未勾选 = 永不自动关联**:
  - 修复「全部取消」后关联被自动加回:`FileAssocExts` 空列表的含义从"全部关联"改为"一个都不关联";加载配置时不再自动填充默认列表、不再自动补入新增格式(旧行为会把用户取消勾选的格式悄悄加回来)。
  - 修复向量/文档格式(cdr/cmx/plt/dxf/dwg/pdf/ai/svg/svgz)无条件写 `.ext` 关联的问题:现在仅为勾选的格式注册。
  - 启动/看图自愈同步收紧:仅接管用户勾选的格式;未勾选的格式即使被其他应用占用也不抢。
  - 勾选列表中的旧版残留(.cbz/.zip/.cbr/.rar 等已不支持的归档格式)不再被重新关联。
- **关联仍然被其他应用抢回的说明**:「照片」AppX 与 Edge 内置了关联回收逻辑(后台运行时检测并改回),这是应用层的对抗,Windows 无锁定机制。QuickView 的启动自愈 + 看图自愈会在每次使用时抢回勾选格式;若要彻底止住 Edge 抢 PDF,可在 Edge 设置中关闭"启动增强"与"关闭后继续运行后台应用"。

## [6.30.4] - UserChoice 合法哈希写入 + 启动自愈
**Release Date**: 2026-08-30

### ✨ Features & UX
- **UserChoice 合法哈希写入(真正的注册表级接管)**:
  - 新增 `QuickView/UserChoiceHash.{h,cpp}`:移植 SetUserFTA/PS-SFTA 的 UserChoice 哈希算法(扩展名+SID+ProgId+按分钟取整时间+shell32 内嵌 UserExperience 字符串 → MD5 → 两轮乘法混合,移位为**逻辑右移**,已用 PS-SFTA 实测输出逐字节校验),可离线为任意 ProgId 计算出系统认可的 Hash 并直接写入 `FileExts\<ext>\UserChoice`。
  - 接管优先级:SetAppAsDefault API(可用的系统上) → 本地哈希写入 → 删除 UserChoice 回退。
  - 实测效果:系统接受写入的哈希,双击 jpg/pdf 直接打开 QuickView;**「照片」AppX 与 Edge 在后台运行时会重新抢占 jpg/png/pdf 的 UserChoice**(删除法无效,有效哈希也会被覆盖)。
- **启动自愈**:`ReassertDefaultTakeover()` 在每次启动空闲时执行(不再只在版本变化时),把勾选格式的 UserChoice 从抢占者手里抢回来——QuickView 常用即常保。仅改动时才广播 SHCNE_ASSOCCHANGED,避免无谓的图标刷新风暴。
- **看图自愈**:`ReassertTakeoverForExt()` 挂在 LoadImageAsync(所有打开/翻页的必经点),正在查看某格式时轻量自检(一次注册表读,命中才写)并抢回该格式关联——「照片」AppX/Edge 的后台抢占在下次看图时即被纠正。
- 结果:无论生效 ProgID 是 QuickView 还是系统应用,资源管理器类型列/按类型分组均显示每格式名称("JPG 文件"/"PDF 文件"),不再出现 "QuickView Image Viewer" 通用名。

## [6.30.3] - 默认应用注册表级强制接管
**Release Date**: 2026-08-30

### ✨ Features & UX
- **勾选格式强制接管默认应用(不依赖系统 API)**:
  - 背景:系统 API `IApplicationAssociationRegistration::SetAppAsDefault` 在部分 Win10 19045 上对所有格式一律返回 E_FAIL,"官方通道"写默认应用失效。
  - 现在对用户「打开关联」勾选的格式:UserChoice 已是 `QuickView.<ext>` 则跳过;否则先试官方 API,失败(或该 API 不可用)则清除该扩展名的 UserChoice——Shell 回退到 `.ext` 默认值(每扩展名 ProgID,QuickView 接管)。纯 HKCU 注册表操作,任何电脑行为一致。
  - 清除前校验 `.ext` 默认值已指向 `QuickView.<ext>`,保证接管后双击行为正确;未勾选的格式绝不抢其他应用的默认。
  - 类型列/按类型分组随之显示每格式名称("JPG 文件"/"PDF 文件"/...),包括此前被照片 AppX、WPS、Edge、360 等占用的格式。

## [6.30.2] - Explorer 按类型分组可区分格式
**Release Date**: 2026-08-29

### 🐛 Bug Fixes
- **资源管理器「类型」列/按类型分组无法区分格式**:
  - 根因:所有栅格格式共用 `QuickView.Image`、矢量/文档格式共用 `QuickView.Vector`,资源管理器「类型」列读取生效 ProgID 的 FriendlyTypeName,导致整文件夹的文件归组为 "QuickView Image Viewer"/"QuickView Vector Image"。
  - 修复:为每个扩展名建立独立 ProgID(`QuickView.jpg`/`QuickView.png`/...),各自携带类型名("JPG 文件"/"PNG 文件"/...;同格式别名共用一名,分组时自然归到同一组),见新增 `QuickView/FileTypeNames.h` 对照表。
  - `.ext` 默认值、Capabilities FileAssociations(进而 UserChoice/默认应用)全部改指每扩展名 ProgID;通用 `QuickView.Image`/`QuickView.Vector` ProgID 保留作为旧 UserChoice 哈希的兜底。
  - 缩略图不受影响:provider 仍以 `.ext` 级 ShellEx(最高优先级)+ 各 ProgID 级 ShellEx 注册。
  - `IsRegistrationNeeded()` 补充版本号比对:版本变化即触发重注册,避免新增注册表字段被 Golden Path 跳过。
  - 旧 UserChoice 迁移:旧版本把部分格式的默认应用 UserChoice 指向通用 ProgID(如实测 `.pdf`/`.ai`/`.ico`),这些文件仍显示 "QuickView Image Viewer"/"QuickView Vector Image"。注册时检测到此类旧指向且 `.ext` 默认值已是每扩展名 ProgID 的,清除旧 UserChoice 让 Shell 回退到新 ProgID(打开行为不变,类型名恢复)。注:系统 API `SetAppAsDefault` 在部分 Windows 10 19045 上已返回 E_FAIL,故采用回退式迁移。

## [6.23.0] - CDR/CMX Vector Format Support (libcdr Integration)
**Release Date**: 2026-08-02

### ✨ Features & UX
- **CorelDRAW CDR & CMX Support**:
  - Integrated libcdr (LibreOffice) + librevenge as source-embedded static libraries.
  - CDR/CMX files are parsed and converted to SVG XML, then rendered via the existing Direct2D native SVG engine with lossless zoom.
  - Supports both `.cdr` (CorelDRAW Document) and `.cmx` (Corel Exchange) formats.
  - Format detection in PeekHeader and routing in ImageLoader::LoadToFrame.
- **Boost Dependency**: Added boost-algorithm, boost-optional, boost-property-tree, boost-spirit (header-only) via vcpkg for libcdr internal use.

### 🏗️ Architecture
- **Source-Integrated Third-Party Libraries** (same pattern as unrar-mini):
  - `third_party/librevenge/` — Core + Stream libraries with custom CMakeLists.txt.
  - `third_party/libcdr/` — CDR/CMX parser with custom CMakeLists.txt and ICU stub headers.
- **Windows Compatibility Fixes**:
  - librevenge downgraded to C++17 (shared_ptr::unique() removed in C++20+).
  - Generated `win_compat.h` force-included for POSIX stat macros (S_ISREG/S_ISDIR).
  - ICU stub headers created (charset detection disabled, non-critical for standard-encoded files).
  - Custom triplet updated to enable exceptions for all `boost-*` ports.

## [6.22.3] - RAW+JPEG Folding, Minimap & Performance Optimization
**Release Date**: 2026-07-17

### ✨ Features & UX
- **RAW+JPEG Intelligent Pairing & Folding (#201)**:
  - Folded same-name RAW+rendered (JPEG/TIFF/etc.) images into single gallery items.
  - Implemented asynchronous, background EXIF capture-time matching and verification to prevent false pairing.
  - Integrated RAW visibility toggle to hot-swap visible layers in gallery, title, and info panels.
  - Supported side-by-side comparison of active pair components with `Shift + C` shortcut.
  - Implemented three-way deletion handling (delete rendered, delete RAW, or delete both) with Undo support.
  - Introduced configurable whitelists and toggle switch `PairRawJpeg` under `[Image]` section in ini settings.
- **Detail Loupe (Detail Magnifier) (#201, #216)**:
  - Added press-and-hold magnifier (default `L`) using nearest-neighbor rendering.
  - Enabled live magnifier resizing via mouse wheel.
  - Synchronized Loupe viewports across both panes in Compare mode.
  - Added options for circular/square magnifier shapes and high-contrast borders.
  - Resolved coordinate offset mapping issues under EXIF rotation and scaling.
- **Interactive Minimap (Navigation Map) (#215, #216)**:
  - Implemented standalone Minimap window overlays with viewport region tracking.
  - Enabled drag-to-pan viewport controls mapping back to main image.
  - Added high-contrast borders, shadow effects for the close button, and dynamic edge tooltips.
  - Synchronized Minimap viewport scaling and dragging coordinates with EXIF rotations.
- **Multi-Level Undo & Trash Actions (#216)**:
  - Implemented multi-level Undo history for rename, rotate, and flip actions.
  - Added optional Recycle Bin confirmation dialog checkbox.
  - Integrated delete commands directly within the filmstrip gallery context menus.
- **Window Scaling & Keyboard Pan (#215, #216)**:
  - Added hotkey bindings for panning via keyboard with configurable step sizes.
  - Added Fit Window and Fill Window scale options.
  - Blocked Alt+Wheel zoom-bypass edge cases.
- **Gallery & Info Panel Enhancements (#216, #203, #144)**:
  - Added a compact minimal bottom toolbar with a clickable auto-stretch button in FullGrid mode.
  - Added dark background overlay layer to Info Panel Lite with customizable tag-cloud layouts.
  - Restored expand (+) and close (x) contrast colors on Compare HUD overlays and implemented overlap avoidance.

### ⚡ Performance & Architecture
- **SIMD RAW Decoding Loop Optimization**:
  - Rewrote LibRaw RGB-to-BGRA conversion loops using Google Highway SIMD vector instructions.
  - Applied OpenMP static loop scheduling to maximize CPU core utilization on high-MP RAW decodes.
- **Memory-Mapped WIC Pipeline (#206)**:
  - Implemented memory-mapped IStream loaders for WIC-decoded large TIFF/RAW images to bypass standard disk I/O bottlenecks.
- **Exts Classification Centralization (#201)**:
  - Extracted and centralized RAW/Archive/Image extension metadata into `SupportedExtensions.h` using constexpr list concatenation.
  - Devirtualized metadata probes and fast-path thumbnail checkers using allocation-free string views.
- **DPI-Aware Gallery Hotspots (#144)**:
  - Scaled hover triggers and thumbnail buffer caches dynamically with `g_uiScale`.

### 🐛 Bug Fixes & Decoders
- **PSD/PSB Transparency Rendering (#214)**:
  - Fixed color noise and incorrect background bleeding in alpha-blended composite PSD layers by enforcing premultiplied alpha math.
  - Resolved UI locks caused by extreme aspect ratios in large PSB canvas decodes.
  - Added zero-alpha RGB fallback heuristics to determine layer transparency.
- **Gallery Stutter & Freeze Fixes (#201)**:
  - Replaced floating-point timers in slideshow filmstrip autoscrolling with system uptime (`GetTickCount`) to prevent autoscroll freezing during main thread idle.
- **Metadata & ICC Profile Integrity (#144, #35601b9)**:
  - Extended ICC metadata parsing for modern multi-language strings (`mluc`/`text`).
  - Prevented WIC fallback decoders from overriding native AVIF/JXL/RAW bit-depth reports.
  - Fixed JXL embedded profile extraction and normalized metadata suffix detections.
- **Windows System Integration (#202, #209)**:
  - Enforced Unicode Win32 APIs across sub-process spawns and resolved taskbar title truncation.
  - Fixed IME shortcut stealing issues and restored rename dialog layout.
- **CI Pipelines**:
  - Implemented Ninja generator and configured vcpkg cache directories for Windows CI runner.

## [6.8.0] - The Dynamic Island, Filmstrip Evolution & Footprint Shrink
**Release Date**: 2026-06-14

### ✨ Features & UX
- **Floating 'Dynamic Island' Window Controls (#199)**:
  - Redesigned top-right window controls into a floating capsule pill inspired by macOS styling, featuring soft glow hover effects.
  - Reduced caption buttons size to optimize screen real estate and geometry layouts.
- **Top-Hover Filmstrip Gallery**:
  - Implemented top-hover filmstrip gallery mode with comprehensive UX refinements.
  - Added custom settings to choose trigger modes (Hover, Pinned, Disabled) via ComboBox.
  - Implemented smooth auto-centering scroll animations for the active thumbnail in the filmstrip.
  - Fixed visual gaps and zoom anchor offsets when the gallery is pinned.
  - Restored horizontal auto-scrolling and resolved cropped selection borders.
- **Dual-Mode Slideshow (#198)**:
  - Integrated Slideshow with two modes: Normal Fullscreen and Picasa-style Spotlight mode (dimming background with soft blur).
- **Responsive Toolbar Layout (#194)**:
  - Dynamically hides toolbar buttons based on window dimensions and active display modes.
- **Window Resize Magnetic Snap (#90)**:
  - Implemented 100% magnetic snapping to screen edges during window border resizing.
- **Animation Playback & Seek Scrubbing**:
  - Implemented asynchronous, debounced animation seeking for zero-latency frame scrubbing on the timeline.
  - Fixed frame counts and distortion issues on large GIF seeking (#197).
- **Custom Keyboard Shortcuts & Rebinding**:
  - Implemented fully customizable hotkeys support. Users can rebind all core actions and shortcuts directly in the Settings menu.
- **Settings & Mapping Adjustments**:
  - Localized restore buttons, optimized default hotkeys, and mapped multi-function mouse side-buttons (#191).
  - Added setting to always sort archive directories by name in ascending order, fixing boundary navigation (#193).

### ⚡ Performance & Architecture
- **Binary Footprint Compression (Size Optimization)**:
  - Eliminated C++ stream dependencies (`<iostream>`, etc.) saving ~18.5 KB in binary size.
  - Consolidated localization string tables to eliminate template code duplication, saving 10.5 KB.
  - Compressed static vector icon coordinates to `int16_t` format, reducing binary size by 54 KB.
  - Re-architected `FileNavigator`, devirtualized controllers, and replaced `std::function` callbacks with lightweight C-style function pointers.
- **Core Refactoring**:
  - Decoupled and extracted `CompareController`, `DialogController`, `ZoomAnimation`, and `AppContext`.
  - Integrated `ColorMath` and resolved Clang 22 feature detection and test compilation issues.
  - Resolved `PaneContext` callback leaks and reset logic in `main.cpp`.
  - Removed `/MERGE:.rdata=.text` from Release-LTO configuration to fix minidump debugging symbols.

### 🐛 Bug Fixes & Decoders
- **Memory & Crash Fixes**:
  - Implemented Hybrid Memory Allocation Strategy to optimize Tile and HeavyLane logic.
  - Resolved memory access violation crashes during rapid image switching.
  - Updated `unrar-mini` submodule for v6.2.11 compatibility.
- **HDR & File Pipelines**:
  - Fixed HDR metadata propagation loss in virtual/archive memory decode pipelines.
  - Fixed missing context flags in `LoadToFrameFromMemory` that prevented HDR float decodes from archive files.
- **Format Rendering Fixes**:
  - Resolved transparent shadow rendering issues in WebP/AVIF and image distortion in JXL (#195).

## [6.2.10] - The Ultimate Pipeline, Archive Evolution & Watcher System
**Release Date**: 2026-06-01

### ✨ Features & UX
- **Robust Directory Auto-Scanning (#192)**:
  - Added a dedicated background directory watcher thread using `FindFirstChangeNotificationW` to monitor file system changes in real-time.
  - Implemented a 300ms debounce loop to handle event storms (e.g. rapid file saving or copying) smoothly.
  - Ensured thread-safe index reconciliation on the main thread to prevent UI locks or rendering glitches during hot-reloading.
- **Comic & Archive VFS (#186)**:
  - Introduced a high-performance Data-Oriented Design (DOD) Virtual File System (VFS) for instant scanning and zero disk-unpacking of `.zip`, `.rar`, `.cbz`, and `.cbr` files.
  - Integrated custom `unrar-mini` static library for ultra-fast, thread-safe memory stream extraction.
  - Added **Comic Dual Page Mode** which automatically stitches adjacent pages in comic archives with smart dynamic scaling and multi-language toolbar tooltips.
  - Full gallery thumbnail and navigation support for virtualized VFS archive files.
- **Draggable EXIF Info Panel (#179)**:
  - Completely re-engineered the EXIF metadata info panel overlay. It is now fully draggable and supports window boundary restrictions.
  - Added coordinate persistence to remember the custom panel position across application restarts.
- **Overlay (Tracing) Mode**:
  - Implemented a semi-transparent Window Overlay (Tracing Mode) utilizing DirectComposition node opacity control.
  - Enabled **Mouse Click-Through** (`WM_EX_TRANSPARENT`) support, allowing digital artists to overlay references on top of drawing canvases.
  - **Tracing Shortcuts**: Press `Ctrl + Shift + O` to toggle Tracing Mode, `Alt + Up/Down Arrow` to adjust overlay transparency, and `Shift + Esc` to exit mouse click-through.
- **Soft-Proof Comparison Optimization**:
  - Automatically triggers a side-by-side comparison of the active image before and after soft-proofing (with/without the target ICC profile applied) when entering Compare Mode under active soft-proofing.
- **Color Gamut Warning**:
  - ICC-accurate gamut warning overlay utilizing a high-precision 65x65x65 3D LUT and D50-XYZ analytical backends.
  - Integrated 1-second debounce algorithm to guarantee zero impact on rapid image switching performance.
- **Startup & Placement Stability (#123, #176)**:
  - Enhanced window positioning engine to remember and restore exact window position, fullscreen state, and maximized state on startup.
  - Fixed issues where initial resize commands could overwrite user-specified window placement.

### 🌈 HDR & Color Pipeline (#131)
- **HLG OETF & OOTF Corrections**:
  - Corrected HLG inverse OETF math and applied CPU-side OOTF system gamma (1.2) for vastly improved luminance accuracy and visual fidelity.
  - Optimized GPU-side HLG calculation with branchless vectorization in shaders, enhancing rendering throughput.
- **Advanced Color Exposure Routing**:
  - Aligned HDR output exposure with Microsoft scRGB semantics (absolute HDR at gain 1.0, SDR/relative HDR scaled by `SdrWhiteLevelInNits / 80.0` as per Microsoft Advanced Color guidelines).
  - Implemented smart tone-map passthrough (spline bypass) when the content peak completely fits within the display peak to avoid unnecessary curve compression and GPU overhead.
- **High-Precision 64bpp FP16 Pipeline**: Deeply refactored the entire HDR loading and composition pipeline to utilize 64bpp FP16 half-floats and GPU-accelerated matrix transforms.
- **PQ Spline Tone-Mapping**: Ported a libplacebo-style Spline tone-mapper into PQ space for more consistent peak luminance rendering.
- **Highlight Desaturation & BT.2408**: Applied standard-aware exposure gain routing and high-dynamic gamut compression to reduce clipping and washed-out highlights.
- **Highway SIMD Peak Scanning**: Expanded peak luminance estimation scanning to support FP16/U16 formats using Google Highway vector instructions.
- **Advanced JXL & AVIF HDR**:
  - Switched libjxl decoding output to half-floats to fully resolve HDR display bugs.
  - Resolved AVIF color desaturation and decode latency by pre-computing static EOTF Look-Up Tables (LUTs).
- **Reinhard Extended Perceptual Mapping**: Upgraded HDR perceptual mapping to Reinhard Extended with customizable Reinhard anchor parameter sliders in Settings.

### ⚡ Performance & Infrastructure
- **GeekGlass Context Menu Optimization**:
  - Skipped `GeekGlass` D2D effect initialization on the DWM acrylic context menu, completely avoiding large WARP JIT memory allocations and eliminating rendering hiccups.
- **Dependency & Code Quality Updates**:
  - Updated `stb_image.h` dependency to `v2.30`.
  - Fixed security CodeQL overflow warnings in `ImageLoader.cpp`.
- **Toolchain Migration (#177)**:
  - Migrated completely from legacy MSVC `.sln`/`.vcxproj` to `CMake + Ninja + vcpkg`.
  - Switched from MSVC compiler to **Clang-cl** with Full **LTO** (Link-Time Optimization) and zero-exception static binary packaging, reducing binary footprint while accelerating performance.
  - Created a custom `x64-windows-static-clang` triplet for a fully static, standalone build environment.
- **Instruction Set Expansion**: Added custom Google Highway SIMD dispatch matrices for **AVX-512 (AVX3)** and emerging **AVX10.2** vector lanes.
- **Memory Arena Refactoring**: Built a specialized **Memory Engine Arena** and custom **ArchiveVFS pool** to prevent heap fragmentation during heavy prefetching.
- **Event-Driven UI Fluidity**: Implemented a robust `PostMessage` event driver to run gallery thumbnail animations smoothly without blocking the main UI thread.
- **Fast-Lane Boot (#172)**: Re-engineered startup sequences with event-driven window showing to achieve near-instantaneous boot times.

*Note: Press **F1** at any time to open the interactive help panel and view shortcuts or new operations.*

## [5.3.0] - The Vector & Interaction Evolution
**Release Date**: 2026-04-23

### ✨ Features
- **Full UI Vectorization**: Migrated all UI icons (Toolbar, Context Menu, Window Controls) to the high-performance **GeekIcon** vector engine. Removed all legacy font dependencies for pixel-perfect, hardware-accelerated rendering.
- **Windows Integration (#168)**: Added native support for registering QuickView as a default photo viewer in Windows Settings.
- **Animation UX (#167)**:
  - Added **Animated Frame Counter** to the playback scrubber (e.g., "5 / 20").
  - Refined scrubber as a modern "capsule" style.
  - Improved toolbar auto-hide logic with precision hit-testing.
- **Interaction Refinement**:
  - **Hand Cursor Panning (#160)**: Added hand cursor support for intuitive image dragging.
  - **Thumb Wheel Support (#156)**: Full support for horizontal and vertical mouse thumb wheels.
  - **3-State Zoom Cycle**: Refined double-click and zoom hotkeys (Fit -> 100% -> Restore).
  - **Edge Navigation Hand Cursor (#144)**: Improved visual feedback for edge navigation.
- **WinGet Submission (#130)**: Added automated CI workflow for WinGet package management.

### 🎨 Visuals & Theme
- **Unified Rounded Corners**: Centralized "Rounded Corners" toggle in the Theme tab, now applied to both the main window and context menus.
- **OSD Shadow Sync (#144)**: Synchronized OSD shadow intensity with global theme settings and fixed visual glitches when disabled.
- **Portable Mode UI (#168)**: Improved clarity for portable mode settings and cleanup behavior.

### ⚡ Performance & HDR
- **HDR Peak Luminance Handling (#131)**: Initial implementation to prioritize WinRT/DXGI hardware detection over ICC metadata to address "washed out" colors on some HDR monitors (Experimental).
- **SDR Tone-Mapping**: Updated shaders for color rendering on non-HDR displays.

### 🐛 Bug Fixes
- **Ghost Image Cleanup**: Resolved residual thumbnail artifacts during Titan mode transitions.
- **Window Lock Stability**: Fixed Z-order and expansion logic conflicts during image navigation.
- **HiDPI Polish**: Fixed cursor flickering and layout artifacts on high-resolution displays.
- **Overlay Expansion (#142)**: Unified overlay window resizing logic for empty states.




## [5.2.3] - Unified Memory Decoding
**Release Date**: 2026-04-17

### 🛠 Improvements
- **Unified Decoding Pipeline**: Refactored `ImageLoader` to enforce native buffer codec checks, eliminating redundant WIC fallbacks.
- **Format Support**: Added case-insensitive WebP detection for the Titan engine.
- **CMYK Fidelity**: Improved high-fidelity CMS handling for CMYK JPEGs by routing them to the specialized file path loader.
- **Cleanup**: Resolved compiler warnings in memory loading lambdas and tightened `TileTypes` definitions.


## [5.2.2] - Emergency Fix Release
**Release Date**: 2026-04-17

### ⚡ Performance
- **Animation Fast-Path (#145)**: Implemented high-performance zero-copy scanning for APNG (acTL chunk) and GIF (multi-frame descriptors) to ensure static images bypass animation loops.
- **Titan Stability Optimization**: Implemented `ImageID` active-locking in `HeavyLanePool` to prevent prefetch tasks from triggering destructive resource resets.
- **Pipeline Consolidation**: Unified decoding paths into `LoadBufferUnified`, eliminating redundant memory allocations.

### 🐛 Bug Fixes
- **Security & AV (#149)**: Resolved Microsoft Defender false positives by refactoring registration logic with O(1) INI-based validation and idle-deferred registry I/O.
- **Titan UI Regression**: Fixed an issue where the context menu appeared empty when the prefetch system was active for large images.
- **WebP Animation Fix**: Resolved a regression where heavy animated WebP files (MMF path) failed to initialize the animator.
- **Startup Deadlock**: Fixed a race condition in `ImageEngine` that could cause hangs when starting the application with a massive image.
- **Prefetch Trigger**: Replaced legacy fixed timers with a robust 500ms continuous idle detection mechanism for smoother transitions.

## [5.2.1] - The Animation & Personalization Update
**Release Date**: 2026-04-15

### ✨ Features
- **Comprehensive Animation Engine (#92)**:
  - High-performance, multi-threaded decoding for `.gif`, `.webp`, `.apng`, and `.avifs`.
  - Introduced **Frame Inspector** mode: Pause animations and step frame-by-frame (`Alt + Left/Right`).
- **Personalized Theme System (#129)**:
  - New Theme Settings page with **Dark**, **Light**, and **System Sync** modes.
  - Granular control over **Accent Colors** and **Text Colors**.
  - **Ambient Dimmer**: Innovative background dimming logic for distraction-free viewing.
- **Professional Debug Tools**:
  - Implemented **Dirty Rect** visualization for animations, allowing designers to see precisely what regions are refreshing.
- **Geek Context Menu Overhaul**:
  - Refactored right-click menu architecture for faster indexing and cleaner layout.
- **Interaction Evolution (#132, #129)**:
  - Added professional **Vertical Drag Zoom** (Right Mouse Button).

### ⚡ Performance
- **JXL Pipeline Optimization (#137)**: Optimized memory-mapped file reuse and thread local storage management in JPEG XL decoding.

### 🐛 Bug Fixes
- **HDR Fidelity (#131)**: Fixed "washed out" colors on HDR monitors by implementing a robust 16-bit float scRGB color path.
- **Decoding Stability (#137)**: Fixed a regression in the JXL decoder causing memory accumulation during fast scrolling.
- **Visual Accuracy (#127)**: Resolved sub-pixel blurring issues on 1080p displays for native 1:1 image scales.
- **UI Logic**: Fixed `SettingsOverlay` focus stealing and Z-order issues with modal dialogs.
- **Navigation**: Resolved edge navigation clicking dead-zones on high-DPI monitors.

### 🤝 Acknowledgments
- **@SpaceInMe**: For the sharp-eye bug report on 1080p display blurring.
- **@1kari-s**: For the suggestion and implementation of the vertical drag-to-zoom logic.


## [5.0.0] - The Advanced Color & Architecture Update
**Release Date**: 2026-04-05

### ✨ Features
- **Google Highway SIMD**: Modernized core architecture using Google Highway SIMD abstraction.
  - Expanded hardware support (SSE4, AVX2, AVX-512, NEON).
  - Native **ARM64 (Windows on ARM)** support with optimized image processing.
- **Advanced HDR Pipeline**:
  - Professional-grade **Ultra HDR (Gain Map)** GPU composition pipeline.
  - Full **32-bit float scRGB linear** pipeline for maximum precision and color fidelity.
  - Hardware-accelerated HDR decoding for HEIF/AVIF via native WIC.
- **HDR Info Panel**:
  - Integrated real-time peak luminance estimation (SIMD-accelerated).
  - Detailed "HDR Pro" metadata parsing for EXR, JXL, WDP, and RAW.
- **GPU-driven CMS & Soft Proofing**:
  - Unified hardware-accelerated CMS for all rendering paths.
  - Global **Soft Proofing** feature using Direct2D dual-node CMS.
  - Support for Adobe RGB (1998), Grayscale, and ICC v4 Compact profiles.
- **Navigation & Sorting (#118)**:
  - Implemented advanced natural/custom sorting and cross-folder loop navigation.
  - Decoupled 'Loop' and 'Traverse Subfolders' into independent toggles.
- **UI/UX**:
  - Modernized toolbar icons for comparison and gallery modes.
  - Added interactive tooltips for complex settings.

### ⚡ Performance
- **SIMD Optimized Ops**: Re-engineered core rendering operators with Highway for consistent 5x-10x speedups across architectures.
- **HeavyLanePool**: Optimized worker lane scheduling and resource recycling.

### 🐛 Bug Fixes
- **Stability**: Fixed HeavyLanePool starvation deadlock during rapid navigation (#85).
- **Layout**: Fixed window resizing logic (center-based expansion) and Info Panel constraints (#88).
- **Formats**: Fixed SVG dimension parsing for complex viewports (#87).
- **HDR**: Fixed AVIF HDR gain map decoding crash (#124).
- **Interaction**: Fixed window resize direction after manual rotation during zoom (#91).
- **UI**: Fixed settings menu text overflow and button alignment issues (#89).
- **Core**: Fixed persistent zoom/pan state loss when switching color spaces or RAW mode.

### 🤝 Acknowledgments
- **@Dimmitrius**: For the comprehensive optimization of the Russian translation.
- **@hortiSquash**: For continuous bug reporting and UX feedback.


## [4.2.5] - Comparison & Precision Master
**Release Date**: 2026-03-22

### ✨ Features
- **Compare Mode**: Full implementation featuring:
  - Synchronized zoom, pan, and rotation between dual panes.
  - RGB visual envelope and dual-curve histograms.
  - Interactive HUD with Lite/Full modes and 'C' shortcut.
  - Compare metrics for Entropy, Sharpness, and File Info (Winner labels).
  - Smart transparency for Compare divider and edge navigation guards.
- **Gallery Improvements**: Added context menu for thumbnails (Compare Mode / New Window).
- **Navigation**: Map Home/End to first/last image, PgUp/PgDn to prev/next.
- **UI Indicators**: Added zoom edge indicators for better viewport orientation.
- **Window Management**: 
  - Refined Window Lock logic with detailed configurability in Settings.
  - Implemented drag-to-exit fullscreen and unified double-click zoom logic.
- **Rendering**: Added smart interpolation algorithm with automatic Pixel Art mode detection.

### ⚡ Performance
- **SIMD JXL**: Optimized pixel swizzling in JXL decoders using SIMD.
- **SVG Engine**: Optimized interactive SVG viewport redraws and string replacement performance.

### 🛠 Improvements
- **HUD**: Enhanced OSD messages and layout padding for localized text.
- **Settings**: Support for scrollbar and improved segment button width consistency.
- **Orientation**: Unified zoom and rotation coordinate systems for better stability.

### 🐛 Bug Fixes
- **Thumbnails**: Fixed EXR thumbnail blinking and cache exhaustion issues.
- **Interaction**: Fixed edge navigation overlapping with HUD/Settings and hover interaction areas.
- **Scaling**: Resolved zoom anchor behavior issues (#25, #40) and resize flicker.
- **Build**: Fixed compilation errors related to `AdjustWindowToImage` and `LockWindowSize`.

### 🤝 Acknowledgments
- **Community Support**: **@hortiSquash** for providing critical testing assistance and bug reports throughout the development of this major update.


## [4.0.5] - Precision & RAW Stability Fix
**Release Date**: 2026-03-13

### 🐛 Bug Fixes
- **Titan Aspect Ratio**: Fixed a critical bug where images Viewed in Titan mode would report incorrect aspect ratios when re-viewed from cache (srcWidth/srcHeight persistence).
- **RAW Orientation**: Resolved an issue where RAW files would lose their EXIF orientation when hitting the image cache or during pre-decoding (Propagated `exifOrientation` through heavy lane).
- **RAW Stability**: Fixed a double-free crash that occurred when the embedded JPEG preview extraction failed for certain RAW files.

### ✨ UX Improvements
- **Temporary RAW Toggle**: The "RAW" button in the toolbar now only affects the current viewing session. It no longer modifies the global system default, ensuring settings revert to user preference on restart or navigation.
- **Rendering**: Refined bitmap surface upgrades and texture promotion logic to eliminate micro-flicker during high-quality LOD transitions.
- **Feedback**: Added "(Temporary)" tag to RAW toggle OSD messages for clearer state communication.


## [4.0.2] - Performance & Precision Refinement
**Release Date**: 2026-03-10

### ✨ Features & UX
- **Smart Zoom Toggle**: Implemented a 3-state toggle (Initial -> Fit Screen -> 100%) for intuitive scaling control.
- **Window Management**: Fixed "creeping" window bug on systems with top taskbars (#26).
- **HUD Gallery**: Resolved thumbnail desync issues after image deletion (#21).
- **Settings**: Support for dragging the Settings Window and fixed combobox resizing metrics.

### ⚡ Performance & Titan
- **Titan Optimization**: Improved tile triggering logic by removing threshold quantization.
- **Wait Cursor**: Eliminated unnecessary OS wait cursor during prefetch operations.
- **UI Performance**: Fixed progress bar rendering overhead and eliminated exit stutter when using `Esc`.

### 🐛 Bug Fixes
- **SVG Engine**: Fixed random disappearance of SVG nodes during dynamic scaling.
- **Format Support**: Removed unsupported `.raw` format to prevent navigation lag and decoding failures.
- **Layout**: Refined font sizes and spacing for improved system consistency.

## [4.0.0] - The Titan Engine Update
**Release Date**: 2026-03-06

### 🚀 Major Architecture: "Titan System"
- **Gigapixel Tiling (Titan Tile)**: Introduced the "Titan System," a dynamic tiling engine for ultra-massive imagery, capable of loading images previously blocked by memory limits. 
- **Single-Decode-Then-Slice**: Drastically reduces peak memory usage on massive images by slicing decoded bounds natively into chunks.
- **Smart Pull Architecture**: Only renders and decodes map-regions actually visible on screen (Map First & Touch-Up Prefetch).
- **Direct-to-MMF Decode**: Utilizes Memory Mapped Files for zero-copy streaming of massive cache components.
- **Dynamic HeavyLanePool**: Dynamically scales worker concurrency based on system IO and CPU throttling limits.

### ✨ New Features & Formats
-   **Native JPEG XL (JXL)**: Complete libjxl integration with multi-threaded, parallel tile runner decoders.
-   **Pro Formats**: Added full support for Large Document Format (PSB) and instantaneous PSD preview extraction.
-   **Always Fullscreen Mode**: Added options to automatically start in fullscreen (Off / Large Only / All) with intelligent auto-exit policies.
-   **Gallery Acceleration**: Integrated Windows Shell caching (Explorer cache) into the Gallery mode, delivering near-instant 0-latency thumbnails for thousands of files.
-   **PerMonitorV2 DPI**: Re-engineered the UI with explicit D2D UI scaling, granular UI scale presets (100%-250%), and better multi-monitor mixed DPI handling.

### ⚡ Performance & Core
-   **SIMD Acceleration**: Optimized `ResizeBilinear` using AVX2/AVX-512 unrolled 4-pixel paths. Native high-quality downscaling for AVIF and Ultra-HD LOD0 regions.
-   **Async GC (Phase 5)**: Complete implementation of asynchronous garbage collection for tile pools to eliminate UI stuttering on massive context switches.
-   **Coordinate Topology**: Refactored DirectComposition coordinate system to a "Center-to-Center Topology" solving edge-smearing and tile gaps.

### 🐛 Bug Fixes
-   **SVG Engine**: Fixed SVG CSS transparency bugs and regex-based crashes on extremely massive SVG nodes.
-   **Threading**: Fixed multiple race condition crashes with Titan tiles, DC stage swizzle races, and rapid-switching access violations.
-   **Window/OS**: Fixed issue where launching new instances wouldn't focus the window correctly (fixed using `AttachThreadInput`).
-   **Image Scaling**: Prevented image stretching anomalies and window jumps during "Phase 1" metadata peeking events.

## [3.2.5] - Precision & Expansion Update
**Release Date**: 2026-01-26

### ✨ New Features
-   **Span Displays**: Added multi-monitor spanning support (Video Wall mode).
-   **Rename Dialog**: Replaced system dialog with native Direct2D dark-themed input.
-   **Help Overlay**: Added global `F1` shortcut overlay.
-   **Visual Customization**: Added toggle for Window Rounded Corners.
-   **System**: Added AVX2 CPU instruction set detection.

### 💎 Precision & Interaction
-   **Text Truncation**: Implemented **Binary Search** algorithm for pixel-perfect filename shortening in Info Panel/Dialogs.
-   **Smart Double-Click**: Added context-aware double-click: Auto-Fits in Windowed mode, Exits in Fullscreen mode.
-   **100% Zoom Fix**: Resolved scaling inaccuracies to ensure true 1-to-1 pixel rendering for all image sizes.
-   **Auto-Hide**: Fixed `WM_MOUSELEAVE` logic to ensure UI elements hide 100% reliably on fast exit.
-   **Zoom Experience**: Added Zoom Damping and Info Panel Zoom display.
-   **Navigation**: Improved navigation arrow visibility logic and animation speed.

### 🛠 Core & Architecture
-   **Window Controls**: Unified Min/Max/Close buttons into `UIRenderer` pipeline.
-   **Zoom Logic**: Refactored and decoupled zoom mechanics from window resizing.
-   **Portable Mode**: Improved state transition logic.

### 🐛 Bug Fixes
-   **RAW Toggle**: Fixed setting persistence.
-   **Gallery**: Fixed 0x0 tooltip dimensions.
-   **DPI Scaling**: Fixed scaling artifacts at unusual factors.
-   **Layout**: Fixed Settings UI back button displacement.

## [3.1.3] - Fullscreen & Interaction Polish
**Release Date**: 2026-01-20

### 🖥️ Fullscreen Experience
- **True Fullscreen**: Replaced legacy "Maximized" fullscreen with exclusive-mode-like "True Fullscreen" (no borders, covers taskbar).
- **Interaction Guards**:
    -   **Edge Lock**: Completely disabled window edge resizing and cursor changes while in fullscreen.
    -   **Drag Lock**: Prevented accidental window dragging (`WM_LBUTTONDOWN`) in fullscreen.
    -   **Zoom Lock**: Fixed window resizing/jumping when zooming via mouse wheel in fullscreen.
- **Intuitive Exits**:
    -   **Double-Click**: Double-clicking anywhere on the background (or image, if configured) now exits fullscreen.
    -   **Maximize Button**: Clicking the specialized Maximize button in the hover controls now reliably exits fullscreen.

### 🐛 Bug Fixes
- **Toolbar Pinning**: Fixed an issue where the toolbar pin button state (and visual icon) would not update immediately upon clicking.
- **Settings Refresh**: Fixed "Lock Toolbar" setting toggle not applying in real-time.


All notable changes to QuickView will be documented in this file.


## [3.1.0] - The Global Vision Update
**Release Date**: 2026-01-18

### ✨ New Features
- **Localization**: Added support for 6 key languages: Chinese (Simplified/Traditional), Japanese, Russian, German, and Spanish.
- **Resources**: Added proper Application Icon and Version Info resources.

### 🛠 Refactoring & Improvements
- **Rotation Engine**: Complete rewrite of the rotation logic using Direct2D transforms, fixing multiple state-desync bugs.
- **UI Cleanliness**: Removed redundant filename OSD display; users should rely on the Info Panel.
- **Zoom Architecture**: Unified zoom and rotation coordinate systems.

### 🐛 Bug Fixes
- **Critical Stability**: Fixed application hang (Use-After-Free) when clicking "Reset All Settings".
- **File Associations**: Fixed registry logic to ensure QuickView appears correctly in "Open With" menu.
- **Rotation**: Fixed issue where images would get stuck in a rotated state or double-rotate.
- **Rendering**: Fixed pan jitter and OSD positioning in non-English locales.

---

## [3.0.4] - The Quantum Flow Update
**Release Date**: 2026-01-16

### ⚡ Core Architecture: "Quantum Flow"
- **Unified Scheduling & Decoding (Quantum Flow)**: Introduced a "Fast/Slow Dual-Channel" architecture (`FastLane` + `HeavyLanePool`) that isolates instant interactions from heavy decoding tasks.
- **N+1 Hot-Spare Architecture**: Implemented a "Capped N+1" threading model where standby threads are kept warm for immediate response, maximizing CPU throughput without over-subscription.
- **Deep Cancellation**: Granular "On-Demand" cancellation logic allowed for heavy formats (JXL/RAW/WebP), ensuring stale tasks (e.g., during rapid scrolling) are instantly terminated to save power.
- **Direct D2D Passthrough**: Established a "Zero-Copy" pipeline where decoded `RawImageFrame` buffers are uploaded directly to GPU memory, bypassing GDI/GDI+ entirely.

### 🎨 Visual & Rendering Refactor
- **DirectComposition (Game-Grade Rendering)**: Completely abandoned the legacy SwapChain/GDI model in favor of a `DirectComposition` Visual tree.
    - **Visual Ping-Pong**: Implemented a double-buffered Visual architecture for tear-free, artifact-free crossfades.
    - **IDCompositionScaleTransform**: Hardware-accelerated high-precision zooming and panning.
- **Native SVG Engine**: Replaced `nanosvg` with **Direct2D Native SVG** rendering.
    - **Capabilities**: Supports complex SVG filters, gradients, and CSS transparency.
    - **2-Stage Lossless Scaling**: Vector-based re-rasterization during deep zoom for infinite sharpness.
    - *(Requirement: Windows 10 Creators Update 1703 or later)*.

### 💾 Memory & Resource Management
- **Arena Dynamic Allocation**: Switched to a **TripleArena** strategy using Polymorphic Memory Resources (PMR). Memory is pre-allocated and recycled (Bucket Strategy) to eliminate heap fragmentation.
- **Smart Directional Prefetch**:
    - **Auto-Tuning**: Automatically selects `Eco`, `Balanced`, or `Performance` prefetch strategies based on detected system RAM.
    - **Manual Override**: Full user control over cache behavior.
    - **Smart Skip**: Prevents "OOM" in Eco mode by intelligently skipping tasks that exceed the cache budget.

### 🧩 Infrastructure & Metadata
- **Metadata Architecture Refactor**: Decoupled "Fast Header Peeking" (for instant layout) from "Async Rich Metadata" parsing (Exif/IPTC/XMP), solving UI blocking issues.
- **Debug HUD**: Added a real-time "Matrix" overlay (`F12`) visualizing the topology of the cache, worker lane status, and frame timings.


---

## [2.1.0] - Total Control
**Release Date**: 2025-12-27

### 🚀 Major Features
-   **Configuration Overhaul**: Complete unlocking of engine settings via new Settings UI.
    -   **Input Mapping**: Customizable Mouse actions (Middle Click, Wheel, Side Buttons) and separation of Drag/Pan logic.
    -   **Viewport**: Professional background options (Black, White, Grid, Custom) and Smart Layouts (Always on Top, Auto-Hide).
    -   **Portable Mode**: Toggle between the global User Directory or the Local Program Folder to make QuickView truly portable..
    -   **Image Control**: Options for Force RAW Decode and Transparency Tuning.
-   **Native Auto-Update System**:
    -   **Zero-Interruption**: Silent background detection and download.
    -   **Install on Exit**: Instant application on close.

### ⚡ Performance
-   **Multi-Threaded JXL**: Rewrote JPEG XL decoder to use parallel runners, delivering 5x-10x faster decoding for high-res images.

### 🐛 Bug Fixes
-   **Stability**: Fixed potential race condition when rapid-switching large images.
-   **Layout**: Fixed sidebar clipping on small windows with intelligent constraint adaptation.

---

## [2.0 Preview] - The Rebirth

### 🚀 Brand New Architecture (Total Rewrite)
This major release marks a complete departure from the legacy JPEGView codebase. **QuickView 2.0** is built from scratch to be the fastest, most modern image viewer for Windows.
-   **Direct2D Rendering**: GPU-accelerated rendering pipeline for silky smooth zooming and panning (60fps+).
-   **Modern C++**: Utilizing modern C++ standards, RAII, and smart pointers for robust stability.

### ⚡ Performance Engine
-   **Dual-Lane Scheduling**: Revolutionary "Fast/Slow" queue system ensures the UI never freezes, even when processing 200MB+ Raw files.
-   **TurboJPEG integration**: SIMD-optimized JPEG decoding.
-   **Google Wuffs**: State-of-the-art secure and fast decoding for PNG and GIF.
-   **libwebp**: Multithreaded WebP decoding.
-   **Instant Preview**: Direct extraction of embedded JPEGs from RAW (ARW, CR2, DNG, etc.), HEIC, and PSD files for instant viewing.

### ✨ New Features
#### Immersive Thumbnail Gallery ("T" Key)
-   **Virtualization**: Handle folders with 10,000+ images effortlessly.
-   **Smart Caching**: Dual-Layer (RAM + VRAM) cache with strict 200MB limit.
-   **Hover Info**: Instant inspection of file dimensions and size by hovering over thumbnails.

#### Smart Context Actions
-   **Auto Format Fix**: Detects mismatched extensions (e.g., PNG saved as .jpg) via Magic Bytes and repairs them with one click.
-   **Enhanced Copy**: Quick copy for File Path and Image Content.

### 🐛 Known Limitations (Preview)
-   **Memory Safety**: Cache hard limit set to 200MB.
-   **Resolution Limit**: Images larger than 16384x16384 (268 MP) are currently skipped to prevent OOM.

---

## [Legacy Versions]

### Added
- **Chrome-style Floating Buttons**:
  - Added floating Minimize/Restore/Close buttons that appear when hovering near the top of the window
  - Works in both Fullscreen and Borderless Windowed modes
  - Provides a modern, browser-like experience for window management

### Fixed
- **Fullscreen Interaction**:
  - Fixed an issue where the window could be dragged in Fullscreen mode
  - Fixed missing top buttons in Fullscreen mode due to incorrect position calculation

### Added (v1.0.1)
- **Narrow Border Mode**: Configurable thin border (width and color) that appears only in borderless windowed mode
  - Settings: `NarrowBorderWidth` (0-100, default 2) and `NarrowBorderColor` (RGB, default 128 128 128)
  - Draws after all UI elements for clear visibility
  - Automatically disabled in fullscreen mode

### Changed
- **Configuration File Renamed**: `JPEGView.ini` → `QuickView.ini`
  - User config location: `%AppData%\Roaming\JPEGView\QuickView.ini`
  - Global config location: `<EXE path>\QuickView.ini`
  
- **Improved Zoom Display**:
  - Removed duplicate zoom percentage from filename area
  - Enhanced bottom-right zoom display with semi-transparent background using AlphaBlend
  - Better readability with 60% opacity background

- **Smart Fullscreen Exit**:
  - Double-click on background (not on image) to exit fullscreen mode
  - Double-click on image retains original behavior
  - More intuitive user interaction

### Fixed
- **Window Dragging**: Added ability to drag window when image fits the window size
  - Previously only worked when image was larger than window
  - Now works in both scenarios for consistent behavior
  - Fixed issue where left-click dragging was disabled in borderless mode

- **Zoom Functionality**:
  - Fixed broken zoom with mouse wheel and keyboard shortcuts
  - Fixed window resizing not triggering when zooming ("Fit Window to Image")
  - Restored "Fit Window to Image" context menu toggle functionality

- **Startup Stability**:
  - Fixed crash on startup due to uninitialized pointer
  - Fixed Access Violation related to const-correctness in settings provider

- **Code Cleanup**: Removed legacy "JPEGView" comments and updated to "QuickView"

### Technical
- Updated all internal references from JPEGView to QuickView
- Improved codebase maintainability
- Updated INI template (QuickView.ini.tpl) with new settings

---

## Previous Versions

Based on JPEGView-Static fork, which itself is based on sylikc's JPEGView fork of the original JPEGView by David Kleiner.
