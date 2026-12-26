#include "pch.h"
#include "ThumbnailManager.h"
#include "QvNavDiag.h"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include "FileNavigator.h"
#include "SupportedExtensions.h"
extern FileNavigator& g_navigator;

ThumbnailManager::ThumbnailManager() {}

ThumbnailManager::~ThumbnailManager() {
    Shutdown();
}

void ThumbnailManager::Initialize(HWND hwnd, CImageLoader* pLoader) {
    m_hwnd = hwnd;
    m_pLoader = pLoader;
    m_running = true;
    const unsigned int hw = std::thread::hardware_concurrency();
    const int fastCount = std::clamp(static_cast<int>(hw > 0 ? hw / 2 : 3), 2, 6);
    const int slowCount = std::clamp(static_cast<int>(hw > 0 ? hw / 4 : 2), 2, 4);
    m_fastWorkers.reserve(fastCount);
    for (int i = 0; i < fastCount; ++i) {
        m_fastWorkers.emplace_back(&ThumbnailManager::WorkerLoop, this, true);
    }
    m_slowWorkers.reserve(slowCount);
    for (int i = 0; i < slowCount; ++i) {
        m_slowWorkers.emplace_back(&ThumbnailManager::WorkerLoop, this, false);
    }
}

void ThumbnailManager::Shutdown() {
    m_running = false;
    m_suspendCv.notify_all();
    m_cvFast.notify_all();
    m_cvSlow.notify_all();
    for (auto& t : m_fastWorkers) {
        if (t.joinable()) t.join();
    }
    m_fastWorkers.clear();
    for (auto& t : m_slowWorkers) {
        if (t.joinable()) t.join();
    }
    m_slowWorkers.clear();
    ClearCache();
}

void ThumbnailManager::ClearCache() {
    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        m_l1Cache.clear();
        m_l2Cache.clear();
        m_metaCache.clear();
        m_adaptiveBgColors.clear();
        m_transparencyFlags.clear();
        m_lruList.clear();
        m_lruMap.clear();
        m_currentCacheSize = 0;
        m_lastRT = nullptr;
        m_lastDevice = nullptr;
    }

    std::lock_guard<std::mutex> queueLock(m_queueMutex);
    m_currentGeneration++; // Invalidate pending work
    m_pendingTasks.clear();
    m_fastQueue.clear();
    m_slowQueue.clear();
    m_hasViewport = false;
    m_visCenter = -1;
}

void ThumbnailManager::DiscardDeviceResources() {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    // Drop L2 GPU bitmaps. Entries that already freed their L1 pixels are removed
    // from meta/LRU so they can be cleanly re-decoded for the new D2D device.
    for (auto it = m_l2Cache.begin(); it != m_l2Cache.end(); ++it) {
        const size_t id = it->first;
        if (m_l1Cache.find(id) == m_l1Cache.end()) {
            auto mit = m_metaCache.find(id);
            if (mit != m_metaCache.end()) {
                if (m_currentCacheSize >= mit->second.cacheBytes) m_currentCacheSize -= mit->second.cacheBytes;
                else m_currentCacheSize = 0;
                m_metaCache.erase(mit);
            }
            auto lit = m_lruMap.find(id);
            if (lit != m_lruMap.end()) {
                m_lruList.erase(lit->second);
                m_lruMap.erase(lit);
            }
        }
    }
    m_l2Cache.clear();
    m_lastRT = nullptr;
    m_lastDevice = nullptr;
}

