#include "pch.h"
#include "ImageListThumbnailPanel.h"
#include "FileNavigator.h"
#include "ImageLoader.h"
#include "FormatIcons.h"
#include "QvNavDiag.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdarg>

extern float g_uiScale;
extern AppConfig g_config;
extern std::unique_ptr<CImageLoader> g_imageLoader;

ImageListThumbnailPanel::~ImageListThumbnailPanel() {
    m_thumbRunning = false;
    m_thumbCV.notify_all();
    for (auto& t : m_thumbThreads) {
        if (t.joinable()) t.join();
    }
    m_thumbThreads.clear();
    for (auto& pair : m_imageThumbCache) { if (pair.second) pair.second->Release(); }
    m_imageThumbCache.clear();
    m_imageThumbBg.clear();
    DiscardDeviceResources();
}

void ImageListThumbnailPanel::InitializeEx(HWND hwnd) {
    Initialize(hwnd);
    // Start background thumbnail worker thread pool
    m_thumbRunning = true;
    m_thumbThreads.reserve(kThumbWorkerThreads);
    for (int i = 0; i < kThumbWorkerThreads; ++i) {
        m_thumbThreads.emplace_back(&ImageListThumbnailPanel::ThumbWorkerLoop, this);
    }
}

void ImageListThumbnailPanel::ShowImageThumbnails(FileNavigator* nav, int currentIndex, uint32_t totalFiles) {
    const double dbgFnT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
    if (!nav || totalFiles == 0) {
        OnDocumentClosed();
        return;
    }
    if (totalFiles <= 1) {
        OnDocumentClosed();
        return;
    }

    bool wasVisible = m_visible && m_isImageMode;
    m_visible = true;
    m_isImageMode = true;
    m_navigator = nav;
    m_currentImageIndex = currentIndex;
    m_totalImages = totalFiles;
    m_totalPages = totalFiles;
    m_currentPage = (uint32_t)std::max(0, currentIndex);

    // [防反复重载] 先取新路径列表;与现有列表完全一致时(渐进扫描重复快照、
    // 主图加载完成回调等)只更新定位,缓存与队列原样保留,避免整条重载
    std::vector<std::wstring> newPaths(totalFiles);
    const double dbgPathT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
    for (uint32_t i = 0; i < totalFiles; ++i) {
        newPaths[i] = nav->GetFile((int)i);
    }
    const double dbgBuildMs = QvNavDiag::On() ? QvNavDiag::Ms() - dbgPathT0 : 0.0;
    if (newPaths.size() == m_imagePaths.size() &&
        std::equal(newPaths.begin(), newPaths.end(), m_imagePaths.begin())) {
        const double dbgReT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
        ScrollToCurrentPage(true);
        ReorderThumbQueueByDistance();
        if (QvNavDiag::On()) {
            QvNavDiag::LogW(L"PANEL 胶卷列表未变: 取路径 %.1fms + 重排定位 %.1fms (N=%u)",
                            dbgBuildMs, QvNavDiag::Ms() - dbgReT0, totalFiles);
        }
        return;
    }

    // 列表变化:按路径搬运已缓存的位图,重排/追加只补缺失项,不再整条重新解码
    std::unordered_map<std::wstring, std::pair<ID2D1Bitmap*, ThumbBgInfo>> reuse;
    reuse.reserve(m_imageThumbCache.size());
    for (const auto& kv : m_imageThumbCache) {
        if (kv.first < m_imagePaths.size()) {
            ThumbBgInfo bg;
            auto bgIt = m_imageThumbBg.find(kv.first);
            if (bgIt != m_imageThumbBg.end()) bg = bgIt->second;
            reuse.emplace(m_imagePaths[kv.first], std::make_pair(kv.second, bg));
        }
    }
    m_imageThumbCache.clear();
    m_imageThumbBg.clear();

    m_imagePaths = std::move(newPaths);
    m_pathToIndex.clear();
    m_pathToIndex.reserve(m_imagePaths.size() * 2);
    for (uint32_t i = 0; i < m_imagePaths.size(); ++i) {
        m_pathToIndex.emplace(m_imagePaths[i], i);
    }

    for (uint32_t i = 0; i < m_imagePaths.size(); ++i) {
        auto it = reuse.find(m_imagePaths[i]);
        if (it != reuse.end()) {
            m_imageThumbCache[i] = it->second.first;
            m_imageThumbBg[i] = it->second.second;
            reuse.erase(it);
        }
    }
    // 不在新列表中的缓存位图释放
    for (auto& kv : reuse) {
        if (kv.second.first) kv.second.first->Release();
    }

    // 在途任务按路径重定向到新索引,已消失的文件连同排队项一并丢弃
    {
        std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
        std::queue<ThumbJob> requeued;
        while (!m_thumbQueue.empty()) {
            ThumbJob job = std::move(m_thumbQueue.front());
            m_thumbQueue.pop();
            auto pathIt = m_pathToIndex.find(job.path);
            if (pathIt != m_pathToIndex.end()) {
                job.idx = pathIt->second;
                requeued.push(std::move(job));
            }
        }
        m_thumbQueue = std::move(requeued);
        for (auto it = m_thumbPending.begin(); it != m_thumbPending.end(); ) {
            if (!m_pathToIndex.count(*it)) it = m_thumbPending.erase(it);
            else ++it;
        }
    }

    if (!wasVisible) {
        m_scrollY = 0.0f;
        m_targetScrollY = 0.0f;
        m_scrollX = 0.0f;
        m_targetScrollX = 0.0f;
    }
    ReorderThumbQueueByDistance();
    // Always re-center on the newly opened file, even if the panel was already
    // visible (opening another image in the same/another folder).
    ScrollToCurrentPage(true);
    if (QvNavDiag::On()) {
        size_t queued = 0;
        {
            std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
            queued = m_thumbQueue.size();
        }
        QvNavDiag::LogW(L"PANEL 胶卷列表重建 %.1fms (N=%u 取路径 %.1fms 排队中=%zu)",
                        QvNavDiag::Ms() - dbgFnT0, totalFiles, dbgBuildMs, queued);
    }
}

