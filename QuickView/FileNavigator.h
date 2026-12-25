#pragma once
#include "pch.h"
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <filesystem>
#include <algorithm>
#include <cwctype>
#include <functional>
#include <memory>
#include <Shlwapi.h>   // for StrCmpLogicalW
#include "EditState.h" // for g_runtime
#include "exif.h"      // for easyexif
#include "SupportedExtensions.h" // Unified supported extensions

#pragma comment(lib, "Shlwapi.lib")

// [Directory Watcher] Custom window message posted when background scan completes
constexpr UINT WM_NAVIGATOR_DIR_CHANGED = WM_APP + 50;

// [ImageID Architecture] Stable content-based unique identifier
using ImageID = size_t;  // 64-bit path hash

// Helper: Compute normalized path hash (case-insensitive for Windows)
inline ImageID ComputePathHash(const std::wstring& path) {
    std::wstring normalized = path;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), ::towlower);
    return std::hash<std::wstring>{}(normalized);
}

class FileNavigator {
public:
    // [RAW+JPEG Pairing] A RAW hidden behind its same-name rendered sibling
    struct PairedRaw {
        std::wstring path;
        uintmax_t size = 0;
        ImageID id = 0;
    };

    // Background scan result (produced by watcher thread, consumed by main thread)
    struct DirectoryScanResult {
        std::wstring dir;  // 扫描时的目录，用于丢弃过期结果
        std::vector<std::wstring> files;
        std::vector<uintmax_t> sizes;
        std::vector<ImageID> ids;
        std::unordered_map<ImageID, PairedRaw> pairedRaws;
        // [渐进扫描] true = 分批枚举的中间快照（前缀稳定），false = 最终完整结果
        bool partial = false;
        // [可取消扫描] true = 枚举中途被更新的导航/停监视请求打断，结果不完整，
        // 调用方必须丢弃而不是换入
        bool aborted = false;
    };

    FileNavigator() = default;
    ~FileNavigator() { StopPairVerification(true); StopInitialScan(); StopDirectoryWatcher(); }
    FileNavigator(const FileNavigator&) = delete;
    FileNavigator& operator=(const FileNavigator&) = delete;

    void Initialize(const std::wstring& currentPath, HWND hwnd = nullptr);

    std::wstring Next(bool loop = true);
    std::wstring Previous(bool loop = true);
    std::wstring First();
    std::wstring Last();
    
    inline bool HitEnd() const { return m_hitEnd; }

    std::wstring GetCrossFolderMessage();
    std::wstring PeekNext() const;
    std::wstring PeekPrevious() const;
    void Refresh();
    
    // Status info
    inline size_t Count() const { return m_files.size(); }
    inline int Index() const { return m_currentIndex; }
    // 当前监视的目录（未打开目录时为空）。用于判断目录是否真的切换了。
    inline const std::wstring& GetWatchedDir() const { return m_watchedDir; }
    void SetIndex(int index);

    // Random Access (For Gallery Virtualization)
    const std::wstring& GetFile(int index) const;
    std::wstring GetResolvedPath(const std::wstring& requestedPath) const;
    int FindIndex(const std::wstring& path) const;

    inline const std::vector<std::wstring>& GetAllFiles() const { return m_files; }

    inline uintmax_t GetFileSize(int index) const {
        if (index < 0 || index >= (int)m_sizes.size()) return 0;
        return m_sizes[index];
    }
    
    // [ImageID] Get stable hash ID for image at index
    inline ImageID GetImageID(int index) const {
        if (index < 0 || index >= (int)m_ids.size()) return 0;
        return m_ids[index];
    }
    
    // [ImageID] Get hash ID for current image
    inline ImageID GetCurrentImageID() const {
        return GetImageID(m_currentIndex);
    }
    
    // [ImageID] Compute hash from path (for external use)
    static ImageID PathToImageID(const std::wstring& path) {
        return ComputePathHash(path);
    }

    // [RAW+JPEG Pairing] "+CR3"-style label for a hidden RAW (its uppercase
    // extension) — shared by the gallery badge, window title and info panel.
    static std::wstring PairedRawLabel(const PairedRaw& raw) {
        std::wstring_view ext = QuickView::ExtensionOf(raw.path);
        if (!ext.empty()) ext.remove_prefix(1); // drop the dot
        std::wstring label = L"+";
        for (wchar_t c : ext) label += (wchar_t)std::towupper(c);
        return label;
    }

