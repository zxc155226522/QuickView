#include "pch.h"
#include "ImageListThumbnailPanel.h"
#include "GalleryOverlay.h"
#include "FileNavigator.h"
#include "FormatIcons.h"
#include "QvNavDiag.h"
#include "SupportedExtensions.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

extern float g_uiScale;
extern GalleryOverlay g_gallery;

ImageListThumbnailPanel::~ImageListThumbnailPanel() {
    DiscardDeviceResources();
}

void ImageListThumbnailPanel::InitializeEx(HWND hwnd, ThumbnailManager* pThumbMgr) {
    Initialize(hwnd);
    m_pThumbMgr = pThumbMgr;
}

void ImageListThumbnailPanel::ShowImageThumbnails(FileNavigator* nav, int currentIndex, uint32_t totalFiles) {
    const double dbgFnT0 = QvNavDiag::On() ? QvNavDiag::Ms() : 0.0;
    if (!nav || totalFiles == 0) {
        OnDocumentClosed();
        return;
    }

    const bool wasVisible = m_visible && m_isImageMode;
    const std::wstring& watchedDir = nav->GetWatchedDir();
    const bool sameDir = wasVisible && (m_navigator == nav) && (m_lastWatchedDir == watchedDir);

    m_visible = true;
    m_isImageMode = true;
    m_navigator = nav;
    m_currentImageIndex = currentIndex;
    m_totalImages = totalFiles;
    m_totalPages = totalFiles;
    m_currentPage = static_cast<uint32_t>(std::max(0, currentIndex));
    m_lastWatchedDir = watchedDir;

    if (!sameDir) {
        m_scrollY = 0.0f;
        m_targetScrollY = 0.0f;
        m_scrollX = 0.0f;
        m_targetScrollX = 0.0f;
    }
    ScrollToCurrentPage(true);

    if (QvNavDiag::On()) {
        QvNavDiag::LogW(L"PANEL 胶卷列表刷新 %.1fms (N=%u)", QvNavDiag::Ms() - dbgFnT0, totalFiles);
    }
}

void ImageListThumbnailPanel::OnDocumentClosed() {
    m_visible = false;
    m_isImageMode = false;
    m_totalPages = 0;
    m_currentPage = 0;
    m_navigator = nullptr;
    m_currentImageIndex = -1;
    m_totalImages = 0;
    m_lastWatchedDir.clear();
    m_scrollY = 0.0f;
    m_targetScrollY = 0.0f;
    m_scrollX = 0.0f;
    m_targetScrollX = 0.0f;
}

void ImageListThumbnailPanel::SetCurrentImageIndex(int index) {
    if (index < 0 || index >= static_cast<int>(m_totalImages)) return;
    if (m_currentImageIndex != index) {
        m_currentImageIndex = index;
        m_currentPage = static_cast<uint32_t>(index);
        ScrollToCurrentPage(false);
    }
}

uint32_t ImageListThumbnailPanel::GetAdaptiveBgColorForIndex(int index) const {
    if (index < 0 || !m_pThumbMgr || !m_navigator) return 0;
    if (static_cast<size_t>(index) >= m_navigator->Count()) return 0;
    const ImageID imgId = m_navigator->GetImageID(index);
    return m_pThumbMgr->GetAdaptiveBgColor(imgId);
}

ComPtr<ID2D1Bitmap> ImageListThumbnailPanel::GetItemBitmap(uint32_t index) {
    if (!m_pThumbMgr || !m_navigator || !m_currentRT || index >= m_navigator->Count()) {
        return nullptr;
    }
    const ImageID imgId = m_navigator->GetImageID(static_cast<int>(index));
    const std::wstring& path = m_navigator->GetFile(static_cast<int>(index));
    return m_pThumbMgr->GetThumbnail(imgId, path.c_str(), m_currentRT);
}

std::wstring ImageListThumbnailPanel::GetItemLabel(uint32_t index) const {
    if (m_navigator && index < m_navigator->Count()) {
        const std::wstring& path = m_navigator->GetFile(static_cast<int>(index));
        size_t slashPos = path.find_last_of(L"\\/");
        if (slashPos != std::wstring::npos && slashPos + 1 < path.size()) {
            return path.substr(slashPos + 1);
        }
        return path;
    }
    return L"";
}

std::wstring ImageListThumbnailPanel::GetItemFullPath(uint32_t index) const {
    if (m_navigator && index < m_navigator->Count()) {
        return m_navigator->GetFile(static_cast<int>(index));
    }
    return L"";
}

