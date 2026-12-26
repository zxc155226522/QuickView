#pragma once
#include "ImageTypes.h"        // [Direct D2D] RawImageFrame
#include "TileMemoryManager.h" // [Titan]
#include "TileTypes.h"         // [Titan] RegionRect
#include "pch.h"
#include <cstdint>
#include <memory_resource>
#include <mutex>
#include <stop_token>
#include <vector>
#include <optional>
#include <string>
#include <string_view>
#include <cwchar>
#include <type_traits>

namespace QuickView {
namespace Codec {
struct DecodeContext;
struct DecodeResult;
} // namespace Codec

// [CDR Fix] Upscale SVG stroke-width attributes so thin strokes remain visible
// when an SVG with a large viewBox is scaled down to fit the viewport.
// scale = fitScale (target / viewBox); minVisiblePx = minimum on-screen stroke width (px).
bool QvUpscaleSvgStrokeWidths(std::string &svgXml, float minVisiblePx, float scale);

// [resvg] Rasterize an in-memory SVG (xml) to a straight BGRA8888 buffer,
// scaling the SVG's natural size by `zoom`. Optional out params return the
// natural size and the actual rendered size. Replaces the D2D
// ID2D1SvgDocument path (which only supports a SVG subset and drops
// <image>/filters/clips, causing blank main view for CDR/AI that embed
// bitmaps). whiteBg composites over white; loadFonts loads system fonts
// (only needed for the main view, not cheap thumbnails).
HRESULT QvRasterizeSvgResvg(const std::vector<uint8_t> &xml, float zoom,
                            std::vector<uint8_t> &outBgra, bool whiteBg,
                            bool loadFonts = false, uint32_t *outNaturalW = nullptr,
                            uint32_t *outNaturalH = nullptr,                             uint32_t *outW = nullptr,
                            uint32_t *outH = nullptr);

// [Export] Decode any supported file to a PNG on disk.
// includeOutsidePage expands the SVG viewBox to the full content bbox so
// elements drawn outside the Corel page rectangle are not clipped.
HRESULT ExportToPng(LPCWSTR inPath, LPCWSTR outPath, int maxDim = 0,
                    bool whiteBg = true, bool includeOutsidePage = true,
                    int targetLongSide = 0);

// [Export] Decode a file to a true vector SVG on disk. For CDR/CMX/SVG the
// in-memory processed SVG (cropped/style-inlined/outside-page-expanded, same
// as the main view) is written as UTF-8. Raster formats fall back to a 1:1
// SVG wrapper is NOT done here; only vector sources are meaningful, so for a
// non-SVG frame this returns E_FAIL.
HRESULT ExportToSvg(LPCWSTR inPath, LPCWSTR outPath);

// Render an SVG frame to BGRA. Expands the viewBox to include content outside
// the declared page rectangle. When targetW/targetH (>0) are given, the SVG is
// rasterized to roughly that pixel size (allowing upscaling, zoom > 1) so the
// preview can match display resolution; otherwise it fits to maxDim (default 8192).
HRESULT QvRasterizeSvgFrameToBgra(const RawImageFrame::SvgData &svgData,
                                  std::vector<uint8_t> &outBgra,
                                  uint32_t &outW, uint32_t &outH,
                                  bool whiteBg = true,
                                  bool includeOutsidePage = true,
                                  int maxDim = 8192,
                                  int targetW = 0,
                                  int targetH = 0);

// [Viewport raster] Render ONLY the given rect (SVG user units) of the SVG at
// targetW x targetH output pixels. Used for huge CDR canvases: panning/zooming
// renders just the visible region at screen resolution, so out-of-page layouts
// many times the page size stay sharp without whole-canvas memory caps.
HRESULT QvRasterizeSvgResvgViewport(const std::vector<uint8_t> &xml,
                                    double viewX, double viewY,
                                    double viewW, double viewH,
                                    int targetW, int targetH,
                                    std::vector<uint8_t> &outBgra,
                                    bool whiteBg = true,
                                    bool loadFonts = true,
                                    uint32_t *outW = nullptr,
                                    uint32_t *outH = nullptr);

// ============================================================================
// [Async Resvg] Async SVG rasterization controller for CDR/CMX zoom
// ============================================================================
// Rasterizes SVG on a background thread to avoid blocking the UI thread
// during zoom/pan. Results are delivered via PostMessage to the main window.
// While rasterization is in progress, the old bitmap is kept on screen
// (stretched by DComp) — preventing the white-screen-on-zoom bug.
// ============================================================================


// WM_APP message ID used by the async rasterizer to notify the main window.
// Main window handles this in WndProc to apply the rasterized result.
inline constexpr UINT WM_APP_ASYNC_RASTERIZE = WM_APP + 26;

struct AsyncRasterizeRequest {
    // Shared SVG source (no per-submit copy — CDR pages can be >100MB).
    std::shared_ptr<const RawImageFrame::SvgData> svgSrc;
    // Legacy whole-canvas mode (viewW == 0): rasterize the entire canvas at
    // `zoom` — output size = SVG size * zoom, clamped by the resvg caps.
    float zoom = 1.0f;
    // [Viewport raster] viewW/viewH > 0: rasterize ONLY this rect (SVG user
    // units) into a targetW x targetH bitmap. This is how huge CDR canvases
    // (out-of-page layouts, bbox many times the page) stay sharp at any zoom:
    // only what is on screen is rendered, at screen resolution, never hitting
    // the whole-canvas 16384px/512MB caps.
    double viewX = 0.0;
    double viewY = 0.0;
    double viewW = 0.0;
    double viewH = 0.0;
    int targetW = 0;
    int targetH = 0;
    bool whiteBg = true;           // Composite over white background
    bool isPrefetch = false;       // Low-priority surrounding area prefetch (preempted by urgent viewport requests)
    uint64_t requestId = 0;        // Unique ID for deduplication
    HWND notifyWindow = nullptr;   // Window to PostMessage results to
};

struct AsyncRasterizeResult {
    uint64_t requestId = 0;
    HRESULT status = E_FAIL;
    std::vector<uint8_t> bgra;      // Rasterized BGRA pixels
    uint32_t width = 0;
    uint32_t height = 0;
    // [Viewport raster] The crop rect (SVG units) actually rendered, so the
    // consumer can record it on the resource for placement and coverage checks.
    double viewX = 0.0;
    double viewY = 0.0;
    double viewW = 0.0;
    double viewH = 0.0;
    // [Stale Guard] 产生本结果的数据源。落地时与当前资源比对，防止换图/换页后
    // 旧源的裁剪位图污染新资源（跨源结果一律丢弃）。
    std::shared_ptr<const RawImageFrame::SvgData> svgSrc;
    bool isPrefetch = false;
};

class AsyncRasterizer {
public:
    static AsyncRasterizer& Instance();

