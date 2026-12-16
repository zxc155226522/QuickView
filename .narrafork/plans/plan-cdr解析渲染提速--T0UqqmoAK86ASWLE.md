# Implementation Plan, Task List and Thought in Chinese

## 目标与现状
评估并在有实测收益时，用 CDRCraft 的直接解析/视口渲染优化 QuickView 的 CDR 打开与高质量首帧速度。当前 [cdr_time.log](cdr_time.log#L1-L10) 记录到一份大 CDR 的 libcdr 解析约 15.5 秒、原始 SVG 约 933 MB，另有 PNG 转换和 resvg 首帧光栅化成本；JXG 样例的 headless 日志也显示解析约 19 秒、原始 SVG 约 154 MB。现有路径在 [QuickView/ImageLoader.cpp](QuickView/ImageLoader.cpp#L13480-L13540) 中先由 `RVNGSVGDrawingGenerator` 生成 SVG，再经过 [QuickView/ImageLoader.cpp](QuickView/ImageLoader.cpp#L12795-L12910) 的 data-URI 转换。CDRCraft 则以 `tracedraw-cdr::open_bytes` 得到 `tracedraw_core::Document`，再由 `tracedraw-render::render_page` 用 tiny-skia CPU 渲染视口；其 [预览对照示例](https://github.com/PajermanPy/cdrcraft/blob/main/apps/tracedraw-cli/examples/cdr_preview_check.rs) 会把结果与 CDR 内嵌预览比较。

CDRCraft 不是可直接链接的 C++ 渲染 DLL：它是 Rust 编辑器工程中的 crate，尚无稳定 C ABI；其 CDR 文档称 reader 为 best-effort，存在包络、B 样条、混合及部分透明效果的假设/缺失，仓库也标注为 alpha。因此先做隔离基准，不直接替换当前渲染路径。渲染 crate 是 CPU tiny-skia，切换 rasterizer 本身不保证更快；希望验证的收益主要是避开超大 SVG 生成、转换与多份中间缓冲。

## 文件目录索引
- 临时基准克隆目录 `out/build/CdrValidation/cdrcraft-src/` — 在构建目录内验证 CDRCraft，不纳入 QuickView 源码或提交。
- 若基准通过，新增 `third_party/cdrcraft_bridge/Cargo.toml` 与 `third_party/cdrcraft_bridge/src/lib.rs` — 把 Rust 文档解析与 viewport raster 包装为窄 C ABI。
- 若基准通过，新增 `QuickView/CdrCraftRenderer.h` 与 `QuickView/CdrCraftRenderer.cpp` — C++ RAII 句柄、页面/视口调用及结果错误处理。
- 若基准通过，修改 [CMakeLists.txt](CMakeLists.txt#L333-L377) — 通过 junction 下的 Cargo 构建 bridge，并复用现有 Rust 静态库链接模式。
- 若基准通过，修改 [QuickView/ImageResource.h](QuickView/ImageResource.h#L33-L120) — 持有已解析 CDR 文档句柄，供换页、缩放和平移重复渲染。
- 若基准通过，修改 [QuickView/ImageLoader.cpp](QuickView/ImageLoader.cpp#L13430-L13540) — 优先尝试直接解析；失败或明确不支持时回退现有 libcdr/resvg。
- 若基准通过，修改 [QuickView/main.cpp](QuickView/main.cpp#L5979-L6091) — 将 CDR 文档的首屏和后续视口请求交给后台 renderer，并保留现有 source/stale-result 校验。
- 若基准通过，新增 `tests/CdrCraftRendererTests.cpp` 并更新 [CMakeLists.txt](CMakeLists.txt#L382-L388) — 检查视口坐标、页面切换、错误回退与渲染结果。

## 实施步骤
1. **固定可重复基线**：对 [_samples/JXG71649烫画打版(1).cdr](_samples/JXG71649烫画打版(1).cdr) 与 [_cdr_samples_basics/03.cdr](_cdr_samples_basics/03.cdr) 记录当前 `libcdrParse`、SVG 字节数、转换、首个高质量视口耗时和输出尺寸；区分已有快速嵌入预览与最终高质量画面，不把预览时间误当完整打开时间。
2. **隔离运行 CDRCraft 对照**：在 `out/build/CdrValidation/cdrcraft-src/` 临时获取并固定 CDRCraft 当前 commit；用其 `tracedraw-cdr`/`tracedraw-render` 在目标窗口尺寸渲染相同页面，分别计时解析与首视口 raster，并使用 `cdr_preview_check` 思路检查页面边界、画布外内容、图片、文字和预览差异。临时源码/产物不进入 QuickView 工作区。
3. **设置集成门槛**：只有当目标样例的“解析到首个高质量视口”至少比当前路径快 20%，且 JXG 与基础样例没有明显裁切、错位或关键内容丢失，才进入生产接入；同时记录峰值内存和 ParseReport 未识别/近似特性。未达门槛则不引入 Rust bridge，依据阶段计时继续优化当前路径。
4. **通过门槛后做可回退桥接**：用 Rust C ABI 提供 `open(bytes) -> opaque document`、`render(page, viewport, output buffer)`、`close(handle)`；Rust 侧捕获 panic 并返回错误码，禁止异常/裸指针跨越 ABI。C++ 用 RAII 管理 handle，在已有后台线程按可见 viewport 请求 tiny-skia raster；对解析失败、警告涉及的关键不支持特性或结果校验失败，回退到现有 libcdr/resvg 路径。首阶段保留开关，确认稳定后再决定默认启用。
5. **验证再部署**：在独立构建目录通过 `E:\qv_build_tmp` junction 构建和运行 CTest；在 JXG、基础 CDR、负 viewBox/画布外样例上比较输出、首视口延迟、换页/缩放行为和内存。只做 headless 冒烟，不启动 GUI、不触碰注册表；只有隔离构建及 CLI 冒烟通过，才考虑后续部署。

## 预期效果
若 CDRCraft 基准通过，QuickView 可避免把 CDR 展开成超大 SVG 字符串，再用异步 viewport raster 复用解析后的文档模型；目标是降低大型 CDR 到首个高质量视口的等待与峰值内存，同时不牺牲普通 CDR 的几何正确性。若其 CPU renderer 或不完整特性使速度/保真度不达标，则保留现有后端，不做高风险替换。

## Notable points
- 当前工作区已有前一轮 QuickView 修改、`third_party/vcpkg` 状态及其他未跟踪文件；本轮只接触上列范围，不清理/暂存既有内容，也不自动创建 Git 提交。
- 上一轮验证发现旧 `Release-NoLTO` 缓存重配会触发 vcpkg ABI 重建；本轮复用隔离 `CdrValidation` 及已安装依赖，避免再次操作注册中的 Release-LTO 产物。
- CDRCraft 的 license 为 MIT OR Apache-2.0，若 vendor/链接需保留许可与 attribution；代码覆盖范围按其文档中的已知近似与缺失项逐项核实，不把“能解析”视为“几何等同 CorelDRAW”。