ComPtr<ID2D1Bitmap> ThumbnailManager::GetThumbnail(size_t imageId, LPCWSTR /*filePath*/, ID2D1RenderTarget* pRT) {
    // [v6.0.8] Single-lock guards LRU eviction against L2 promotion.
    std::lock_guard<std::mutex> lock(m_cacheMutex);

    // If the underlying D2D device was recreated, drop stale GPU bitmaps bound to the old device.
    // Note: UI layers (e.g. Static layer for ImageListThumbnailPanel and Gallery layer for
    // GalleryOverlay) use distinct ID2D1DeviceContext instances backed by the same ID2D1Device,
    // and D2D1 bitmaps are shared across contexts on the same device.
    if (pRT && pRT != m_lastRT) {
        const void* resourceDomain = pRT;
        ComPtr<ID2D1DeviceContext> dc;
        if (SUCCEEDED(pRT->QueryInterface(IID_PPV_ARGS(&dc)))) {
            ComPtr<ID2D1Device> dev;
            dc->GetDevice(&dev);
            if (dev) resourceDomain = dev.Get();
        }
        if (m_lastDevice && resourceDomain != m_lastDevice) {
            for (auto it = m_l2Cache.begin(); it != m_l2Cache.end(); ++it) {
                const size_t id = it->first;
                if (m_l1Cache.find(id) == m_l1Cache.end()) {
                    auto mit = m_metaCache.find(id);
                    if (mit != m_metaCache.end()) {
                        if (m_currentCacheSize >= mit->second.cacheBytes) m_currentCacheSize -= mit->second.cacheBytes;
                        else m_currentCacheSize = 0;
                        m_metaCache.erase(mit);
                    }
                    auto lit = m_lruMap.find(id);
                    if (lit != m_lruMap.end()) {
                        m_lruList.erase(lit->second);
                        m_lruMap.erase(lit);
                    }
                }
            }
            m_l2Cache.clear();
        }
        m_lastDevice = resourceDomain;
        m_lastRT = pRT;
    }

    // 1. Check L2 Cache (GPU Bitmap)
    auto itL2 = m_l2Cache.find(imageId);
    if (itL2 != m_l2Cache.end()) {
        TouchLRU(imageId);
        return itL2->second;
    }

    // 2. Check L1 Cache (Raw CPU Data) - Promote to L2 and release CPU pixel buffer
    auto itL1 = m_l1Cache.find(imageId);
    if (itL1 != m_l1Cache.end()) {
        TouchLRU(imageId);
        if (itL1->second.isFailed) return nullptr;

        ComPtr<ID2D1Bitmap> bmp;
        if (pRT && !itL1->second.pixels.empty()) {
            D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
            );
            D2D1_SIZE_U size = D2D1::SizeU(itL1->second.width, itL1->second.height);
            HRESULT hr = pRT->CreateBitmap(size, itL1->second.pixels.data(), itL1->second.stride, &props, &bmp);
            if (SUCCEEDED(hr)) {
                m_l2Cache[imageId] = bmp;
                // Free CPU pixel buffer immediately after uploading to GPU (halves RAM usage).
                // Lightweight metadata (origWidth/origHeight/fileSize/cacheBytes) stays in m_metaCache.
                m_l1Cache.erase(itL1);
            } else {
                itL1->second.isFailed = true;
                itL1->second.pixels.clear();
                itL1->second.pixels.shrink_to_fit();
                auto mit = m_metaCache.find(imageId);
                if (mit != m_metaCache.end()) {
                    mit->second.isFailed = true;
                    if (m_currentCacheSize >= mit->second.cacheBytes) m_currentCacheSize -= mit->second.cacheBytes;
                    else m_currentCacheSize = 0;
                    mit->second.cacheBytes = 0;
                }
            }
        }
        return bmp;
    }

    return nullptr;
}

void ThumbnailManager::RebalanceQueueLocked(std::vector<Task>& q, int startIdx, int endIdx, int centerIdx) {
    if (q.empty()) return;
    const int minKeep = startIdx - kQueueKeepPadding;
    const int maxKeep = endIdx + kQueueKeepPadding;
    size_t writePos = 0;
    for (size_t i = 0; i < q.size(); ++i) {
        Task& t = q[i];
        if (t.itemIndex >= 0) {
            if (t.itemIndex < minKeep || t.itemIndex > maxKeep) {
                auto pit = m_pendingTasks.find(t.imageId);
                if (pit != m_pendingTasks.end() && pit->second == t.generation) {
                    m_pendingTasks.erase(pit);
                }
                continue;
            }
            const bool visible = (t.itemIndex >= startIdx && t.itemIndex <= endIdx);
            t.priorityDistance = (visible ? 0 : 10000) + std::abs(t.itemIndex - centerIdx);
        }
        if (writePos != i) {
            q[writePos] = std::move(t);
        }
        ++writePos;
    }
    q.resize(writePos);
    std::make_heap(q.begin(), q.end(), std::greater<Task>());
}

void ThumbnailManager::UpdateOptimizedPriority(int startIdx, int endIdx, int priorityCenter) {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    const bool movedSignificantly =
        !m_hasViewport ||
        std::abs(priorityCenter - m_visCenter) >= 4 ||
        std::abs(startIdx - m_visStart) >= 6 ||
        std::abs(endIdx - m_visEnd) >= 6;
    m_visStart = startIdx;
    m_visEnd = endIdx;
    m_visCenter = priorityCenter;
    m_hasViewport = true;

    if (!movedSignificantly) return;
    if (m_fastQueue.empty() && m_slowQueue.empty()) return;

    RebalanceQueueLocked(m_fastQueue, startIdx, endIdx, priorityCenter);
    RebalanceQueueLocked(m_slowQueue, startIdx, endIdx, priorityCenter);
}