    // Submit a rasterization request. If a request with the same requestId
    // is already pending, it is replaced. Returns the requestId.
    // Thread-safe. Call from main thread.
    uint64_t Submit(AsyncRasterizeRequest&& req);

    // Cancel any pending request. Thread-safe.
    void Cancel() noexcept;

    // Check if a request is currently in progress.
    bool IsBusy() const noexcept;

    // Take the latest completed result (if any). Returns false if no result.
    // Thread-safe. Call from main thread.
    bool TakeResult(AsyncRasterizeResult& out);

private:
    AsyncRasterizer();
    ~AsyncRasterizer();
    AsyncRasterizer(const AsyncRasterizer&) = delete;
    AsyncRasterizer& operator=(const AsyncRasterizer&) = delete;

    void WorkerMain() noexcept;

    std::thread m_worker;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::optional<AsyncRasterizeRequest> m_pendingRequest;
    std::optional<AsyncRasterizeResult> m_latestResult;
    // [Viewport raster] Keep the parsed tree's source alive so allocator address
    // reuse cannot make a different SVG look identical. Worker-thread only.
    struct resvg_render_tree* m_cachedTree = nullptr;
    std::shared_ptr<const RawImageFrame::SvgData> m_cachedTreeSource;
    uint64_t m_nextRequestId = 0;
    bool m_stopping = false;
    std::atomic<bool> m_busy{false};
};

} // namespace QuickView

// [CDR/CMX] Forward declaration — defined after CImageLoader below.
struct CdrPageData;

/// <summary>
/// Image Loader
/// Uses WIC to load image files
/// </summary>
class CImageLoader {
public:
  CImageLoader() = default;
  ~CImageLoader() = default;

  /// <summary>
  /// Initialize loader
  /// </summary>
  HRESULT Initialize(IWICImagingFactory *wicFactory);

  // [v4.0] Infrastructure: Atomic Cancellation Predicate
  using CancelPredicate = QuickView::SimplePredicate;

  // --- Metadata Structure ---
  struct ImageMetadata {
    std::wstring Make;
    std::wstring Model;
    std::wstring Lens;
    std::wstring ISO;             // e.g. "ISO 100"
    std::wstring Aperture;        // e.g. "f/2.8"
    std::wstring Shutter;         // e.g. "1/500s"
    std::wstring Focal;           // e.g. "50mm"
    std::wstring Focal35mm;       // e.g. "75mm" (35mm equivalent)
    std::wstring ExposureBias;    // e.g. "+0.3 EV"
    std::wstring Flash;           // New: Flash status
    std::wstring WhiteBalance;    // [v5.5] Auto/Manual
    std::wstring MeteringMode;    // [v5.5] Pattern/Spot/etc.
    std::wstring ExposureProgram; // [v5.5] Aperture Priority/Manual/etc.
    std::wstring Date;            // EXIF Date or File Date fallback
    std::wstring Software;        // New: Software/Firmware

    UINT Width = 0;
    UINT Height = 0;
    double DpiX = 96.0;         // [v10.5] Embedded Physical Resolution
    double DpiY = 96.0;
    bool hasAlpha = true;       // [Titan Perf] Alpha mode for Zero-Blend
    UINT64 FileSize = 0;
    std::wstring Format;        // e.g. "JPEG", "RAW (ARW)"
    std::wstring FormatDetails; // e.g. "4:2:0", "10-bit", "Lossy"
    std::wstring ColorSpace;    // e.g. "sRGB", "Display P3", "Adobe RGB"
    std::wstring SourcePath;    // New: Original file path

    // [v5.3] EXIF Orientation (1-8, 1=Normal)
    int ExifOrientation = 1;

    // Decoder Info
    std::wstring LoaderName; // e.g. "TurboJPEG", "libavif"
    DWORD LoadTimeMs = 0;    // Load time in milliseconds

    // [Phase 18] Embedded Profile Flag
    std::optional<bool> HasEmbeddedColorProfile;

    // GPS
    bool HasGPS = false;
    double Latitude = 0.0;
    double Longitude = 0.0;
    double Altitude = 0.0; // New: Altitude

    // [v5.3] Split Strategy: True if Aux data (EXIF strings) is loaded
    bool IsFullMetadataLoaded = false;