void ImageListThumbnailPanel::OnDocumentClosed() {
    if (QvNavDiag::On()) {
        QvNavDiag::LogW(L"PANEL 胶卷 OnDocumentClosed paths=%zu cache=%zu",
                        m_imagePaths.size(), m_imageThumbCache.size());
    }
    m_visible = false;
    m_isImageMode = false;
    m_totalPages = 0;
    m_currentPage = 0;
    m_navigator = nullptr;
    m_currentImageIndex = -1;
    m_totalImages = 0;
    m_imagePaths.clear();
    m_pathToIndex.clear();
    for (auto& pair : m_imageThumbCache) { if (pair.second) pair.second->Release(); }
    m_imageThumbCache.clear();
    m_imageThumbBg.clear();
    m_scrollY = 0.0f;
    m_targetScrollY = 0.0f;
    m_scrollX = 0.0f;
    m_targetScrollX = 0.0f;
    // Clear async queue
    {
        std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
        m_thumbQueue = {};
        m_thumbPending.clear();
    }
}

void ImageListThumbnailPanel::SetCurrentImageIndex(int index) {
    if (index < 0 || index >= (int)m_totalImages) return;
    if (m_currentImageIndex != index) {
        m_currentImageIndex = index;
        m_currentPage = (uint32_t)index;
        ReorderThumbQueueByDistance();
        ScrollToCurrentPage(false); // keep the selected thumbnail centered
    }
}

void ImageListThumbnailPanel::OnDeviceResourcesDiscarded() {
    if (QvNavDiag::On()) {
        QvNavDiag::LogW(L"PANEL 胶卷 RT失效清理 cache=%zu paths=%zu",
                        m_imageThumbCache.size(), m_imagePaths.size());
    }
    // RT changed — all D2D bitmaps in cache are invalid
    for (auto& pair : m_imageThumbCache) { if (pair.second) { pair.second->Release(); pair.second = nullptr; } }
}

void ImageListThumbnailPanel::OnLayoutChanged() {
    // No special action
}

ComPtr<ID2D1Bitmap> ImageListThumbnailPanel::GetItemBitmap(uint32_t index) {
    auto it = m_imageThumbCache.find(index);
    if (it != m_imageThumbCache.end()) {
        ComPtr<ID2D1Bitmap> bitmap;
        bitmap.Attach(it->second); // Take ownership from cache (raw pointer)
        it->second = nullptr;      // Cache no longer owns it
        return bitmap;
    }
    return nullptr;
}

