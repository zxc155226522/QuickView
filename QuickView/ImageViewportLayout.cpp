#include "pch.h"
#include "ImageViewportLayout.h"
#include "AppContext.h"
#include "GalleryOverlay.h"
#include "Toolbar.h"
#include "ThumbnailPanelBase.h"
#include "PdfPageThumbnailPanel.h"
#include "ImageListThumbnailPanel.h"

extern float g_uiScale;
extern GalleryOverlay g_gallery;
extern PdfPageThumbnailPanel g_pdfThumbPanel;
extern ImageListThumbnailPanel g_imageThumbPanel;
extern AppConfig g_config;

ImageViewportLayout ComputeImageViewportLayout(float windowWidth, float windowHeight) {
    const float safeWidth = (std::max)(1.0f, windowWidth);
    const float safeHeight = (std::max)(1.0f, windowHeight);
    const float padding = 0.0f;
    const float titleBarHeight = g_isFullScreen ? 0.0f : 36.0f * g_uiScale;
    const float galleryHeight = (!g_isFullScreen && g_gallery.IsPinned() && g_gallery.IsVisible())
        ? g_gallery.GetVisualHeight(safeHeight)
        : 0.0f;

    // [Split Panels] Calculate sidebar widths for both panels
    float leftSidebarWidth = 0.0f;
    float rightSidebarWidth = 0.0f;
    float bottomPanelHeight = 0.0f;

    // PDF panel
    if (g_pdfThumbPanel.IsVisible()) {
        int side = g_pdfThumbPanel.GetPanelSide();
        if (side == 1) leftSidebarWidth += g_pdfThumbPanel.GetWidth();
        else if (side == 0) rightSidebarWidth += g_pdfThumbPanel.GetWidth();
        else if (side == 3) bottomPanelHeight = (std::max)(bottomPanelHeight, g_pdfThumbPanel.GetBottomPanelHeight());
    }

    // Image panel
    if (g_imageThumbPanel.IsVisible()) {
        int side = g_imageThumbPanel.GetPanelSide();
        if (side == 1) leftSidebarWidth += g_imageThumbPanel.GetWidth();
        else if (side == 0) rightSidebarWidth += g_imageThumbPanel.GetWidth();
        else if (side == 3) bottomPanelHeight = (std::max)(bottomPanelHeight, g_imageThumbPanel.GetBottomPanelHeight());
    }

    // Always reserve bottom space for toolbar (non-fullscreen only)
    float toolbarReservedHeight = 0.0f;
    if (!g_isFullScreen && !g_toolbar.IsWindowTooNarrow()) {
        toolbarReservedHeight = g_toolbar.GetReservedHeight();
    }

    // Image area
    float horizontalMargin = g_isFullScreen ? 0.0f : padding;
    float topMargin = g_isFullScreen ? 0.0f : titleBarHeight + galleryHeight + padding;
    float bottomReserved = g_isFullScreen ? 0.0f : toolbarReservedHeight + bottomPanelHeight;

    ImageViewportLayout layout;
    // Left margin includes left sidebar(s)
    layout.Left = (std::min)(horizontalMargin, safeWidth - 1.0f) + leftSidebarWidth;
    // Right margin includes right sidebar(s)
    layout.Right = (std::max)(layout.Left + 1.0f, safeWidth - horizontalMargin - rightSidebarWidth);
    layout.Top = (std::min)(topMargin, safeHeight - 1.0f);
    layout.Bottom = (std::max)(layout.Top + 1.0f, safeHeight - bottomReserved);
    layout.Right = (std::min)(layout.Right, safeWidth);
    layout.Bottom = (std::min)(layout.Bottom, safeHeight);
    layout.Width = (std::max)(1.0f, layout.Right - layout.Left);
    layout.Height = (std::max)(1.0f, layout.Bottom - layout.Top);
    layout.CenterOffsetX = (layout.Left + layout.Right) * 0.5f - safeWidth * 0.5f;
    layout.CenterOffsetY = (layout.Top + layout.Bottom) * 0.5f - safeHeight * 0.5f;
    return layout;
}

D2D1_RECT_F ComputeMinimapSafeRect(float windowWidth, float windowHeight, int numPanes, int minimapIdx, bool showControls) {
    const float safeW = (std::max)(1.0f, windowWidth);
    const float safeH = (std::max)(1.0f, windowHeight);
    const float s = g_uiScale > 0.0f ? g_uiScale : 1.0f;

    D2D1_RECT_F r;
    if (numPanes == 2) {
        const float splitX = 0.5f * safeW;
        r = (minimapIdx == 1)
            ? D2D1::RectF(0.0f, 0.0f, splitX, safeH)
            : D2D1::RectF(splitX, 0.0f, safeW, safeH);
        if (!g_isFullScreen || showControls) {
            r.top = (std::max)(r.top, 36.0f * s);
        }
        if (g_toolbar.IsVisible() && !g_toolbar.IsWindowTooNarrow()) {
            r.bottom = (std::min)(r.bottom, safeH - g_toolbar.GetReservedHeight());
        }
    } else {
        // Single-pane: start from image viewport (in windowed mode this already excludes
        // title bar, pinned gallery, left/right multi-page PDF panel, toolbar + multi-page bar,
        // and bottom thumbnail strip).
        r = ComputeImageViewportLayout(safeW, safeH).Rect();
        if (g_isFullScreen) {
            if (showControls) {
                r.top = (std::max)(r.top, 36.0f * s);
            }
            if (g_pdfThumbPanel.IsVisible() && g_pdfThumbPanel.GetPanelSide() == 3) {
                r.bottom = (std::min)(r.bottom, g_pdfThumbPanel.GetPanelRect().top);
            }
            if (g_imageThumbPanel.IsVisible() && g_imageThumbPanel.GetPanelSide() == 3) {
                r.bottom = (std::min)(r.bottom, g_imageThumbPanel.GetPanelRect().top);
            }
            if (g_toolbar.IsVisible() && !g_toolbar.IsWindowTooNarrow()) {
                r.bottom = (std::min)(r.bottom, safeH - g_toolbar.GetReservedHeight());
            }
        } else if (g_toolbar.IsPdfPageBarVisible() && !g_toolbar.IsWindowTooNarrow()) {
            // Guarantee clearance above multi-page PDF page-turn bar
            r.bottom = (std::min)(r.bottom, safeH - g_toolbar.GetReservedHeight());
        }
    }

    if (r.right < r.left + 1.0f) r.right = r.left + 1.0f;
    if (r.bottom < r.top + 1.0f) r.bottom = r.top + 1.0f;
    return r;
}