    // [v5.3] File Timestamps (for Sorting/Details)
    FILETIME CreationTime = {};
    FILETIME LastWriteTime = {};

    // True if this image was decoded from a RAW file using the 'Full Decode'
    // logic
    bool IsRawFullDecode = false;

    // [PDF/AI] Total page count for multi-page documents (0 = single page or N/A)
    uint32_t pageCount = 0;

    // Histogram (256 bins)
    std::vector<uint32_t> HistR;
    std::vector<uint32_t> HistG;
    std::vector<uint32_t> HistB;
    std::vector<uint32_t> HistL; // Luminance
    float HistMapRange = 1.0f;   // Linear SDR multiplier mapped to 255 bin

    // Compare Metrics
    double Sharpness = 0.0; // Laplacian variance
    double Entropy = 0.0;   // Shannon entropy
    bool HasSharpness = false;
    bool HasEntropy = false;

    // [CMS] Unified pixel workspace description
    QuickView::PixelColorInfo colorInfo;
    std::pmr::vector<uint8_t> iccProfileData; // [CMS] Extracted raw ICC payload
    QuickView::HdrStaticMetadata hdrMetadata;

    // [v10.0] Measured Peak Statistics (Full Frame SIMD Scan)
    float MeasuredPeakNits = -1.0f; // -1 = Not measured yet

    bool IsEmpty() const {
      return Make.empty() && Model.empty() && ISO.empty() && Date.empty();
    }

    std::wstring GetCompactString() const {
      std::wstring s;
      if (!Make.empty())
        s += Make + L" ";
      if (!Model.empty())
        s += Model;
      if (!Focal.empty())
        s += (s.empty() ? L"" : L"  ") + Focal;
      if (!ISO.empty())
        s += (s.empty() ? L"" : L"  ") + (L"ISO " + ISO);
      if (!Aperture.empty())
        s += L"  " + Aperture;
      if (!Shutter.empty())
        s += L"  " + Shutter;
      if (!ExposureBias.empty())
        s += L"  " + ExposureBias;
      return s;
    }

    // [v10.4] Universal Predicate: Returns true if the HRESULT indicates a missing UI/Codec plugin.
    static bool IsWicCodecMissing(HRESULT hr) {
      // 0x88982F50: WINCODEC_ERR_COMPONENTNOTFOUND (Common on Win10/11)
      // 0x80040154: REGDB_E_CLASSNOTREG (Common when stub is present but no impl)
      // 0x88982F03: WINCODEC_ERR_CODECNOTHANDLED (Fallback)
      // 0xC00D5212: MF_E_TOPO_CODEC_NOT_FOUND (Crucial for Win10 HEVC missing)
      return (hr == (HRESULT)0x88982F50) || (hr == (HRESULT)0x80040154) || (hr == (HRESULT)0x88982F03) || (hr == (HRESULT)0xC00D5212);
    }
  };

  // [v6.2] Static Helpers (Defined here to see ImageMetadata)
  static std::wstring ParseICCProfileName(const uint8_t *data, size_t size);

  // [v6.3] Helper to populate FormatDetails string
  static void PopulateFormatDetails(struct ImageMetadata *meta,
                                    const wchar_t *formatName, int bitDepth,
                                    bool isLossless, bool hasAlpha,
                                    bool isAnim);

  // --- NEW: Raw Thumbnail Data (Zero-Copy flow) ---
  struct ThumbData {
    std::vector<uint8_t> pixels; // Raw BGRA (Compatible with PBGRA/BGRX)
    int width;
    int height;
    int stride;
    bool isValid = false;

    // Metadata for Hover
    int origWidth = 0;
    int origHeight = 0;
    uint64_t fileSize = 0;
    bool isBlurry = true; // Phase 6: Fast Pass (false = Clear, true = Blur)
    bool isFailed = false; // [New] Error Placeholder Strategy


    // [v3.2] Debug: Record the actual Loader used
    std::wstring loaderName;

    // [Adaptive Background] Contrast background assistance for transparent images
    bool hasTransparency = false;
    uint32_t adaptiveBgColor = 0; // 0xAARRGGBB, e.g. 0xFF242528 (dark) or 0xFFF5F5F7 (light)
  };

  // --- NEW: PMR-backed Decoded Image (Zero-Copy) ---
  struct DecodedImage {
    std::pmr::vector<uint8_t> pixels; // BGRA/BGRX pixels in PMR memory
    UINT width = 0;
    UINT height = 0;
    UINT stride = 0;
    bool isValid = false;

    DecodedImage() : pixels(std::pmr::get_default_resource()) {}
    explicit DecodedImage(std::pmr::memory_resource *mr) : pixels(mr) {}

    // [v5.4] Metadata
    std::wstring FormatDetails;
    std::pmr::vector<uint8_t> iccProfileData; // [CMS]
  };

  // --- NEW: Pre-flight Check Types (v3.1) ---
  enum class ImageType {
    TypeA_Sprint, // Express Lane: Small files, embedded thumbs
    TypeB_Heavy,  // Main Lane: Large files requiring Fit decode
    Invalid       // Unsupported or corrupt
  };

  // --- NEW: Header Info for Pre-flight Check ---
  struct ImageHeaderInfo {
    std::wstring format; // JPEG/PNG/WEBP/RAW/JXL/AVIF
    int width = 0;
    int height = 0;
    uintmax_t fileSize = 0;
    bool hasEmbeddedThumb = false;
    ImageType type = ImageType::Invalid;