void ThumbnailManager::EvictLRU() {
    // Must be called with m_cacheMutex locked
    while (!m_lruList.empty() && (m_currentCacheSize > MAX_CACHE_SIZE || m_lruMap.size() > MAX_CACHE_COUNT)) {
        size_t idxToRemove = m_lruList.back();
        
        auto mit = m_metaCache.find(idxToRemove);
        if (mit != m_metaCache.end()) {
            const size_t bytes = mit->second.cacheBytes;
            if (m_currentCacheSize >= bytes) m_currentCacheSize -= bytes;
            else m_currentCacheSize = 0;
            m_metaCache.erase(mit);
        }
        m_l1Cache.erase(idxToRemove);
        m_l2Cache.erase(idxToRemove);
        m_adaptiveBgColors.erase(idxToRemove);
        m_transparencyFlags.erase(idxToRemove);
        m_lruMap.erase(idxToRemove);
        m_lruList.pop_back();
    }
}

void ThumbnailManager::AddToLRU(size_t imageId, size_t size) {
    auto it = m_lruMap.find(imageId);
    if (it != m_lruMap.end()) {
        m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
        return;
    }
    
    m_currentCacheSize += size;
    m_lruList.push_front(imageId);
    m_lruMap[imageId] = m_lruList.begin();
    
    EvictLRU();
}

void ThumbnailManager::TouchLRU(size_t imageId) {
    auto it = m_lruMap.find(imageId);
    if (it != m_lruMap.end()) {
        m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
    }
}

void ThumbnailManager::SetSuspended(bool suspended) {
    {
        std::lock_guard<std::mutex> lock(m_suspendMutex);
        if (m_suspended.exchange(suspended) == suspended) return;
    }
    if (!suspended) {
        m_suspendCv.notify_all();
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_cvFast.notify_all();
            m_cvSlow.notify_all();
        }
    }
}

void ThumbnailManager::WorkerLoop(bool isFastLane) {
    // Keep background thumbnail decoding below UI/main-image priority so browsing stays silky smooth.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    // Thumbnail extraction (especially via WIC/Shell) relies on COM components
    HRESULT coInitHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // Per-thread CImageLoader instance to allow lock-free parallel decoding across workers
    CImageLoader localLoader;
    localLoader.m_bPopulateCdrCache = false;
    bool localReady = false;
    {
        IWICImagingFactory* wf = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                       reinterpret_cast<void**>(&wf)))) {
            localLoader.Initialize(wf);
            wf->Release();
            localReady = true;
        }
    }
    CImageLoader* activeLoader = localReady ? &localLoader : m_pLoader;

    auto& queue = isFastLane ? m_fastQueue : m_slowQueue;
    auto& cv = isFastLane ? m_cvFast : m_cvSlow;

    while (m_running) {
        // [防冲突] 主图解码期间挂起，不取新任务（已在解码的任务让它自然完成）
        {
            std::unique_lock<std::mutex> slock(m_suspendMutex);
            m_suspendCv.wait(slock, [this] { return !m_suspended.load() || !m_running; });
            if (!m_running.load()) break;
        }
        Task task;
        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            cv.wait(lock, [this, &queue] {
                return !m_running || (!m_suspended.load() && !queue.empty());
            });
            if (!m_running) break;
            if (queue.empty()) continue;

            std::pop_heap(queue.begin(), queue.end(), std::greater<Task>());
            task = std::move(queue.back());
            queue.pop_back();
        }

        // Check if task is still valid for current view state
        if (task.generation != m_currentGeneration) {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            auto pit = m_pendingTasks.find(task.imageId);
            if (pit != m_pendingTasks.end() && pit->second == task.generation) {
                m_pendingTasks.erase(pit);
            }
            continue;
        }

        CImageLoader::ThumbData data;
        const bool wantTrans = QuickView::WantsTransparentBackground(task.path);
        const double dbgThumbT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
        HRESULT hr = activeLoader
            ? activeLoader->LoadThumbnail(task.path.c_str(), kThumbTargetSize, &data, true, wantTrans)
            : E_FAIL;
        if (QvNavDiag::On()) {
            const double dbgThumbMs = QvNavDiag::Ms() - dbgThumbT0;
            if (dbgThumbMs >= 200.0) {
                QvNavDiag::LogW(L"THUMB %.1fms lane=%hs hr=0x%08X valid=%d %ls",
                                dbgThumbMs, isFastLane ? "fast" : "slow",
                                (unsigned)hr, data.isValid ? 1 : 0, task.path.c_str());
            }
        }
        if (FAILED(hr) || !data.isValid) {
            data.isValid = true;
            data.isFailed = true;
            data.width = 1; data.height = 1; data.stride = 4;
            data.pixels = { 0x80, 0x80, 0x80, 0xFF };
            data.loaderName = isFastLane ? L"Failure Placeholder" : L"Failure Placeholder (Archive)";
        }
        if (data.isValid) {
            // Re-check generation after potentially long extraction
            if (task.generation == m_currentGeneration) {
                {
                    std::lock_guard<std::mutex> lock(m_cacheMutex);
                    const size_t size = data.pixels.size();
                    if (data.adaptiveBgColor != 0) {
                        m_adaptiveBgColors[task.imageId] = data.adaptiveBgColor;
                    }
                    m_transparencyFlags[task.imageId] = data.hasTransparency;

                    MetaEntry meta;
                    meta.origWidth = data.origWidth;
                    meta.origHeight = data.origHeight;
                    meta.fileSize = data.fileSize > 0 ? data.fileSize : task.fileSize;
                    meta.isFailed = data.isFailed;
                    meta.cacheBytes = size;
                    m_metaCache[task.imageId] = meta;

                    m_l1Cache[task.imageId] = std::move(data);
                    AddToLRU(task.imageId, size);
                }
                PostMessage(m_hwnd, WM_THUMB_KEY_READY, (WPARAM)task.imageId, 0);
            }
        }
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            auto pit = m_pendingTasks.find(task.imageId);
            if (pit != m_pendingTasks.end() && pit->second == task.generation) {
                m_pendingTasks.erase(pit);
            }
        }
    }

    if (SUCCEEDED(coInitHr)) {
        CoUninitialize();
    }
}