std::wstring ImageListThumbnailPanel::GetItemLabel(uint32_t index) const {
    if (index < m_imagePaths.size()) {
        // Extract filename from path; the label format trims with an ellipsis
        // when it is too wide, so return the full name here
        const std::wstring& path = m_imagePaths[index];
        size_t slashPos = path.find_last_of(L"\\/");
        if (slashPos != std::wstring::npos && slashPos + 1 < path.size()) {
            return path.substr(slashPos + 1);
        }
        return path;
    }
    return L"";
}

std::wstring ImageListThumbnailPanel::GetItemFullPath(uint32_t index) const {
    if (index < m_imagePaths.size()) {
        return m_imagePaths[index];
    }
    return L"";
}

bool ImageListThumbnailPanel::OnIsLoading() const {
    // [防忙循环] 只有"既无缓存又未排队/在途"的可见槽位才算加载中。
    // 已入队的项由 WM_IMAGE_THUMB_READY 的合并定时器驱动刷新,若把在途项
    // 也算作加载中,主线程会以满帧率重绘等待,造成卡顿。
    std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
    auto slotLoading = [&](uint32_t idx) {
        if (m_imageThumbCache.find(idx) != m_imageThumbCache.end()) return false;
        if (idx < m_imagePaths.size() && m_thumbPending.count(m_imagePaths[idx])) return false;
        return true;
    };
    if (m_panelSide == 3) {
        const float itemWidth = BottomItemStride();
        const int visibleStart = std::max(0, static_cast<int>(m_scrollX / itemWidth)) - 2;
        const int visibleEnd = std::min(static_cast<int>(m_totalImages),
            static_cast<int>((m_scrollX + m_panelWidth) / itemWidth) + 3);
        for (int i = visibleStart; i < visibleEnd; ++i) {
            if (i < 0 || i >= (int)m_totalImages) continue;
            if (slotLoading((uint32_t)i)) return true;
        }
        return false;
    }
    const float itemHeight = kThumbnailTargetHeight * g_uiScale + kPageLabelHeight * g_uiScale + kItemSpacing;
    const int visibleStart = std::max(0, static_cast<int>(m_scrollY / itemHeight)) - 2;
    const int visibleEnd = std::min(static_cast<int>(m_totalImages),
        static_cast<int>((m_scrollY + m_panelHeight) / itemHeight) + 3);
    for (int i = visibleStart; i < visibleEnd; ++i) {
        if (i < 0 || i >= (int)m_totalImages) continue;
        if (slotLoading((uint32_t)i)) return true;
    }
    return false;
}