    // [v9.1] Embedded Preview Info for smart RAW dispatch
    int embeddedPreviewWidth = 0;
    int embeddedPreviewHeight = 0;
    bool embeddedPreviewIsJpeg = false;

    int64_t GetPixelCount() const { return (int64_t)width * height; }
    int64_t GetEmbeddedPreviewPixelCount() const {
      return (int64_t)embeddedPreviewWidth * embeddedPreviewHeight;
    }
    // [v3.1] Reverted to 2MB/2.1MP per user request
    bool IsSmall() const {
      return width > 0 && fileSize < 2 * 1024 * 1024 &&
             GetPixelCount() < 2100000;
    }
  };

  // --- Pre-flight Check API ---
  /// <summary>
  /// Fast header peek (reads ~512 bytes) to classify image without full decode.
  /// </summary>
  ImageHeaderInfo PeekHeader(LPCWSTR filePath);

  /// <summary>
  /// Read metadata from file using WIC
  /// </summary>
  HRESULT ReadMetadata(LPCWSTR filePath, ImageMetadata *pMetadata,
                       bool clear = true);

  /// <summary>
  /// Compute Histogram from bitmap (Sparse Sampling supported)
  /// </summary>
  HRESULT ComputeHistogram(IWICBitmapSource *source, ImageMetadata *pMetadata);

  /// <summary>
  /// Compute Histogram from RawImageFrame (for HeavyLanePool pipeline)
  /// </summary>
  static void ComputeHistogramFromFrame(const QuickView::RawImageFrame &frame,
                                        ImageMetadata *pMetadata);

  /// <summary>
  /// Load WIC bitmap from file
  /// </summary>
  HRESULT LoadFromFile(LPCWSTR filePath, IWICBitmapSource **bitmap);

  /// <summary>
  /// Load WIC bitmap from file and force decode to memory
  /// </summary>
  HRESULT LoadToMemory(LPCWSTR filePath, IWICBitmap **ppBitmap,
                       std::wstring *pLoaderName = nullptr,
                       bool forceFullDecode = false,
                       CancelPredicate checkCancel = {}, int targetWidth = 0,
                       int targetHeight = 0);

  /// <summary>
  /// NEW: Load image directly into PMR-backed buffer (Zero-Copy for Heavy Lane)
  /// Support specialized "Decode-to-Scale" based on target dimensions.
  /// </summary>
  HRESULT LoadToMemoryPMR(LPCWSTR filePath, DecodedImage *pOutput,
                          std::pmr::memory_resource *pmr, int targetWidth,
                          int targetHeight, /* 0 for full decode */
                          std::wstring *pLoaderName = nullptr,
                          std::stop_token st = {},
                          CancelPredicate checkCancel = {});

  // [Infinity Engine] Zero-Copy Tile Loader
  // Decodes a region directly from a memory pointer (MMF) into a slab.
  static HRESULT LoadTileFromMemory(
      const uint8_t *sourceData, size_t sourceSize,
      QuickView::RegionRect region, float scale,
      QuickView::RawImageFrame *outFrame,
      QuickView::TileMemoryManager *tileManager, int targetWidth = 0,
      int targetHeight = 0); // [Fix] Explicit Target Size for padding

  // ============================================================================
  // [P15] Format-Agnostic Full Decode from Memory
  // ============================================================================
  // Decodes a full frame from a memory buffer via the unified buffer dispatcher.
  // Output pixels are heap-allocated and owned by outFrame::memoryDeleter.
  static HRESULT FullDecodeFromMemory(const uint8_t *data, size_t size,
                                      QuickView::RawImageFrame *outFrame,
                                      CancelPredicate checkCancel = {});

  // [Direct-to-MMF] Decode directly into caller-provided buffer (MMF view).
  // Zero heap allocation for pixel data — libjxl/Wuffs write directly into MMF.
  // Supported natively: JXL, PNG. Others fall back to FullDecodeFromMemory +
  // memcpy. dcReadyCallback: Optional. Called when progressive DC (1:8) is
  // flushed to MMF.
  //   This allows early tile serving from the blurry DC preview while full
  //   decode continues.
  static HRESULT FullDecodeToMMF(const uint8_t *data, size_t size,
                                 uint8_t *mmfBuf, size_t mmfBufSize, int *outW,
                                 int *outH, int *outStride,
                                 QuickView::SimpleCallback dcReadyCallback = {},
                                 CancelPredicate checkCancel = {});

  // ============================================================================
  // [Direct D2D] Zero-Copy Loading API
  // ============================================================================

  HRESULT LoadImageUnified(LPCWSTR filePath,
                           const QuickView::Codec::DecodeContext &ctx,
                           QuickView::Codec::DecodeResult &result);

  /// <summary>
  /// Load image directly to RawImageFrame (Zero-Copy path for Direct D2D).
  /// This is the primary loading API for the new rendering pipeline.
  /// </summary>
  /// <param name="filePath">Path to image file</param>
  /// <param name="outFrame">Output frame (caller provides, function
  /// fills)</param> <param name="arena">Optional QuantumArena for memory
  /// allocation (nullptr = use new[])</param> <param name="targetWidth">Target
  /// width for scaling (0 = full decode)</param> <param
  /// name="targetHeight">Target height for scaling (0 = full decode)</param>
  /// <param name="pLoaderName">Optional output: name of decoder used</param>
  /// <param name="checkCancel">Optional cancellation predicate</param>
  /// <returns>S_OK on success</returns>
  HRESULT LoadToFrame(LPCWSTR filePath, QuickView::RawImageFrame *outFrame,
                      class QuantumArena *arena = nullptr, int targetWidth = 0,
                      int targetHeight = 0, std::wstring *pLoaderName = nullptr,
                      CancelPredicate checkCancel = {},
                      ImageMetadata *pMetadata = nullptr,
                      bool allowFakeBase = true, bool isTitanMode = false,
                      float targetHdrHeadroomStops = -1.0f);