bool ThumbnailManager::QueueRequest(size_t imageId, LPCWSTR path, int priority,
                                    int itemIndex, uint64_t fileSize) {
    {
        std::lock_guard<std::mutex> cacheLock(m_cacheMutex);
        if (m_l2Cache.count(imageId) || m_l1Cache.count(imageId)) {
            return false;
        }
        auto mit = m_metaCache.find(imageId);
        if (mit != m_metaCache.end() && mit->second.isFailed) {
            return false;
        }
    }

    std::lock_guard<std::mutex> lock(m_queueMutex);
    
    if (m_pendingTasks.count(imageId)) return false; // Already queued
    
    const uint64_t gen = m_currentGeneration.load();
    Task t;
    t.imageId = imageId;
    t.path = path;
    t.itemIndex = itemIndex;
    t.fileSize = fileSize;
    t.generation = gen;
    if (itemIndex >= 0 && m_hasViewport) {
        const bool visible = (itemIndex >= m_visStart && itemIndex <= m_visEnd);
        t.priorityDistance = (visible ? 0 : 10000) + std::abs(itemIndex - m_visCenter);
    } else {
        t.priorityDistance = priority;
    }

    // Lane selection:
    // Fast Lane: fast raster formats (JPEG/WebP/PNG/BMP/GIF/ICO/TGA/QOI/PCX/PNM <= 24MB),
    //            plus formats with fast embedded preview extraction (RAW/HEIC/AVIF/PSD/CDR/CMX/DWG).
    // Slow Lane: heavy documents/vectors/huge files (PDF/AI/DXF/PLT/SVG/TIFF/EXR/JXL or oversized PNG/CDR).
    const std::wstring_view e = QuickView::ExtensionOf(path);
    constexpr uint64_t kFastRasterMaxBytes = 24ULL * 1024 * 1024;
    constexpr uint64_t kFastEmbedMaxBytes  = 32ULL * 1024 * 1024;
    const bool isSmallOrUnknown = (fileSize == 0 || fileSize <= kFastRasterMaxBytes);

    const bool isFastRaster =
        QuickView::ExtEqualsIgnoreCase(e, L".jpg") || QuickView::ExtEqualsIgnoreCase(e, L".jpeg") ||
        QuickView::ExtEqualsIgnoreCase(e, L".jpe") || QuickView::ExtEqualsIgnoreCase(e, L".jfif") ||
        QuickView::ExtEqualsIgnoreCase(e, L".webp") ||
        (isSmallOrUnknown && (
            QuickView::ExtEqualsIgnoreCase(e, L".png") || QuickView::ExtEqualsIgnoreCase(e, L".apng") ||
            QuickView::ExtEqualsIgnoreCase(e, L".bmp") || QuickView::ExtEqualsIgnoreCase(e, L".dib") ||
            QuickView::ExtEqualsIgnoreCase(e, L".gif") || QuickView::ExtEqualsIgnoreCase(e, L".ico") ||
            QuickView::ExtEqualsIgnoreCase(e, L".tga") || QuickView::ExtEqualsIgnoreCase(e, L".qoi") ||
            QuickView::ExtEqualsIgnoreCase(e, L".pcx") || QuickView::ExtEqualsIgnoreCase(e, L".ppm") ||
            QuickView::ExtEqualsIgnoreCase(e, L".pgm") || QuickView::ExtEqualsIgnoreCase(e, L".pbm") ||
            QuickView::ExtEqualsIgnoreCase(e, L".pnm") || QuickView::ExtEqualsIgnoreCase(e, L".pam")));

    const bool isFastEmbedded =
        QuickView::IsRawExtension(e) || QuickView::IsHeifExtension(e) ||
        QuickView::ExtEqualsIgnoreCase(e, L".avif") || QuickView::ExtEqualsIgnoreCase(e, L".avifs") ||
        QuickView::ExtEqualsIgnoreCase(e, L".psd") || QuickView::ExtEqualsIgnoreCase(e, L".psb") ||
        ((fileSize == 0 || fileSize <= kFastEmbedMaxBytes) && (
            QuickView::ExtEqualsIgnoreCase(e, L".cdr") || QuickView::ExtEqualsIgnoreCase(e, L".cmx") ||
            QuickView::ExtEqualsIgnoreCase(e, L".dwg")));

    const bool isFast = isFastRaster || isFastEmbedded;
    t.isFastLane = isFast;

    if (isFast) {
        m_fastQueue.push_back(std::move(t));
        std::push_heap(m_fastQueue.begin(), m_fastQueue.end(), std::greater<Task>());
        m_cvFast.notify_one();
    } else {
        m_slowQueue.push_back(std::move(t));
        std::push_heap(m_slowQueue.begin(), m_slowQueue.end(), std::greater<Task>());
        m_cvSlow.notify_one();
    }
    
    m_pendingTasks[imageId] = gen;
    return true;
}

