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

    // Preload range (Virtualization hints)
    // priorityCenter: index that viewer is looking at
    void UpdateOptimizedPriority(int startIdx, int endIdx, int priorityCenter);

    // Dynamic queue management
    void QueueRequest(size_t imageId, LPCWSTR path, int priority);
    void ClearQueue();

    // Adaptive contrast background metadata (White / MidGray / Dark)
    uint32_t GetAdaptiveBgColor(size_t imageId);
    bool HasTransparency(size_t imageId);

    // [防冲突] 当前文件加载期间挂起缩略图生成，把磁盘 I/O 让给主图解码；
    // 加载结束后 SetSuspended(false) 恢复。
    void SetSuspended(bool suspended);

private:
    struct CacheEntry {
        CImageLoader::ThumbData rawData; // L1
        ComPtr<ID2D1Bitmap> bitmap;      // L2
        size_t sizeBytes = 0;
    };

    HWND m_hwnd = nullptr;
    CImageLoader* m_pLoader = nullptr;

    // --- Cache Storage ---
    // Combined L1+L2 entry for simplicity, but strictly managed thread access
    // L1 part accessed by Worker (Write) and UI (Read/Consume)
    // L2 part accessed by UI only
    // Wait, separate maps might be cleaner for locking? 
    // Or just one map protected by mutex?
    // User requested L1/L2 distinction.
    // L1: Raw DataMap. L2: BitmapMap.
    // Index -> RawData
    // Index -> Bitmap
    // Actually, locking individual entries is complex.
    // Let's use a single mutex for the cache structure.
    
    std::mutex m_cacheMutex;
    std::unordered_map<size_t, CImageLoader::ThumbData> m_l1Cache; // Worker writes, UI reads
    std::unordered_map<size_t, ComPtr<ID2D1Bitmap>> m_l2Cache;     // UI only (but we track size here)
    std::unordered_map<size_t, uint32_t> m_adaptiveBgColors;       // Adaptive background metadata
    std::unordered_map<size_t, bool> m_transparencyFlags;          // Transparency metadata
    
    // LRU Tracking
    std::list<size_t> m_lruList; 
    std::unordered_map<size_t, std::list<size_t>::iterator> m_lruMap;
    size_t m_currentCacheSize = 0;
    
    // Constants moved below for organizational clarity

    // --- Worker Thread ---
    // --- Worker Threads ---
    struct Task {
        size_t imageId;
        std::wstring path;
        int priorityDistance; // 0 = highest (center)
        bool isFastLane;      // Tag to verify lane if needed
        uint64_t generation;   // [Fix] Track when this task was created

        bool operator>(const Task& other) const {
            return priorityDistance > other.priorityDistance; // Min-heap
        }
    };

    std::vector<std::thread> m_fastWorkers;
    std::vector<std::thread> m_slowWorkers;
    
    std::mutex m_queueMutex; // Protects BOTH queues and pending map
    std::condition_variable m_cvFast;
    std::condition_variable m_cvSlow;
    
    std::priority_queue<Task, std::vector<Task>, std::greater<Task>> m_fastQueue;
    std::priority_queue<Task, std::vector<Task>, std::greater<Task>> m_slowQueue;
    
    std::unordered_map<size_t, bool> m_pendingTasks;
    std::atomic<bool> m_running = false;
    std::atomic<uint64_t> m_currentGeneration{ 0 };

    // [防冲突] 挂起开关：主图解码期间暂停出队新缩略图任务
    std::atomic<bool> m_suspended{ false };
    std::mutex m_suspendMutex;
    std::condition_variable m_suspendCv;

    void WorkerLoop(bool isFastLane);
    
    void EvictLRU();
    void AddToLRU(size_t imageId, size_t size);
    void TouchLRU(size_t imageId);

    static constexpr int kThumbTargetSize = 256;
    const size_t MAX_CACHE_SIZE = 512 * 1024 * 1024; // [v6.0.6] Increased to 512MB for 4K/8K assets
    const size_t MAX_CACHE_COUNT = 2000;
};