  // [CDR] Extract the embedded preview bitmap for an instant first paint
  // (seconds vs the 50s+ full libcdr vector parse). Used by FastLane so the
  // main view stops spinning immediately; the full vector frame follows.
  HRESULT LoadCdrEmbeddedPreviewFrame(LPCWSTR filePath,
                                      QuickView::RawImageFrame *outFrame);

  // [PSD/PSB] Extract embedded JPEG preview (8BIM 1036/1033) for instant first paint
  // of massive PSD/PSB files before full/base composite decode completes.
  HRESULT LoadPsdEmbeddedPreviewFrame(const uint8_t *mappedData,
                                      size_t mappedSize, LPCWSTR filePath,
                                      QuickView::RawImageFrame *outFrame);

  // [PSD/PSB] Fast header probe: true when composite uses Raw (0) or RLE (1)
  // compression and supports native zero-copy ROI tile decoding.
  static bool CanDecodePsdRegionNatively(const uint8_t *data, size_t size);

  // [CDR/CMX Page Switch] Render a cached SVG page to a BGRA frame via MuPDF.
  // Called by HandleCdrPageStep for multi-page CDR/CMX navigation.
  // pageData: cached SVG XML + viewBox dimensions.
  // sourcePath: original file path (for metadata/debugging).
  // outFrame: receives a BGRA8888 frame (caller owns pixel memory).
  // ::CdrPageData is forward-declared before this class and defined after.
  static HRESULT RenderCdrCachePageToFrame(const ::CdrPageData& pageData,
                                           const std::wstring& sourcePath,
                                           QuickView::RawImageFrame* outFrame);

  /// <summary>
  /// Load a frame directly from a mapped/in-memory buffer via the unified
  /// buffer dispatcher, with WIC fallback for unsupported formats.
  /// </summary>
  HRESULT LoadToFrameFromMemory(const uint8_t *data, size_t size,
                                QuickView::RawImageFrame *outFrame,
                                class QuantumArena *arena = nullptr,
                                int targetWidth = 0, int targetHeight = 0,
                                std::wstring *pLoaderName = nullptr,
                                ImageMetadata *pMetadata = nullptr,
                                float targetHdrHeadroomStops = -1.0f,
                                CancelPredicate checkCancel = {},
                                bool isTitanMode = false);

  // ============================================================================
  // [Titan Engine] Region Decoding API
  // ============================================================================

  /// <summary>
  /// Load a specific region of the image.
  /// Used by Titan Engine for tile-based decoding.
  /// </summary>
  /// <param name="filePath">Path to image file</param>
  /// <param name="srcRect">Source rectangle in original image
  /// coordinates</param> <param name="scale">Downscale factor (0.5 = half
  /// size, 1.0 = full size)</param> <param name="outFrame">Output frame</param>
  HRESULT LoadRegionToFrame(LPCWSTR filePath, QuickView::RegionRect srcRect,
                            float scale, QuickView::RawImageFrame *outFrame,
                            QuickView::TileMemoryManager *tileManager,
                            class QuantumArena *arena,
                            std::wstring *pLoaderName,
                            CancelPredicate checkCancel, int targetWidth = 0,
                            int targetHeight = 0,
                            const uint8_t *mappedData = nullptr,
                            size_t mappedSize = 0);

  HRESULT LoadRegionGeneric_StrategyB(
      LPCWSTR filePath, QuickView::RegionRect srcRect, float scale,
      QuickView::RawImageFrame *outFrame,
      QuickView::TileMemoryManager *tileManager, class QuantumArena *arena,
      CancelPredicate checkCancel, int targetWidth = 0, int targetHeight = 0);

  HRESULT LoadWebPRegionToFrame(LPCWSTR filePath, QuickView::RegionRect srcRect,
                                float scale, QuickView::RawImageFrame *outFrame,
                                QuickView::TileMemoryManager *tileManager,
                                class QuantumArena *arena,
                                CancelPredicate checkCancel,
                                int targetWidth = 0, int targetHeight = 0,
                                const uint8_t *mappedData = nullptr,
                                size_t mappedSize = 0);

  HRESULT LoadJxlRegionToFrame(LPCWSTR filePath, QuickView::RegionRect srcRect,
                               float scale, QuickView::RawImageFrame *outFrame,
                               QuickView::TileMemoryManager *tileManager,
                               class QuantumArena *arena,
                               CancelPredicate checkCancel, int targetWidth = 0,
                               int targetHeight = 0,
                               const uint8_t *mappedData = nullptr,
                               size_t mappedSize = 0);

  HRESULT LoadJPEG(LPCWSTR filePath, IWICBitmap **ppBitmap); // libjpeg-turbo