void ThumbnailManager::ClearQueue() {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_currentGeneration++; // Invalidate pending background extractions
    m_fastQueue.clear();
    m_slowQueue.clear();
    m_pendingTasks.clear();
}

ThumbnailManager::ImageInfo ThumbnailManager::GetImageInfo(size_t imageId) {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    auto mit = m_metaCache.find(imageId);
    if (mit != m_metaCache.end()) {
        ImageInfo info;
        info.origWidth = mit->second.origWidth;
        info.origHeight = mit->second.origHeight;
        info.fileSize = mit->second.fileSize;
        info.isValid = true;
        info.isFailed = mit->second.isFailed;
        return info;
    }
    auto it = m_l1Cache.find(imageId);
    if (it != m_l1Cache.end()) {
        ImageInfo info;
        info.origWidth = it->second.origWidth;
        info.origHeight = it->second.origHeight;
        info.fileSize = it->second.fileSize;
        info.isValid = true;
        info.isFailed = it->second.isFailed;
        return info;
    }
    return { 0, 0, 0, false, false };
}

uint32_t ThumbnailManager::GetAdaptiveBgColor(size_t imageId) {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    auto it = m_adaptiveBgColors.find(imageId);
    if (it != m_adaptiveBgColors.end()) {
        return it->second;
    }
    auto itL1 = m_l1Cache.find(imageId);
    if (itL1 != m_l1Cache.end() && itL1->second.adaptiveBgColor != 0) {
        return itL1->second.adaptiveBgColor;
    }
    return 0;
}

bool ThumbnailManager::HasTransparency(size_t imageId) {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    auto it = m_transparencyFlags.find(imageId);
    if (it != m_transparencyFlags.end()) {
        return it->second;
    }
    auto itL1 = m_l1Cache.find(imageId);
    if (itL1 != m_l1Cache.end()) {
        return itL1->second.hasTransparency;
    }
    return false;
}