void ImageListThumbnailPanel::DrawItems(ID2D1RenderTarget* pRT) {
    if (!m_visible || !pRT || !m_navigator) return;
    const uint32_t itemCount = static_cast<uint32_t>((std::min)(
        static_cast<size_t>(m_totalImages), m_navigator->Count()));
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

        if (!isCurrentPage && isHovered && m_brushHover) {
            D2D1_ROUNDED_RECT hovRect = D2D1::RoundedRect(itemRect, 4.0f * g_uiScale, 4.0f * g_uiScale);
            pRT->FillRoundedRectangle(hovRect, m_brushHover.Get());
        }

        const D2D1_RECT_F thumbRect = GetThumbnailRect(itemRect);
        const std::wstring& path = m_navigator->GetFile(i);
        ComPtr<ID2D1Bitmap> pBitmap;
        ImageID imgId = 0;
        if (m_pThumbMgr) {
            imgId = m_navigator->GetImageID(i);
            pBitmap = m_pThumbMgr->GetThumbnail(imgId, path.c_str(), pRT);
        }

        if (pBitmap) {
            if (m_brushThumbnailBg) {
                uint32_t bg = m_pThumbMgr ? m_pThumbMgr->GetAdaptiveBgColor(imgId) : 0;
                if (bg == 0) bg = 0xFFF5F5F7;
                const float r = static_cast<float>((bg >> 16) & 0xFF) / 255.0f;
                const float g = static_cast<float>((bg >> 8) & 0xFF) / 255.0f;
                const float b = static_cast<float>(bg & 0xFF) / 255.0f;
                const D2D1_COLOR_F oldColor = m_brushThumbnailBg->GetColor();
                m_brushThumbnailBg->SetColor(D2D1::ColorF(r, g, b, 1.0f));
                D2D1_ROUNDED_RECT card = D2D1::RoundedRect(thumbRect, 3.0f * g_uiScale, 3.0f * g_uiScale);
                pRT->FillRoundedRectangle(card, m_brushThumbnailBg.Get());
                m_brushThumbnailBg->SetColor(oldColor);
            }

            const float pad = 2.5f * g_uiScale;
            const D2D1_RECT_F innerThumbRect = D2D1::RectF(
                thumbRect.left + pad, thumbRect.top + pad,
                thumbRect.right - pad, thumbRect.bottom - pad);
            const D2D1_SIZE_F bs = pBitmap->GetSize();
            const D2D1_RECT_F drawRect = FitRectInside(innerThumbRect, bs.width, bs.height);

            pRT->DrawBitmap(pBitmap.Get(), drawRect, 1.0f,
                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            if (m_brushThumbnailBg) {
                const D2D1_COLOR_F oldColor = m_brushThumbnailBg->GetColor();
                if (!path.empty() && QuickView::WantsTransparentBackground(path)) {
                    m_brushThumbnailBg->SetColor(D2D1::ColorF(0.96f, 0.96f, 0.97f, 1.0f));
                }
                D2D1_ROUNDED_RECT bgRect = D2D1::RoundedRect(thumbRect, 3.0f * g_uiScale, 3.0f * g_uiScale);
                pRT->FillRoundedRectangle(bgRect, m_brushThumbnailBg.Get());
                m_brushThumbnailBg->SetColor(oldColor);
            }
        }

        if (isCurrentPage && m_brushBorder) {
            D2D1_ROUNDED_RECT borderRect = D2D1::RoundedRect(thumbRect, 3.0f * g_uiScale, 3.0f * g_uiScale);
            pRT->DrawRoundedRectangle(borderRect, m_brushBorder.Get(), 2.0f * g_uiScale);
        }

        if (!path.empty()) {
            size_t dot = path.rfind(L'.');
            if (dot != std::wstring::npos && dot + 1 < path.size()) {
                std::wstring ext = path.substr(dot + 1);
                for (auto& c : ext) c = static_cast<wchar_t>(std::towupper(static_cast<wint_t>(c)));
                if (!ext.empty()) {
                    D2D1_COLOR_F clr = QuickView::BadgeColorFor(ext);
                    const float bw = (6.0f + 5.5f * static_cast<float>(ext.length())) * g_uiScale;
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
    return index;
}

void ImageListThumbnailPanel::OnUpdateThumbnailRequests() {
    if (!m_visible || m_totalImages == 0 || !m_navigator || !m_pThumbMgr) return;

    const int navCount = static_cast<int>((std::min)(
        static_cast<size_t>(m_totalImages), m_navigator->Count()));
    if (navCount <= 0) return;

    int visStart = 0;
    int visEnd = 0;
    if (m_panelSide == 3) {
        const float itemWidth = BottomItemStride();
        visStart = static_cast<int>(m_scrollX / itemWidth) - 2;
        visEnd = static_cast<int>((m_scrollX + m_panelWidth) / itemWidth) + 2;
    } else {
        const float itemHeight = kThumbnailTargetHeight * g_uiScale + kPageLabelHeight * g_uiScale + kItemSpacing;
        visStart = static_cast<int>(m_scrollY / itemHeight) - 2;
        visEnd = static_cast<int>((m_scrollY + m_panelHeight) / itemHeight) + 2;
    }

    visStart = std::max(0, visStart);
    visEnd = std::min(navCount - 1, visEnd);
    const int center = (visStart + visEnd) / 2;

    // Update viewport priority center when gallery overlay isn't driving it
    if (!g_gallery.IsVisible()) {
        m_pThumbMgr->UpdateOptimizedPriority(visStart, visEnd, center);
    }

    const int prefetchStart = std::max(0, visStart - kPrefetchPadding);
    const int prefetchEnd = std::min(navCount - 1, visEnd + kPrefetchPadding);

    for (int i = prefetchStart; i <= prefetchEnd; ++i) {
        const ImageID imgId = m_navigator->GetImageID(i);
        const std::wstring& path = m_navigator->GetFile(i);
        const bool visible = (i >= visStart && i <= visEnd);
        const int prio = (visible ? 0 : 10000) + std::abs(i - center);
        m_pThumbMgr->QueueRequest(imgId, path.c_str(), prio, i,
                                  static_cast<uint64_t>(m_navigator->GetFileSize(i)));
    }
}