  // --- NEW: Fast Image Info (Header-Only Parsing) ---
  struct ImageInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t fileSize = 0;
    std::wstring format; // "JPEG", "PNG", "WebP", "AVIF", "JXL", "RAW", etc.
    std::wstring colorSpace; // Optional: "sRGB", "Display P3", etc.
    int bitDepth = 0;        // Optional: 8, 10, 12, 16
    int channels = 0;        // Optional: 3 (RGB), 4 (RGBA)
    bool hasAlpha = false;
    bool isAnimated = false; // For GIF, WebP, AVIF animations
  };

  /// <summary>
  /// Fast header-only parsing using native decoders (< 5ms for most formats)
  /// Only reads first ~64KB of file, uses format-specific optimized parsers.
  /// </summary>
  HRESULT GetImageInfoFast(LPCWSTR filePath, ImageInfo *pInfo);

  /// <summary>
  /// Get image size without full decode (Legacy, uses WIC)
  /// </summary>
  HRESULT GetImageSize(LPCWSTR filePath, UINT *width, UINT *height);

  /// <summary>
  /// [v6.5 Recursor] Get Embedded Thumbnail/Preview dimensions for RAW files
  /// Used by FastLane to decide if it should reject a huge embedded preview
  /// </summary>
  HRESULT GetEmbeddedPreviewInfo(LPCWSTR filePath, int *width, int *height);

  // Helper: Create WIC bitmap from raw bits
  HRESULT CreateWICBitmapFromMemory(UINT width, UINT height, REFGUID format,
                                    UINT stride, UINT size, BYTE *data,
                                    IWICBitmap **ppBitmap);

  /// <summary>
  /// Creates a WIC Bitmap by DEEP COPYING memory. Safe for cross-thread Arena
  /// usage.
  /// </summary>
  HRESULT CreateWICBitmapCopy(UINT width, UINT height, REFGUID format,
                              UINT stride, UINT size, BYTE *data,
                              IWICBitmap **ppBitmap);

  /// <summary>
  /// Try to load a "Fast Pass" image (Full Decode, Timeout 15ms)
  /// </summary>
  HRESULT LoadFastPass(LPCWSTR filePath, ThumbData *pData);

  // Core Thumbnail API
  // transparentBg: vector formats (SVG/CDR/CMX/PLT/DXF/DWG) render on a
  // transparent background instead of white (used by the shell thumbnail
  // worker; Explorer thumbnails look better unpremultiplied on its own plate).
  // Raster formats (PDF/AI etc.) are always opaque regardless of this flag.
  HRESULT LoadThumbnail(LPCWSTR filePath, int targetSize, ThumbData *pData,
                        bool allowSlow = true, bool transparentBg = false,
                        bool allowShellCache = true);

  // [Adaptive Background] Compute transparency and high-contrast background recommendation
  static uint32_t AnalyzeAdaptiveBackground(const uint8_t *raw, int w, int h, int stride,
                                            bool isRgba = false, bool *outHasTransparency = nullptr);
  static void AnalyzeThumbAdaptiveBackground(ThumbData *pData);

  // [JXL Global Runner] Global thread pool singleton to avoid creation overhead for each decode
  static void *GetJxlRunner();
  // Public Specialized Loaders (needed by helpers)
  static HRESULT LoadThumbJXL_DC(const uint8_t *data, size_t size,
                                 ThumbData *pData,
                                 ImageMetadata *pMetadata = nullptr,
                                 bool allowFakeBase = true);
  static HRESULT LoadThumbAVIF_Proxy(const uint8_t *data, size_t size,
                                     int targetSize, ThumbData *pData,
                                     bool allowSlow = true,
                                     ImageMetadata *pMetadata = nullptr);

  static void ReleaseJxlRunner();

