#pragma once
#include "pch.h"
#include "ImageLoader.h"
#include <unordered_map>
#include <list>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <queue>
#include <atomic>

#define WM_THUMB_KEY_READY (WM_USER + 101)

class ThumbnailManager {
public:
    ThumbnailManager();
    ~ThumbnailManager();

    // Singleton-like access if needed, or passed as dependency. 
    // For now, let's assume it's a member of MainWindow.

    // Debug Stats (Removed)


    struct ImageInfo {
        int origWidth;
        int origHeight;
        uint64_t fileSize;
        bool isValid;
        bool isFailed;
    };
    ImageInfo GetImageInfo(size_t imageId);

    void Initialize(HWND hwnd, CImageLoader* pLoader);
    void Shutdown();

    // The main API called by UI (GalleryOverlay)
    // Returns the bitmap if ready (L2 Cache).
    // If not ready, queues a request and returns nullptr.
    // If L1 Cache hit (Raw Data), immediately creates Bitmap (L2) and returns it.
    ComPtr<ID2D1Bitmap> GetThumbnail(size_t imageId, LPCWSTR filePath, ID2D1RenderTarget* pRT);

    // Call this when file list changes completely
    void ClearCache();

    // Release D2D GPU bitmaps (e.g. on device loss) while keeping metadata/L1 intact
    void DiscardDeviceResources();

    // Preload range (Virtualization hints)
    // priorityCenter: index at the center of the current visible viewport
    void UpdateOptimizedPriority(int startIdx, int endIdx, int priorityCenter);

    // Dynamic queue management. Returns true if newly enqueued.
    bool QueueRequest(size_t imageId, LPCWSTR path, int priority,
                      int itemIndex = -1, uint64_t fileSize = 0);
    void ClearQueue();

    // Adaptive contrast background metadata (White / MidGray / Dark)
    uint32_t GetAdaptiveBgColor(size_t imageId);
    bool HasTransparency(size_t imageId);

    // [防冲突] 当前文件加载期间挂起缩略图生成，把磁盘 I/O 让给主图解码；
    // 加载结束后 SetSuspended(false) 恢复。
    void SetSuspended(bool suspended);

private:
    struct MetaEntry {
        int origWidth = 0;
        int origHeight = 0;
        uint64_t fileSize = 0;
        bool isFailed = false;
        size_t cacheBytes = 0; // Tracks L1 RAM bytes or L2 GPU bytes
    };

    HWND m_hwnd = nullptr;
    CImageLoader* m_pLoader = nullptr;
    ID2D1RenderTarget* m_lastRT = nullptr;
    const void* m_lastDevice = nullptr;

    std::mutex m_cacheMutex;
    std::unordered_map<size_t, CImageLoader::ThumbData> m_l1Cache; // Worker writes, UI consumes & frees pixels
    std::unordered_map<size_t, ComPtr<ID2D1Bitmap>> m_l2Cache;     // UI GPU bitmaps
    std::unordered_map<size_t, MetaEntry> m_metaCache;             // Lightweight metadata (survives L1 pixel release)
    std::unordered_map<size_t, uint32_t> m_adaptiveBgColors;       // Adaptive background metadata
    std::unordered_map<size_t, bool> m_transparencyFlags;          // Transparency metadata
    
    // LRU Tracking
    std::list<size_t> m_lruList; 
    std::unordered_map<size_t, std::list<size_t>::iterator> m_lruMap;
    size_t m_currentCacheSize = 0;

    // --- Worker Threads ---
    struct Task {
        size_t imageId = 0;
        std::wstring path;
        int priorityDistance = 0; // Lower = higher priority
        int itemIndex = -1;       // Navigator index for viewport re-prioritization/pruning
        uint64_t fileSize = 0;    // Tie-breaker: smaller files first within similar distance
        bool isFastLane = true;
        uint64_t generation = 0;

        bool operator>(const Task& other) const {
            if (priorityDistance != other.priorityDistance)
                return priorityDistance > other.priorityDistance;
            if (!isFastLane && fileSize != other.fileSize)
                return fileSize > other.fileSize;
            return false;
        }
    };

    std::vector<std::thread> m_fastWorkers;
    std::vector<std::thread> m_slowWorkers;
    
    std::mutex m_queueMutex; // Protects BOTH queues and pending map
    std::condition_variable m_cvFast;
    std::condition_variable m_cvSlow;
    
    // Vector-backed min-heaps so UpdateOptimizedPriority can re-prioritize & prune off-screen tasks
    std::vector<Task> m_fastQueue;
    std::vector<Task> m_slowQueue;
    
    std::unordered_map<size_t, uint64_t> m_pendingTasks; // imageId -> generation
    std::atomic<bool> m_running = false;
    std::atomic<uint64_t> m_currentGeneration{ 0 };

    // Viewport tracking for dynamic priority & pruning
    int m_visStart = 0;
    int m_visEnd = 0;
    int m_visCenter = -1;
    bool m_hasViewport = false;

    // [防冲突] 挂起开关：主图解码期间暂停出队新缩略图任务
    std::atomic<bool> m_suspended{ false };
    std::mutex m_suspendMutex;
    std::condition_variable m_suspendCv;

    void WorkerLoop(bool isFastLane);
    void RebalanceQueueLocked(std::vector<Task>& q, int startIdx, int endIdx, int centerIdx);
    
    void EvictLRU();
    void AddToLRU(size_t imageId, size_t size);
    void TouchLRU(size_t imageId);

    static constexpr int kThumbTargetSize = 256;
    static constexpr int kQueueKeepPadding = 64;
    const size_t MAX_CACHE_SIZE = 512 * 1024 * 1024; // [v6.0.6] Increased to 512MB for 4K/8K assets
    const size_t MAX_CACHE_COUNT = 2000;
};