    // [RAW+JPEG Pairing] Query the RAW hidden behind a rendered file (by the
    // rendered file's ImageID); nullptr if that file has no hidden RAW.
    inline const PairedRaw* GetPairedRaw(ImageID renderedId) const {
        auto it = m_pairedRaws.find(renderedId);
        return it == m_pairedRaws.end() ? nullptr : &it->second;
    }
    inline bool HasPairedRaw(ImageID renderedId) const {
        return m_pairedRaws.find(renderedId) != m_pairedRaws.end();
    }
    inline size_t PairedRawCount() const { return m_pairedRaws.size(); }


    // [Directory Watcher] Apply pending scan result from background thread (main thread only)
    void ApplyPendingScanResult();
    void StopInitialScan();
    void ScanWorkerLoop();

    // [RAW+JPEG Pairing] Re-list the watched directory synchronously and apply
    // the result (main thread only) -- used when the pairing setting toggles,
    // so the open folder folds/unfolds without waiting for a watcher event.
    // No-op for archives and when no folder is open.
    void RescanDirectory();

    // Shared sort comparator for Entry vectors (used by Initialize and PerformDirectoryScan)
    struct SortEntry {
        std::wstring p;
        uintmax_t s;
        std::filesystem::file_time_type m;
        std::wstring t; // type (extension)
        std::string exifDate; // EXIF DateTaken
        // Path hash, filled by the scanner so the comparator and the id list
        // never re-normalize/re-hash a path per comparison.
        ImageID id = 0;
    };

    // [Explorer 顺序缓存] Explorer 窗口里的显示顺序（ImageID -> 视图序号）
    using ExplorerOrder = std::unordered_map<ImageID, size_t>;

    // 同一个目录 + 同一个文件数时复用上次查询结果。每文件一次的
    // IFolderView::Item(i) 是跨进程调用，几千文件的目录实测 3.5 秒/次。
    static std::shared_ptr<const ExplorerOrder>
    ExplorerOrderForDir(const std::wstring& dir, size_t fileCount);

    // explorerOrder 由调用方在一次扫描开始时取一份并传给所有渐进快照与最终
    // 排序（传 nullptr = 自己按 dirPath 查缓存）
    static void SortEntries(std::vector<SortEntry>& entries, int sortOrder, bool sortDesc,
                            const std::wstring& dirPath = L"",
                            std::shared_ptr<const ExplorerOrder> explorerOrder = nullptr);
    static std::unordered_map<ImageID, size_t> GetExplorerWindowFileOrder(const std::wstring& targetDir);

    // [RAW+JPEG Pairing] Fold same-name RAW + rendered pairs: strict 1:1 per
    // stem (exactly one RAW and exactly one whitelisted rendered still), the
    // RAW entry is removed and recorded in outPairedRaws keyed by the rendered
    // file's ImageID. Pairs whose rendered ImageID is in skipRendered (capture
    // times verified as mismatching) are left unfolded. Shared by Initialize
    // and PerformDirectoryScan; pure on its inputs so it is unit-testable.
    static void ApplyRawJpegPairing(std::vector<SortEntry>& entries,
                                    std::unordered_map<ImageID, PairedRaw>& outPairedRaws,
                                    const std::unordered_set<ImageID>* skipRendered = nullptr);

    // [RAW+JPEG Pairing] Parse an EXIF "YYYY:MM:DD HH:MM:SS" timestamp to a
    // local-time epoch value (the same convention LibRaw uses); 0 = unparsable.
    static int64_t ParseExifDateTime(const std::string& exifDateTime);

    // STRICT verification: a pair holds only when both capture times were
    // read successfully AND are exactly equal (one shutter actuation writes
    // the identical DateTimeOriginal into both files). An unreadable side
    // fails verification too -- a same-name file without a readable capture
    // time is likely not the camera's rendered output of this shot.
    static bool PairVerificationFails(int64_t rendered, int64_t raw) {
        return rendered == 0 || raw == 0 || rendered != raw;
    }