private:
  HRESULT LoadImageUnifiedInternal(LPCWSTR filePath,
                                   const QuickView::Codec::DecodeContext &ctx,
                                   QuickView::Codec::DecodeResult &result);

  // Windows Shell Thumbnail Extractor
  // cacheOnly=true: 仅取 Windows 已缓存的缩略图(SIIGBF_INCACHEONLY)，未缓存返回失败（瞬时、用于加载占位）
  // cacheOnly=false: 缓存未命中时让 Shell 按需生成缩略图（与资源管理器一致，用于画廊）
  HRESULT LoadShellThumbnail(LPCWSTR filePath, int targetSize,
                             ThumbData *pData, bool cacheOnly = true);

  ComPtr<IWICImagingFactory> m_wicFactory;

  // [JXL Global Runner] Static singleton
  static void* s_jxlRunner;
  static std::mutex s_jxlRunnerMutex;

  // Specialized High-Performance Loaders
  HRESULT LoadThumbJPEG(LPCWSTR filePath, int targetSize,
                        ThumbData *pData); // New TurboJPEG Scaled Loader
  HRESULT
  LoadThumbJPEGFromMemory(const uint8_t *pBuf, size_t size, int targetSize,
                          ThumbData *pData); // Helper for in-memory buffers
  HRESULT LoadThumbWebPFromMemory(const uint8_t *pBuf, size_t size,
                                  int targetSize,
                                  ThumbData *pData); // Helper for WebP buffers
  HRESULT LoadThumbImageFromMemoryWIC(const uint8_t *pBuf, size_t size,
                                      int targetSize,
                                      ThumbData *pData); // WIC decode PNG/BMP/JPG
                                                          // to BGRA (forced opaque)

  // [CDR Fallback] libcdr 解析失败/版本未支持时,提取容器内嵌预览成帧兜底,
  // 返回 true 表示 outFrame 已填好(调用方返回 S_OK,加载态得以收场)。
  bool EmitCdrEmbeddedPreviewFrame(const uint8_t *fileData, size_t fileSize,
                                   bool isCdr,
                                   QuickView::RawImageFrame *outFrame,
                                   std::wstring *pLoaderName,
                                   ImageMetadata *pMetadata,
                                   uint32_t pageCount);

  // LoadPNG REMOVED - replaced by LoadPngWuffs
  HRESULT LoadWebP(LPCWSTR filePath, IWICBitmap **ppBitmap, ImageMetadata* pMetadata = nullptr); // libwebp
  HRESULT LoadAVIF(LPCWSTR filePath, IWICBitmap **ppBitmap, ImageMetadata* pMetadata = nullptr); // libavif + dav1d
  HRESULT LoadJXL(LPCWSTR filePath, IWICBitmap **ppBitmap, ImageMetadata* pMetadata = nullptr);  // libjxl
  HRESULT LoadRaw(LPCWSTR filePath, IWICBitmap **ppBitmap, bool forceFullDecode, ImageMetadata* pMetadata = nullptr); // libraw

  // Wuffs (Google's memory-safe decoder) - Ultimate Performance
  // [v4.0] Cancellation Support
  HRESULT LoadPngWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap,
                       CancelPredicate checkCancel = {});
  HRESULT LoadGifWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap,
                       CancelPredicate checkCancel = {});
  HRESULT LoadBmpWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap,
                       CancelPredicate checkCancel = {});
  HRESULT LoadTgaWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap,
                       CancelPredicate checkCancel = {});
  HRESULT LoadWbmpWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap,
                        CancelPredicate checkCancel = {});

  // Stb Image (Legacy/Special Formats: PSD, HDR, PIC, PNM)
  HRESULT LoadStbImage(LPCWSTR filePath, IWICBitmap **ppBitmap,
                       bool floatFormat = false, ImageMetadata* pMetadata = nullptr); // PIC, HDR, PNM, etc.
  // TinyEXR (OpenEXR)
  HRESULT LoadTinyExrImage(LPCWSTR filePath, IWICBitmap **ppBitmap, ImageMetadata* pMetadata = nullptr);

  // NanoSVG (SVG)
  HRESULT LoadSVG(LPCWSTR filePath, IWICBitmap **ppBitmap);

  // libcdr / CDRcraft (CDR/CMX)
  HRESULT LoadCDR(LPCWSTR filePath, QuickView::RawImageFrame *outFrame,
                  std::wstring *pLoaderName = nullptr,
                  CImageLoader::ImageMetadata *pMetadata = nullptr,
                  CancelPredicate checkCancel = {},
                  int targetWidth = 0, int targetHeight = 0);

  // PLT (HPGL) → SVG via VectorLoader
  HRESULT LoadPLT(LPCWSTR filePath, QuickView::RawImageFrame *outFrame,
                  std::wstring *pLoaderName = nullptr,
                  CImageLoader::ImageMetadata *pMetadata = nullptr,
                  CancelPredicate checkCancel = {});

  // DXF (AutoCAD) → SVG via VectorLoader (libdxfrw)
  HRESULT LoadDXF(LPCWSTR filePath, QuickView::RawImageFrame *outFrame,
                  std::wstring *pLoaderName = nullptr,
                  CImageLoader::ImageMetadata *pMetadata = nullptr,
                  CancelPredicate checkCancel = {});

  // DWG (AutoCAD) → SVG via VectorLoader (libdxfrw)
  HRESULT LoadDWG(LPCWSTR filePath, QuickView::RawImageFrame *outFrame,
                  std::wstring *pLoaderName = nullptr,
                  CImageLoader::ImageMetadata *pMetadata = nullptr,
                  CancelPredicate checkCancel = {});

  // NetPBM via Wuffs (PAM, PBM, PGM, PPM)
  HRESULT LoadNetpbmWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap);

  // QOI via Wuffs
  HRESULT LoadQoiWuffs(LPCWSTR filePath, IWICBitmap **ppBitmap);

  // Robust JPEG Thumbnail Helper
  HRESULT LoadThumbJPEG_Robust(LPCWSTR filePath, int targetSize,
                               ThumbData *pData);

  // Custom PCX Decoder
  HRESULT LoadPCX(LPCWSTR filePath, IWICBitmap **ppBitmap);

  // Thumbnail server sets this false so LoadCDR skips the shared global
  // g_cdrPageCache (ImageLoader.cpp:62); lets CDR render on multiple worker
  // threads without locking. Main app keeps it true for page-navigation
  // caching.
  public:
  // Thumbnail server sets this false so LoadCDR skips the shared global
  // g_cdrPageCache (ImageLoader.cpp:62); lets CDR render on multiple worker
  // threads without locking. Main app keeps it true for page-navigation
  // caching.
  bool m_bPopulateCdrCache = true;

  // Thread-local guard so background prefetch threads can suppress touching the
  // active document's global CDR page cache without racing on m_bPopulateCdrCache.
  struct ScopedSkipCdrCache {
    bool prev;
    explicit ScopedSkipCdrCache(bool skip = true) : prev(GetThreadSkipCdrCache()) {
      if (skip) SetThreadSkipCdrCache(true);
    }
    ~ScopedSkipCdrCache() { SetThreadSkipCdrCache(prev); }
    ScopedSkipCdrCache(const ScopedSkipCdrCache&) = delete;
    ScopedSkipCdrCache& operator=(const ScopedSkipCdrCache&) = delete;
  };
  bool ShouldPopulateCdrCache() const noexcept {
    return m_bPopulateCdrCache && !GetThreadSkipCdrCache();
  }
  static bool GetThreadSkipCdrCache() noexcept;
  static void SetThreadSkipCdrCache(bool skip) noexcept;