void ImageListThumbnailPanel::DrawItems(ID2D1RenderTarget* pRT) {
    if (!m_visible || !pRT) return;
    uint32_t itemCount = m_totalImages;
    if (itemCount == 0) return;

    const float itemHeight = kThumbnailTargetHeight * g_uiScale + kPageLabelHeight * g_uiScale + kItemSpacing;
    const float itemWidthBottom = BottomItemStride();
    const int startPage = m_panelSide == 3
        ? std::max(0, static_cast<int>(m_scrollX / itemWidthBottom) - 1)
        : std::max(0, static_cast<int>(m_scrollY / itemHeight) - 1);
    const int endPage = m_panelSide == 3
        ? std::min(static_cast<int>(itemCount),
            static_cast<int>((m_scrollX + m_panelWidth) / itemWidthBottom) + 2)
        : std::min(static_cast<int>(itemCount),
            static_cast<int>((m_scrollY + m_panelHeight) / itemHeight) + 2);

    for (int i = startPage; i < endPage; ++i) {
        const uint32_t pageIndex = static_cast<uint32_t>(i);
        const D2D1_RECT_F itemRect = GetItemRect(pageIndex);
        if (m_panelSide == 3) {
            if (itemRect.right < m_panelRect.left || itemRect.left > m_panelRect.right) continue;
        } else {
            if (itemRect.bottom < m_panelRect.top || itemRect.top > m_panelRect.bottom) continue;
        }

        const bool isCurrentPage = (pageIndex == m_currentPage);
        const bool isHovered = (static_cast<int>(pageIndex) == m_hoverIndex);

        // Hover background
        if (!isCurrentPage && isHovered && m_brushHover) {
            D2D1_ROUNDED_RECT hovRect = D2D1::RoundedRect(itemRect, 4.0f * g_uiScale, 4.0f * g_uiScale);
            pRT->FillRoundedRectangle(hovRect, m_brushHover.Get());
        }

        // Thumbnail image
        const D2D1_RECT_F thumbRect = GetThumbnailRect(itemRect);
        ID2D1Bitmap* pBitmap = nullptr;
        auto it = m_imageThumbCache.find(pageIndex);
        if (it != m_imageThumbCache.end()) {
            pBitmap = it->second;
        }

        if (pBitmap) {
            // [Adaptive Contrast Background on Square Card]
            // 铺设规整正方形微圆角卡片底板，根据图像主体明暗智能自动切换黑/白/灰衬底
            auto bgIt = m_imageThumbBg.find(pageIndex);
            if (m_brushThumbnailBg) {
                uint32_t bg = 0xFFF5F5F7; // 默认亮白微灰卡片底
                if (bgIt != m_imageThumbBg.end() && bgIt->second.adaptiveBgColor != 0) {
                    bg = bgIt->second.adaptiveBgColor;
                }
                const float r = static_cast<float>((bg >> 16) & 0xFF) / 255.0f;
                const float g = static_cast<float>((bg >> 8) & 0xFF) / 255.0f;
                const float b = static_cast<float>(bg & 0xFF) / 255.0f;
                const D2D1_COLOR_F oldColor = m_brushThumbnailBg->GetColor();
                m_brushThumbnailBg->SetColor(D2D1::ColorF(r, g, b, 1.0f));
                D2D1_ROUNDED_RECT card = D2D1::RoundedRect(thumbRect, 3.0f * g_uiScale, 3.0f * g_uiScale);
                pRT->FillRoundedRectangle(card, m_brushThumbnailBg.Get());
                m_brushThumbnailBg->SetColor(oldColor);
            }

            // Letterbox inside the square cell — aspect preserved, no distortion
            // 内部留出适度内边距（pad），使图像精致居中于卡片底板内部，消除贴边感
            const float pad = 2.5f * g_uiScale;
            const D2D1_RECT_F innerThumbRect = D2D1::RectF(
                thumbRect.left + pad, thumbRect.top + pad,
                thumbRect.right - pad, thumbRect.bottom - pad);
            const D2D1_SIZE_F bs = pBitmap->GetSize();
            const D2D1_RECT_F drawRect = FitRectInside(innerThumbRect, bs.width, bs.height);

            pRT->DrawBitmap(pBitmap, drawRect, 1.0f,
                           D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            if (m_brushThumbnailBg) {
                const D2D1_COLOR_F oldColor = m_brushThumbnailBg->GetColor();
                if (pageIndex < m_imagePaths.size() && QuickView::WantsTransparentBackground(m_imagePaths[pageIndex])) {
                    m_brushThumbnailBg->SetColor(D2D1::ColorF(0.96f, 0.96f, 0.97f, 1.0f));
                }
                D2D1_ROUNDED_RECT bgRect = D2D1::RoundedRect(thumbRect, 3.0f * g_uiScale, 3.0f * g_uiScale);
                pRT->FillRoundedRectangle(bgRect, m_brushThumbnailBg.Get());
                m_brushThumbnailBg->SetColor(oldColor);
            }
        }

        // Current page border (green)
        if (isCurrentPage && m_brushBorder) {
            D2D1_ROUNDED_RECT borderRect = D2D1::RoundedRect(thumbRect, 3.0f * g_uiScale, 3.0f * g_uiScale);
            pRT->DrawRoundedRectangle(borderRect, m_brushBorder.Get(), 2.0f * g_uiScale);
        }

        // Type Badge (top-right capsule, category-colored)
        if (pageIndex < m_imagePaths.size()) {
            const std::wstring& path = m_imagePaths[pageIndex];
            size_t dot = path.rfind(L'.');
            if (dot != std::wstring::npos && dot + 1 < path.size()) {
                std::wstring ext = path.substr(dot + 1);
                for (auto& c : ext) c = (wchar_t)std::towupper((wint_t)c);
                if (!ext.empty()) {
                    D2D1_COLOR_F clr = QuickView::BadgeColorFor(ext);
                    const float bw = (6.0f + 5.5f * (float)ext.length()) * g_uiScale;
                    const float bh = 13.0f * g_uiScale;
                    const float bm = 3.0f * g_uiScale;
                    const float br = bh * 0.5f;
                    D2D1_RECT_F badge = D2D1::RectF(thumbRect.right - bm - bw, thumbRect.top + bm,
                                                   thumbRect.right - bm, thumbRect.top + bm + bh);
                    if (m_brushBadgeBg && m_brushBadgeText && m_textFormatBadge) {
                        m_brushBadgeBg->SetColor(D2D1::ColorF(clr.r, clr.g, clr.b, 0.85f));
                        pRT->FillRoundedRectangle(D2D1::RoundedRect(badge, br, br), m_brushBadgeBg.Get());
                        pRT->DrawText(ext.c_str(), static_cast<UINT32>(ext.length()), m_textFormatBadge.Get(),
                                     badge, m_brushBadgeText.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }
            }
        }

        // File name label (single line, ellipsis when too long)
        if (m_textFormatLabel && m_brushText) {
            std::wstring label = GetItemLabel(pageIndex);
            D2D1_RECT_F labelRect = D2D1::RectF(itemRect.left, thumbRect.bottom + 2.0f * g_uiScale,
                                                 itemRect.right, itemRect.bottom);
            pRT->DrawText(label.c_str(), static_cast<UINT32>(label.size()), m_textFormatLabel.Get(),
                         labelRect, m_brushText.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
}

int ImageListThumbnailPanel::OnItemClick(int index) {
    // Return the file index — main.cpp will handle navigation
    return index;
}

void ImageListThumbnailPanel::OnUpdateThumbnailRequests() {
    if (!m_visible || m_totalImages == 0 || !m_navigator) return;

    if (m_panelSide == 3) {
        const float itemWidth = BottomItemStride();
        const int visibleStart = std::max(0, static_cast<int>(m_scrollX / itemWidth)) - 2;
        const int visibleEnd = std::min(static_cast<int>(m_totalImages),
            static_cast<int>((m_scrollX + m_panelWidth) / itemWidth) + 3);

        for (int i = visibleStart; i < visibleEnd; ++i) {
            if (i < 0 || i >= (int)m_totalImages) continue;
            uint32_t idx = (uint32_t)i;
            if (m_imageThumbCache.find(idx) == m_imageThumbCache.end()) {
                EnqueueThumb(idx);
            }
        }
        // Clean up off-screen cache entries
        if (m_imageThumbCache.size() > kMaxCacheSize) {
            int center = static_cast<int>(m_scrollX / itemWidth) + static_cast<int>(m_panelWidth / itemWidth / 2);
            for (auto it = m_imageThumbCache.begin(); it != m_imageThumbCache.end(); ) {
                int dist = std::abs(static_cast<int>(it->first) - center);
                if (dist > 30) {
                    if (QvNavDiag::On()) {
                        QvNavDiag::LogW(L"PANEL 胶卷清缓存 idx=%u center=%d size=%zu",
                                        it->first, center, m_imageThumbCache.size());
                    }
                    if (it->second) it->second->Release();
                    m_imageThumbBg.erase(it->first);
                    it = m_imageThumbCache.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // 本帧新入队的邻居任务插队到旧的远端积压之前
        if (QvNavDiag::On()) {
            static int dbgRangeTick = 0;
            if (++dbgRangeTick % 60 == 0) {
                QvNavDiag::LogW(L"PANEL 胶卷可见区间 %d..%d cache=%zu scrollX=%.0f panelW=%.0f itemW=%.1f side=%d",
                                visibleStart, visibleEnd, m_imageThumbCache.size(),
                                m_scrollX, m_panelWidth, itemWidth, (int)m_panelSide);
            }
        }
        ReorderThumbQueueByDistance();
        return;
    }

    const float itemHeight = kThumbnailTargetHeight * g_uiScale + kPageLabelHeight * g_uiScale + kItemSpacing;
    const int visibleStart = std::max(0, static_cast<int>(m_scrollY / itemHeight)) - 2;
    const int visibleEnd = std::min(static_cast<int>(m_totalImages),
        static_cast<int>((m_scrollY + m_panelHeight) / itemHeight) + 3);

    for (int i = visibleStart; i < visibleEnd; ++i) {
        if (i < 0 || i >= (int)m_totalImages) continue;
        uint32_t idx = (uint32_t)i;
        if (m_imageThumbCache.find(idx) == m_imageThumbCache.end()) {
            EnqueueThumb(idx);
        }
    }

    if (m_imageThumbCache.size() > kMaxCacheSize) {
        int center = static_cast<int>(m_scrollY / itemHeight) + static_cast<int>(m_panelHeight / itemHeight / 2);
        for (auto it = m_imageThumbCache.begin(); it != m_imageThumbCache.end(); ) {
            int dist = std::abs(static_cast<int>(it->first) - center);
            if (dist > 30) {
                if (it->second) it->second->Release();
                m_imageThumbBg.erase(it->first);
                it = m_imageThumbCache.erase(it);
            } else {
                ++it;
            }
        }
    }
    ReorderThumbQueueByDistance();
}

void ImageListThumbnailPanel::ProcessAsyncResults(ID2D1RenderTarget* pRT) {
    if (m_thumbResults.empty()) return;

    std::vector<AsyncThumbResult> results;
    {
        std::lock_guard<std::mutex> lock(m_thumbResultMutex);
        results.swap(m_thumbResults);
    }
    const double dbgResT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
    const size_t dbgResCount = results.size();
    for (auto& r : results) {
        // [防重复排队] pending 到结果被消费的这一刻才放开：worker 一解码完就放开
        // 的话，"已解码但 UI 还没写入缓存"这段窗口里每个重绘帧都会重复排队同一张图
        {
            std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
            m_thumbPending.erase(r.path);
        }
        // [防错位] 旧索引可能因列表重建而指向别的文件:索引对得上就直接用,
        // 对不上则按路径查当前位置;文件已不在列表中则丢弃
        uint32_t slot = r.pageIndex;
        if (slot >= m_imagePaths.size() || m_imagePaths[slot] != r.path) {
            auto pathIt = m_pathToIndex.find(r.path);
            if (pathIt == m_pathToIndex.end()) {
                if (QvNavDiag::On()) {
                    QvNavDiag::LogW(L"PANEL 胶卷结果丢弃 page=%u paths=%zu map=%zu %ls",
                                    r.pageIndex, m_imagePaths.size(), m_pathToIndex.size(),
                                    r.path.c_str());
                }
                continue;
            }
            slot = pathIt->second;
        }
        if (!r.valid || r.width <= 0 || r.height <= 0 || r.pixels.empty()) {
            if (QvNavDiag::On()) {
                QvNavDiag::LogW(L"PANEL 胶卷结果无效 slot=%u %dx%d px=%zu %ls", slot, r.width,
                                r.height, r.pixels.size(), r.path.c_str());
            }
            m_imageThumbCache[slot] = nullptr;
            m_imageThumbBg.erase(slot);
            continue;
        }
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        D2D1_SIZE_U size = D2D1::SizeU(r.width, r.height);
        ComPtr<ID2D1Bitmap> bmp;
        HRESULT hr = pRT->CreateBitmap(size, r.pixels.data(), r.stride, &props, &bmp);
        if (SUCCEEDED(hr)) {
            auto it = m_imageThumbCache.find(slot);
            if (it != m_imageThumbCache.end() && it->second) {
                it->second->Release();
            }
            m_imageThumbCache[slot] = bmp.Detach();
            m_imageThumbBg[slot] = { r.hasTransparency, r.adaptiveBgColor };
            m_needsRepaint = true;
        } else {
            if (QvNavDiag::On()) {
                QvNavDiag::LogW(L"PANEL 胶卷建图失败 slot=%u hr=0x%08X %dx%d %ls", slot,
                                (unsigned)hr, r.width, r.height, r.path.c_str());
            }
            m_imageThumbCache[slot] = nullptr;
            m_imageThumbBg.erase(slot);
        }
    }
    if (QvNavDiag::On()) {
        QvNavDiag::LogW(L"PANEL 胶卷收结果 this=%p %.1fms (本次=%zu)", (void*)this, QvNavDiag::Ms() - dbgResT0, dbgResCount);
    }
}

void ImageListThumbnailPanel::ProcessAsyncResults() {
    if (!m_currentRT) return;
    ProcessAsyncResults(m_currentRT);
}

// ============================================================================
// Async thumbnail loading — runs on background thread
// ============================================================================

void ImageListThumbnailPanel::ReorderThumbQueueByDistance() {
    if (m_currentImageIndex < 0) return;
    std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
    if (m_thumbQueue.size() < 2) return;
    // std::queue 不可遍历:整体倒出重排再装回。在途任务已被 worker 取走，不受影响
    std::vector<ThumbJob> jobs;
    jobs.reserve(m_thumbQueue.size());
    while (!m_thumbQueue.empty()) {
        jobs.push_back(std::move(m_thumbQueue.front()));
        m_thumbQueue.pop();
    }
    const int center = m_currentImageIndex;
    std::stable_sort(jobs.begin(), jobs.end(), [center](const ThumbJob& a, const ThumbJob& b) {
        const long long da = std::abs((long long)a.idx - center);
        const long long db = std::abs((long long)b.idx - center);
        if (da != db) return da < db;
        return a.idx > b.idx; // 同距离时先看下一张
    });
    for (auto& j : jobs) m_thumbQueue.push(std::move(j));
}

void ImageListThumbnailPanel::EnqueueThumb(uint32_t idx) {
    if (idx >= m_imagePaths.size()) return;
    // [防数据竞争] 主线程此刻快照路径与背景偏好,worker 只用快照不再读列表
    ThumbJob job;
    job.idx = idx;
    job.path = m_imagePaths[idx];
    job.wantTrans = QuickView::WantsTransparentBackground(job.path);
    std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
    if (m_thumbPending.count(job.path)) return;
    // [防重复排队] 必须先用路径登记再去移动入队：job 被 move 后 job.path 是空串，
    // 登记空串等于没去重，每个重绘帧都会把同一张图重复塞进队列
    m_thumbPending.insert(job.path);
    m_thumbQueue.push(std::move(job));
    m_thumbCV.notify_one();
}

void ImageListThumbnailPanel::SetSuspended(bool suspended) {
    if (m_thumbSuspended.exchange(suspended) == suspended) return;
    std::lock_guard<std::mutex> lock(m_thumbQueueMutex);
    ++m_suspendEpoch;
    m_thumbCV.notify_all();
}

void ImageListThumbnailPanel::ThumbWorkerLoop() {
    HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CImageLoader loader;
    loader.m_bPopulateCdrCache = false;
    {
        IWICImagingFactory* wf = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                       reinterpret_cast<void**>(&wf)))) {
            loader.Initialize(wf);
            wf->Release();
        }
    }

    while (m_thumbRunning) {
        ThumbJob job;
        {
            std::unique_lock<std::mutex> lock(m_thumbQueueMutex);
            // 挂起时休眠(即使队列非空);解除挂起/关机/新任务都会唤醒。
            // m_suspendEpoch 区分"解除挂起"与"仍在挂起",避免空转
            const uint64_t observedEpoch = m_suspendEpoch;
            m_thumbCV.wait(lock, [&] {
                if (!m_thumbRunning) return true;
                if (m_suspendEpoch != observedEpoch) return true;
                return !m_thumbSuspended.load(std::memory_order_relaxed) && !m_thumbQueue.empty();
            });
            if (!m_thumbRunning) break;
            if (m_thumbSuspended.load(std::memory_order_relaxed)) continue;
            if (m_thumbQueue.empty()) continue;
            job = std::move(m_thumbQueue.front());
            m_thumbQueue.pop();
        }

        AsyncThumbResult result;
        result.pageIndex = job.idx;
        result.path = std::move(job.path);

        CImageLoader::ThumbData thumbData;
        const double dbgThumbT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
        HRESULT hr = loader.LoadThumbnail(
            result.path.c_str(), kThumbnailTargetWidth, &thumbData, true, job.wantTrans);
        if (QvNavDiag::On()) {
            const double dbgThumbMs = QvNavDiag::Ms() - dbgThumbT0;
            if (dbgThumbMs >= 200.0) {
                QvNavDiag::LogW(L"THUMB %.1fms lane=filmstrip hr=0x%08X valid=%d %ls",
                                dbgThumbMs, (unsigned)hr, thumbData.isValid ? 1 : 0,
                                result.path.c_str());
            }
        }
        if (SUCCEEDED(hr) && thumbData.isValid && !thumbData.pixels.empty()) {
            result.pixels = std::move(thumbData.pixels);
            result.width = thumbData.width;
            result.height = thumbData.height;
            result.stride = thumbData.stride;
            result.valid = true;
            result.hasTransparency = thumbData.hasTransparency;
            result.adaptiveBgColor = thumbData.adaptiveBgColor;
        }

        {
            std::lock_guard<std::mutex> lock(m_thumbResultMutex);
            m_thumbResults.push_back(std::move(result));
        }

        if (m_hwnd) {
            PostMessage(m_hwnd, WM_IMAGE_THUMB_READY, 0, 0);
        }
    }

    if (SUCCEEDED(coInit)) CoUninitialize();
}