    // [RAW+JPEG Pairing] Capture-time reader for everything easyexif (JPEG
    // only) cannot parse: RAW via LibRaw, HEIF etc. via WIC. Injected at
    // startup because the unit-test binary links FileNavigator without
    // LibRaw/WIC. Returns 0 when unavailable.
    using CaptureTimeFallbackReader = int64_t (*)(const wchar_t* path);
    static void SetCaptureTimeFallbackReader(CaptureTimeFallbackReader reader) { s_captureTimeFallback = reader; }

private:
    static std::vector<std::wstring> GetSortedSiblings(const std::filesystem::path& parentDir);
    std::wstring FindAdjacentFolderImage(bool next);

    // [Directory Watcher] Background directory monitoring
    // isCancelled 每 256 个目录项检查一次；返回 true 时提前结束并把 aborted 置位，
    // 避免过期扫描把网络盘枚举跑到完（几千文件可达数秒）而拖住下一次导航。
    DirectoryScanResult PerformDirectoryScan(const std::wstring& dir,
                                             const std::function<bool()>& isCancelled = nullptr);
    // [渐进扫描] 把已枚举部分排序成部分快照投递给 UI（WM_NAVIGATOR_DIR_CHANGED
    // 的 wParam=1），让当前文件 ±20 邻居在枚举完成前就能显示。entries 就地排序
    // （调用方每次都整体重排，拷贝一份 wstring 列表没有意义）
    void PostPartialScanResult(const std::wstring& dir,
                               std::vector<SortEntry>& entries,
                               std::shared_ptr<const ExplorerOrder> explorerOrder);
    void WatcherThreadProc();
    void StartDirectoryWatcher(const std::wstring& dirPath);
    void StopDirectoryWatcher();

    // [RAW+JPEG Pairing] Asynchronous capture-time verification of the folded
    // pairs. Confirmed mismatches go into m_verifyUnpaired and a rescan is
    // handed to the main thread through the directory-watcher channel.
    void StartPairVerification();
    void StopPairVerification(bool forceSync = false);

    // Data Members
    std::vector<std::wstring> m_files;
    std::vector<uintmax_t> m_sizes;
    std::vector<ImageID> m_ids;  // [ImageID] Precomputed path hashes
    std::unordered_map<ImageID, int> m_idToIndex; // O(1) lookup for FindIndex
    void RebuildIndexMap();
    // [RAW+JPEG Pairing] Hidden RAWs keyed by their rendered sibling's ImageID
    std::unordered_map<ImageID, PairedRaw> m_pairedRaws;

    // [RAW+JPEG Pairing] Capture-time verification state. Sets are keyed by
    // the rendered file's ImageID and guarded by m_verifyMutex; they belong to
    // m_verifyDir and reset when the browsed folder changes.
    std::thread m_verifyThread;
    std::mutex m_verifyMutex;
    std::unordered_set<ImageID> m_verifyDone;      // checked (match or mismatch)
    std::unordered_set<ImageID> m_verifyUnpaired;  // confirmed mismatch: never fold
    std::wstring m_verifyDir;
    std::atomic<uint32_t> m_verifyGeneration{ 0 }; // cancels superseded runs
    inline static CaptureTimeFallbackReader s_captureTimeFallback = nullptr;
    int m_currentIndex = -1;
    bool m_hitEnd = false;
    std::wstring m_crossFolderMessage;

    // [Directory Watcher] Background monitoring state
    HWND m_hwnd = nullptr;
    std::wstring m_watchedDir;
    HANDLE m_hCancelEvent = nullptr;
    std::thread m_watcherThread;
    // [异步目录扫描] Initialize 只建立快速状态，全量扫描放常驻工作线程，
    // 完成后经 WM_NAVIGATOR_DIR_CHANGED → ApplyPendingScanResult 换入。
    // 常驻线程避免快速导航时 join 在途扫描再次卡住 UI。
    std::thread m_scanWorker;
    std::mutex m_scanWorkMutex;
    std::condition_variable m_scanWorkCv;
    bool m_scanWorkPending = false;
    bool m_scanWorkerStop = false;
    std::wstring m_scanDir;                       // 待扫描目录（m_scanWorkMutex 保护）
    std::atomic<uint32_t> m_scanGeneration{ 0 };  // 每次导航递增，用于丢弃过期结果
    std::mutex m_scanResultMutex;
    std::optional<DirectoryScanResult> m_pendingScanResult;
};