private:
  // [大文件防卡死] PeekHeader 结果缓存：一次导航中 PeekHeader 会被 UI 线程
  // 多次调用（Titan 判定×2、占位链、DispatchImageLoad、FastLane worker），
  // 而 RAW/TIFF 分支的 GetEmbeddedPreviewInfo(LibRaw open+unpack_thumb) 对大
  // 文件可能秒级阻塞。缓存按 路径+大小+mtime 失效。
  struct PeekCacheEntry {
    std::wstring path;
    uintmax_t fileSize = 0;
    int64_t mtimeTicks = 0;
    ImageHeaderInfo info;
  };
  static constexpr size_t kPeekCacheCapacity = 16;
  mutable std::mutex m_peekCacheMutex;
  mutable std::vector<PeekCacheEntry> m_peekCache; // front = newest
};

// [CDR/CMX Multi-page] Cached SVG page data for multi-page CDR/CMX documents.
// Populated by LoadCDR when the document has more than one page.
struct CdrPageData {
  std::vector<uint8_t> xmlData;  // Processed SVG XML
  float viewBoxX = 0.0f;         // viewBox origin X (may be < 0 after expansion)
  float viewBoxY = 0.0f;         // viewBox origin Y (may be < 0 after expansion)
  float viewBoxW = 0.0f;
  float viewBoxH = 0.0f;
  bool collapsed = false;  // [X7] libcdr v1700 transform gap: rendered content
                           // covers <2% of the page -> embedded-preview fallback
  bool isNativeRaster = false;       // [CDRcraft] Native tiny-skia BGRA frame (no SVG/tiling)
  std::vector<uint8_t> nativeBgra;   // Cached BGRA8888 pixels for this page
  uint32_t nativeWidth = 0;
  uint32_t nativeHeight = 0;
  std::shared_ptr<QuickView::CdrCraftDocHolder> nativeDoc;
};

// Access the global CDR page cache (populated by LoadCDR, consumed by main.cpp)
std::vector<CdrPageData>& GetCdrPageCache();
void ClearCdrPageCache();
// [CDRcraft] On-demand native BGRA rasterization for cached multi-page CDR documents.
bool RenderNativeCdrPage(uint32_t pageIndex, uint32_t maxLongPx,
                         std::vector<uint8_t>& outBgra,
                         uint32_t& outW, uint32_t& outH,
                         const std::shared_ptr<QuickView::CdrCraftDocHolder>& docHolder = nullptr);
bool RenderNativeCdrRegion(const std::shared_ptr<QuickView::CdrCraftDocHolder>& docHolder,
                           uint32_t pageIndex,
                           double u0, double v0, double u1, double v1,
                           uint32_t targetW, uint32_t targetH,
                           std::vector<uint8_t>& outBgra,
                           uint32_t& outW, uint32_t& outH);
bool RenderCdrPageThumbnail(uint32_t pageIndex, uint32_t targetW, uint32_t targetH,
                            std::vector<uint8_t>& outBgra,
                            uint32_t& outW, uint32_t& outH);

// [CDR/CMX] Shared SVG post-processing: crop whitespace, inline styles,
// insert page boundary rect, optionally expand viewBox for out-of-canvas
// content. Called by both LoadCDR and the --cdr-to-pdf CLI tool so the
// PDF output matches what the viewer displays.
// fastMode=true: 只做 data URI 前缀重写(RewriteUnsupportedDataUriPrefixes)
//   + style inlining + 尺寸解析。用于 MuPDF 渲染（MuPDF 靠文件头检测格式，
//   不需要真编码 BMP→PNG）。
// fastMode=false: 完整后处理（CLI 导出用）。
// Input: raw SVG page strings (one per page, from RVNGSVGDrawingGenerator).
// Output: processed CdrPageData entries (one per page).
std::vector<CdrPageData> ProcessCdrSvgPages(
    const std::vector<std::string_view>& rawSvgPages, bool fastMode = false);

namespace QuickView {
namespace Codec {

struct DecodeContext {
  QuickView::AllocatorCallback allocator;
  QuickView::FreeCallback freeFunc;

  QuickView::SimplePredicate checkCancel;
  std::stop_token stopToken;

  int targetWidth = 0;
  int targetHeight = 0;
  PixelFormat format = PixelFormat::BGRA8888;
  bool forcePreview = false;
  // Thumbnail floor: preview picks (sub-IFD / embedded preview) below this
  // max-dimension are rejected so a small image is never stretched to the
  // requested size (blurry). 64 = legacy behavior.
  uint32_t minPreviewSize = 64;
  float targetHdrHeadroomStops = -1.0f;

  std::wstring *pLoaderName = nullptr;
  std::wstring *pFormatDetails = nullptr;

  ::CImageLoader::ImageMetadata *pMetadata = nullptr;

  bool forceRenderFull = false;
  bool allowFakeBase = true;
  bool isTitanMode = false;
  bool preserveFloat = false;

  QuickView::AuxLayerCallback onAuxLayerReady;
};

struct DecodeResult {
  uint8_t *pixels = nullptr;
  int width = 0;
  int height = 0;
  int stride = 0;
  PixelFormat format = PixelFormat::BGRA8888;
  bool success = false;

  ::CImageLoader::ImageMetadata metadata;

  GpuBlendOp blendOp = GpuBlendOp::None;
  std::unique_ptr<AuxLayer> auxLayer;
  GpuShaderPayload shaderPayload;

  std::shared_ptr<QuickView::IAnimationDecoder> animator;
  QuickView::AnimationFrameMeta frameMeta;
};

} // namespace Codec
} // namespace QuickView

