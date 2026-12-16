#pragma once
// ============================================================================
// ImageListThumbnailPanel.h
// Folder image thumbnails sidebar.
// Shares ThumbnailManager's worker pool and L1/L2 cache with GalleryOverlay.
// Visually distinct from PdfPageThumbnailPanel: green accent, "图片" title.
// ============================================================================

#include "ThumbnailPanelBase.h"
#include "ThumbnailManager.h"
#include "ImageTypes.h"

#include <string>
#include <vector>

class FileNavigator;

class ImageListThumbnailPanel : public ThumbnailPanelBase {
public:
    ImageListThumbnailPanel() = default;
    ~ImageListThumbnailPanel() override;

    // Lifecycle
    void InitializeEx(HWND hwnd, ThumbnailManager* pThumbMgr);

    // Image mode lifecycle
    void ShowImageThumbnails(FileNavigator* nav, int currentIndex, uint32_t totalFiles);
    void OnDocumentClosed();
    void SetCurrentImageIndex(int index);
    [[nodiscard]] bool IsImageMode() const { return m_isImageMode; }
    // [渐进扫描] 当前面板定位到的文件索引（用于判断列表刷新是否必要）
    [[nodiscard]] int GetCurrentImageIndex() const { return m_currentImageIndex; }

    // Legacy no-ops kept for caller compatibility (results are promoted on draw via ThumbnailManager)
    void ProcessAsyncResults(ID2D1RenderTarget* /*pRT*/) {}
    void ProcessAsyncResults() {}

    // [ThumbnailPanelBase] Full path of the item's file (context menu / tooltip) —
    // kept public so the main window can resolve the right-click target file
    std::wstring GetItemFullPath(uint32_t index) const override;

    // Get adaptive background color calculated for thumbnail (0 if not available)
    uint32_t GetAdaptiveBgColorForIndex(int index) const;

protected:
    // ThumbnailPanelBase interface
    void OnUpdateThumbnailRequests() override;
    void OnProcessThumbnailResults() override {}
    bool OnIsLoading() const override { return false; }
    void DrawItems(ID2D1RenderTarget* pRT) override;
    int OnItemClick(int index) override;
    void OnDeviceResourcesCreated() override {}
    void OnDeviceResourcesDiscarded() override {}
    void OnLayoutChanged() override {}

    uint32_t GetItemCount() const override { return m_totalImages; }
    ComPtr<ID2D1Bitmap> GetItemBitmap(uint32_t index) override;
    std::wstring GetItemLabel(uint32_t index) const override;
    const wchar_t* GetPanelTitle() const override { return L"图片"; }
    D2D1::ColorF GetAccentColor() const override { return D2D1::ColorF(0.23f, 0.80f, 0.40f); } // Green

private:
    static constexpr int kPrefetchPadding = 6;

    // Image mode state
    bool m_isImageMode = false;
    ThumbnailManager* m_pThumbMgr = nullptr;
    FileNavigator* m_navigator = nullptr;
    int m_currentImageIndex = -1;
    uint32_t m_totalImages = 0;
    std::vector<std::wstring> m_imagePaths;
};
