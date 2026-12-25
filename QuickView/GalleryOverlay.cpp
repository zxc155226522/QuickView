#include "pch.h"
#include "FormatBarColors.h"

#include "AppStrings.h"
#include "GalleryOverlay.h"
#include "Toolbar.h"
#include "ThumbnailManager.h"
#include "ImageTypes.h"
#include "FileNavigator.h"
#include "EditState.h"
#include "GeekContextMenu.h"
#include "UIRenderer.h"
#include <algorithm>
#include <cmath>
#include <cwctype>

namespace {
// 类型条配色：与 ThumbnailProvider 缩略图共用共享表（每格式一色系，鲜艳档）
D2D1_COLOR_F BadgeColorFor(const std::wstring& ext) {
    const uint32_t rgb = QuickView::FormatBarColors::ColorFor(ext);
    return D2D1::ColorF(((rgb >> 16) & 0xFF) / 255.0f,
                        ((rgb >> 8) & 0xFF) / 255.0f,
                        (rgb & 0xFF) / 255.0f, 1.0f);
}
}

extern void RequestRepaint(QuickView::PaintLayer layerMask);
extern AppConfig g_config;
extern HWND g_mainHwnd;
extern bool IsLightThemeActive();
extern float g_uiScale;
extern Toolbar g_toolbar;
extern RuntimeConfig g_runtime;
extern std::wstring& g_imagePath;
extern void SaveConfig();
extern D2D1_SIZE_F GetVisualImageSize();


GalleryOverlay::GalleryOverlay() {}

GalleryOverlay::~GalleryOverlay() {}

float GalleryOverlay::GetFilmCellSize() const {
    float preferredH = g_config.GalleryFilmstripHeight;
    
    if (!m_pNav || m_pNav->Count() == 0) return preferredH;
    
    // Get visual size of current image
    D2D1_SIZE_F imgSize = GetVisualImageSize();
    if (imgSize.width <= 0.0f || imgSize.height <= 0.0f) return preferredH;
    
    // Read window size from current context
    float winW = m_lastSize.width;
    float winH = m_lastSize.height;
    if (winW <= 0.0f || winH <= 0.0f) return preferredH;
    
    float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    float gapRatio = 0.10f;
    float extraPad = 3.0f * scale;
    float preferredStripH = (preferredH * (1.0f + 2.0f * gapRatio)) * scale + 2.0f * extraPad;
    
    float effWinH = winH - preferredStripH;
    if (effWinH < 1.0f) effWinH = 1.0f;
    
    float scaleW = winW / imgSize.width;
    float scaleH = effWinH / imgSize.height;
    
    // Only yield if height-constrained (narrow image)
    if (scaleH < scaleW) {
        // We want the image to occupy at least 55% of winH if possible
        float targetImgH = winH * 0.55f;
        // The remaining height for the filmstrip is winH - targetImgH
        float maxAllowedStripH = winH - targetImgH;
        
        // Convert to cell size
        float maxAllowedCellH = ((maxAllowedStripH - 2.0f * extraPad) / scale) / (1.0f + 2.0f * gapRatio);
        
        // Clamp between physical limit (80px) and preferred height
        float adaptiveH = (std::max)(80.0f, (std::min)(preferredH, maxAllowedCellH));
        return adaptiveH;
    }
    
    return preferredH;
}

void GalleryOverlay::Initialize(ThumbnailManager* pThumbMgr, FileNavigator* pNav) {
    m_pThumbMgr = pThumbMgr;
    m_pNav = pNav;
    // Restore persistent thumbnail size from config
    if (g_config.GalleryThumbnailSize > 0)
        m_preferredCellWidth = (float)std::clamp(g_config.GalleryThumbnailSize, 80, 300);
}

void GalleryOverlay::Open(int currentIndex, GalleryMode targetMode) {
    if (!m_pNav || m_pNav->Count() == 0) return;
    
    m_mode = targetMode;
    m_targetProgress = 1.0f;
    m_targetGridProgress = (targetMode == GalleryMode::FullGrid) ? 1.0f : 0.0f;
    m_selectedIndex = currentIndex;
    
    // Save and hide Info Panel (Only for FullGrid, keep open for Filmstrip)
    if (targetMode == GalleryMode::FullGrid && g_runtime.ShowInfoPanel) {
        m_restoreInfoPanel = true;
        g_runtime.ShowInfoPanel = false;
        g_toolbar.SetExifState(false);
        RequestRepaint(QuickView::PaintLayer::Static);
    }
    
    // Reset transient states
    m_scrollTop = 0.0f;
    m_scrollLeft = 0.0f;
    m_targetScrollLeft = -1.0f;
    m_hoverIndex = -1;
    m_velocityX = 0.0f;
    m_lastUserScrollTime = 0;
    m_recenterPending = false;
    m_needsEnsureVisible = true;
    m_dragYOffset = 0.0f;
    m_dismissalTimer = 0.0f;
    m_hoverDelayTimer = 0.0f;
    m_expandHoverTimer = 0.0f;
    m_isLButtonDown = false;
    m_dragMode = DragMode::None;
    
    RequestRepaint(QuickView::PaintLayer::Gallery);
}

void GalleryOverlay::Close(bool keepSelection) {
    m_targetProgress = 0.0f;
    m_targetGridProgress = 0.0f;
    m_mode = GalleryMode::Hidden;
    m_expandHoverTimer = 0.0f;
    m_gridSliderDragging = false;
    if (!keepSelection) {
        m_selectedIndex = -1;
    }
    if (m_pThumbMgr) m_pThumbMgr->ClearQueue();
    
    // Restore Info Panel if it was hidden on Open
    if (m_restoreInfoPanel) {
        g_runtime.ShowInfoPanel = true;
        m_restoreInfoPanel = false;
        g_toolbar.SetExifState(true);
        RequestRepaint(QuickView::PaintLayer::Static);
    }
    
    RequestRepaint(QuickView::PaintLayer::Gallery);
}

void GalleryOverlay::SetMode(GalleryMode mode) {
    if (m_mode == mode) return;
    m_mode = mode;
    m_targetGridProgress = (mode == GalleryMode::FullGrid) ? 1.0f : 0.0f;
    m_expandHoverTimer = 0.0f;
    m_bottomHintHover = false;
    RequestRepaint(QuickView::PaintLayer::Gallery);
}

void GalleryOverlay::Update(float deltaTime, HWND hwnd) {
    m_hwnd = hwnd;
    bool repaintNeeded = false;
    
    // 1. Transition Progress interpolation (Hidden <-> Filmstrip)
    if (fabsf(m_transitionProgress - m_targetProgress) > 0.001f) {
        float speed = g_config.GlassUIAnimations ? 12.0f : 100.0f;
        m_transitionProgress += (m_targetProgress - m_transitionProgress) * deltaTime * speed;
        if (m_transitionProgress < 0.001f) m_transitionProgress = 0.0f;
        if (m_transitionProgress > 0.999f) m_transitionProgress = 1.0f;
        repaintNeeded = true;
    }
    
    // 2. Grid Progress interpolation (Filmstrip <-> FullGrid)
    if (fabsf(m_gridProgress - m_targetGridProgress) > 0.001f) {
        float speed = g_config.GlassUIAnimations ? 10.0f : 100.0f;
        m_gridProgress += (m_targetGridProgress - m_gridProgress) * deltaTime * speed;
        if (m_gridProgress < 0.001f) m_gridProgress = 0.0f;
        if (m_gridProgress > 0.999f) m_gridProgress = 1.0f;
        repaintNeeded = true;
    }
    
    // 3. Physical Inertia for Horizontal Scroll
    if (!m_isLButtonDown && fabsf(m_velocityX) > 0.1f) {
        m_scrollLeft -= m_velocityX * deltaTime;
        m_velocityX *= powf(m_friction, deltaTime * 60.0f);
        
        if (m_scrollLeft < 0.0f) {
            m_scrollLeft = 0.0f;
            m_velocityX = 0.0f;
        }
        if (m_scrollLeft > m_maxScrollLeft) {
            m_scrollLeft = m_maxScrollLeft;
            m_velocityX = 0.0f;
        }
        m_targetScrollLeft = m_scrollLeft;
        repaintNeeded = true;
    } else if (m_gridProgress < 0.2f && !m_isLButtonDown) {
        // Smooth scroll interpolation for Filmstrip horizontal scrolling
        if (m_targetScrollLeft < 0.0f) {
            m_targetScrollLeft = m_scrollLeft;
        }
        if (fabsf(m_scrollLeft - m_targetScrollLeft) > 0.1f) {
            float speed = g_config.GlassUIAnimations ? 12.0f : 100.0f;
            m_scrollLeft += (m_targetScrollLeft - m_scrollLeft) * deltaTime * speed;
            m_scrollLeft = std::clamp(m_scrollLeft, 0.0f, m_maxScrollLeft);
            repaintNeeded = true;
        }
    } else {
        // Under manual dragging or non-filmstrip mode, keep target in sync
        m_targetScrollLeft = m_scrollLeft;
    }
    
    // 4. Alpha Transitions for Arrows & Visual Cues
    float targetLeftArrowAlpha = (m_arrowLeftHover && m_gridProgress < 0.2f) ? 1.0f : 0.0f;
    if (fabsf(m_arrowLeftAlpha - targetLeftArrowAlpha) > 0.01f) {
        m_arrowLeftAlpha += (targetLeftArrowAlpha - m_arrowLeftAlpha) * deltaTime * 12.0f;
        repaintNeeded = true;
    }
    
    float targetRightArrowAlpha = (m_arrowRightHover && m_gridProgress < 0.2f) ? 1.0f : 0.0f;
    if (fabsf(m_arrowRightAlpha - targetRightArrowAlpha) > 0.01f) {
        m_arrowRightAlpha += (targetRightArrowAlpha - m_arrowRightAlpha) * deltaTime * 12.0f;
        repaintNeeded = true;
    }
    
    float targetHintAlpha = m_bottomHintHover ? 1.0f : 0.35f;
    if (fabsf(m_bottomHintAlpha - targetHintAlpha) > 0.01f) {
        m_bottomHintAlpha += (targetHintAlpha - m_bottomHintAlpha) * deltaTime * 10.0f;
        repaintNeeded = true;
    }
    
    // 5. Grid columns zoom debounce
    if (m_isZooming) {
        m_zoomDebounceTimer -= deltaTime;
        if (m_zoomDebounceTimer <= 0.0f) {
            m_isZooming = false;
            SaveConfig(); // Persist changes once the user stops zooming
        }
        if (m_cols != m_targetCols) {
            m_cols = m_targetCols;
            repaintNeeded = true;
        }
    }
    
    // 6. Hover Hotspot Delay Timer (Trigger Mode 1)
    if (g_config.GalleryTriggerMode == 1 && m_hoveringHotspot && m_mode == GalleryMode::Hidden) {
        m_hoverDelayTimer += deltaTime;
        if (m_hoverDelayTimer >= g_config.GalleryDwellTime) { // Configurable dwell time
            Open(m_selectedIndex >= 0 ? m_selectedIndex : 0, GalleryMode::Filmstrip);
            m_hoverDelayTimer = 0.0f;
            m_hoveringHotspot = false;
        }
        repaintNeeded = true;
    } else if (!m_hoveringHotspot && m_hoverDelayTimer > 0.0f) {
        m_hoverDelayTimer -= deltaTime * 2.0f;
        if (m_hoverDelayTimer < 0.0f) m_hoverDelayTimer = 0.0f;
        repaintNeeded = true;
    }
    
    // 6c. Hover Expand logic (Mode 0 & 1)
    if ((g_config.GalleryTriggerMode == 0 || g_config.GalleryTriggerMode == 1) && 
        m_mode == GalleryMode::Filmstrip && m_bottomHintHover && m_gridProgress < 0.01f) {
        m_expandHoverTimer += deltaTime;
        if (m_expandHoverTimer >= g_config.GalleryDwellTime) { // Configurable dwell time for expand hotspot
            SetMode(GalleryMode::FullGrid);
            m_expandHoverTimer = 0.0f;
        }
        repaintNeeded = true;
    } else {
        m_expandHoverTimer = 0.0f;
    }
    
    // 7. Auto Dismissal Delay Timer with global physical cursor polling & tolerance
    if (m_mode != GalleryMode::Hidden) {
        float width = m_lastSize.width;
        float height = m_lastSize.height;
        if (width <= 0.0f) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            width = (float)(rc.right - rc.left);
            height = (float)(rc.bottom - rc.top);
        }
        
        float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
        float filmCellSize = GetFilmCellSize() * scale;
        float filmGap = filmCellSize * 0.10f;
        float filmPadding = filmGap + 3.0f * scale;
        float targetH = (m_mode == GalleryMode::FullGrid || m_targetGridProgress > 0.5f)
            ? height
            : (filmCellSize + 2.0f * filmPadding);
            
        float tolerance = 40.0f * scale;
            
        POINT screenPt;
        if (GetCursorPos(&screenPt)) {
            POINT clientPt = screenPt;
            ScreenToClient(hwnd, &clientPt);
            
            RECT rcClient;
            GetClientRect(hwnd, &rcClient);
            bool inClient = (clientPt.x >= 0 && clientPt.x <= (rcClient.right - rcClient.left) &&
                             clientPt.y >= 0 && clientPt.y <= (rcClient.bottom - rcClient.top));
            
            // Tolerance margins scaled by DPI around all sides of the gallery bounds, only active if mouse is still in the client area
            bool mouseInside = inClient && (clientPt.x >= -(int)tolerance && clientPt.x <= (int)(width + tolerance) &&
                                            clientPt.y >= -(int)tolerance && clientPt.y <= (int)(targetH + tolerance));
            if (mouseInside) {
                m_mouseInGallery = true;
                m_dismissalTimer = 0.0f;
            } else {
                m_mouseInGallery = false;
            }
        }
        
        // [Fix] When a context menu popup is active, freeze auto-dismiss entirely.
        // Running the fade-out animation while a DComp popup is open wastes GPU frames
        // and destabilizes the popup's DWM Acrylic/Mica backdrop composition.
        const bool menuOpen = QuickView::UI::Menu::GeekContextMenu::IsMenuOpen();
        if (menuOpen) {
            m_dismissalTimer = 0.0f;
            // Snap any in-progress fade to its target so we stop driving repaints.
            if (fabsf(m_transitionProgress - m_targetProgress) > 0.001f) {
                m_transitionProgress = m_targetProgress;
                m_gridProgress = m_targetGridProgress;
                repaintNeeded = true;
            }
        }

        extern bool g_isDraggingFilmstrip;
        if (!menuOpen && !m_mouseInGallery && !m_isPinned && !g_isDraggingFilmstrip && !g_imagePath.empty() && m_mode != GalleryMode::FullGrid && m_targetGridProgress < 0.5f) {
            m_dismissalTimer += deltaTime;
            if (m_dismissalTimer >= g_config.GalleryExitDelay) {
                Close(true);
                m_dismissalTimer = 0.0f;
            }
            repaintNeeded = true;
        }

        // 8. User scroll cooldown check (robust against idle demand-driven rendering)
        if (m_recenterPending && (GetTickCount() - m_lastUserScrollTime >= 3000)) {
            EnsureVisible(m_selectedIndex, m_lastSize, true);
            m_recenterPending = false;
            repaintNeeded = true;
        }

        // Sync gallery selection index with the navigator's current index if it changed in the background
        if (m_pNav) {
            int navIdx = m_pNav->Index();
            if (m_selectedIndex != navIdx) {
                m_selectedIndex = navIdx;
                // Only auto-center if user is not actively browsing the filmstrip (within 3 seconds)
                if (GetTickCount() - m_lastUserScrollTime >= 3000) {
                    EnsureVisible(m_selectedIndex, m_lastSize, true);
                    m_recenterPending = false;
                } else {
                    m_recenterPending = true;
                }
                repaintNeeded = true;
            }
        }
    }
    
    if (repaintNeeded) {
        RequestRepaint(QuickView::PaintLayer::Gallery);
        if (fabsf(m_transitionProgress - m_targetProgress) > 0.001f ||
            fabsf(m_gridProgress - m_targetGridProgress) > 0.001f) {
            RequestRepaint(QuickView::PaintLayer::Static);
        }
        if (m_mode == GalleryMode::Hidden) {
            RequestRepaint(QuickView::PaintLayer::Dynamic);
        }
        if (g_mainHwnd) {
            ::PostMessageW(g_mainHwnd, WM_APP + 4, 0, 0); // WM_DEFERRED_REPAINT
        }
    }
}

float GalleryOverlay::GetVisualHeight(float winH) const {
    float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    float cellSize = GetFilmCellSize() * scale;
    float filmGap = cellSize * 0.10f;
    float filmPadding = filmGap + 3.0f * scale;
    float filmstripH = cellSize + 2.0f * filmPadding;
    float gridH = winH;
    float currentH = filmstripH + (gridH - filmstripH) * m_gridProgress;
    return currentH * m_transitionProgress;
}

bool GalleryOverlay::HitTestArea(int x, int y, float winW, float winH) const {
    if (!IsVisible()) return false;
    float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    float cellSize = GetFilmCellSize() * scale;
    float filmGap = cellSize * 0.10f;
    float filmPadding = filmGap + 3.0f * scale;
    float targetH = (m_mode == GalleryMode::FullGrid || m_targetGridProgress > 0.5f)
        ? winH
        : (cellSize + 2.0f * filmPadding);
    // Outer bounds tolerance zone scaled by DPI to prevent mistriggering auto-hide at edges
    float tolerance = 40.0f * scale;
    return (x >= -(int)tolerance && x <= (int)(winW + tolerance) && y >= -(int)tolerance && y <= (int)(targetH + tolerance));
}

void GalleryOverlay::CreateDeviceResources(ID2D1RenderTarget* pDC) {
    if (!pDC) return;
    if (!m_brushBg) pDC->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &m_brushBg);
    if (!m_brushSelection) pDC->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::DodgerBlue), &m_brushSelection);
    if (!m_brushText) pDC->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &m_brushText);
    if (!m_brushOverlay) pDC->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.5f), &m_brushOverlay);
}

void GalleryOverlay::DiscardDeviceResources() {
    m_brushBg.Reset();
    m_brushSelection.Reset();
    m_brushText.Reset();
    m_brushOverlay.Reset();
    m_brushPinnedGradient.Reset();
    m_pinnedGradientStops.Reset();
    m_barGlossBrush.Reset();
    m_barStreakBrush.Reset();
    m_barColorBrushes.clear();
    m_barBrushDC = nullptr;
}

void GalleryOverlay::Render(ID2D1DeviceContext *pDC, const D2D1_SIZE_F &size,
                             ID2D1CommandList *pBgCmdList,
                             const D2D1_MATRIX_3X2_F &bgTransform) {
    if (!pDC || !m_pNav || m_pNav->Count() == 0) return;
    if (m_mode == GalleryMode::Hidden && m_transitionProgress <= 0.001f) return;

    // Ensure all D2D device brushes are initialized atomically regardless of render branches
    CreateDeviceResources(pDC);
    if (!IsVisible() || !m_pThumbMgr || !m_pNav) return;
    
    // Dynamic columns calculation based on preferred thumbnail size and available width
    float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    float currentPadding = PADDING * scale;
    float availWidth = size.width - currentPadding * 2;
    float gapRatio = 0.10f;
    float prefCellW = m_preferredCellWidth * scale;
    
    // Dynamic column limits to allow reaching physical min (80px) and max (300px) at all aspect ratios / resolutions
    int minCols = std::clamp((int)(availWidth / (300.0f * scale + 1e-5f)), 2, 12);
    int maxCols = std::clamp((int)(availWidth / (80.0f * scale + 1e-5f)), minCols, 32);
    
    m_cols = std::clamp((int)std::round((availWidth / prefCellW + gapRatio) / (1.0f + gapRatio)), minCols, maxCols);
    m_targetCols = m_cols;
    
    bool sizeChanged = (m_lastSize.width != size.width || m_lastSize.height != size.height);
    m_lastSize = size;
    if (sizeChanged && m_selectedIndex >= 0) {
        EnsureVisible(m_selectedIndex, size);
    }
    
    float galleryH = GetVisualHeight(size.height);
    if (galleryH <= 0.0f) return;
    
    // Calculate top/bottom reserved space for FullGrid layout: title bar on top, gallery bottom bar on bottom
    // Note: Main toolbar is hidden in FullGrid mode (see UIRenderer.cpp), so no need to reserve space for it
    float titleBarH = 36.0f * scale;
    float bottomBarH = (m_gridProgress > 0.5f) ? BOTTOM_BAR_HEIGHT * scale : 0.0f;
    float gridPad = 0.0f;
    // Extra top margin: the selected/hovered thumbnail's outline and enlarged
    // bounds must stay inside the clip region, otherwise the top border of the
    // first row gets cropped. Thumbnails start below this margin; the panel/clip
    // top sits at (m_gridTopOffset - thumbTopMargin).
    float thumbTopMargin = 8.0f * scale;
    m_gridTopOffset = titleBarH + gridPad + thumbTopMargin;
    m_gridBottomReserved = bottomBarH + gridPad;
    
    // Panel rect: in FullGrid mode, only cover the thumbnail container area (between title bar and bottom bar)
    float pTop = (m_gridTopOffset - thumbTopMargin) * m_gridProgress;
    float pBottom = galleryH - m_gridBottomReserved * m_gridProgress;
    if (pBottom < pTop + 1.0f) pBottom = pTop + 1.0f;
    D2D1_RECT_F panelRect = D2D1::RectF(0.0f, pTop, size.width, pBottom);
    
    // 1. D2D GeekGlass Background Rendering
    m_geekGlass.InitializeResources(pDC);
    QuickView::UI::GeekGlass::GeekGlassConfig glassConfig;
    glassConfig.panelBounds = panelRect;
    glassConfig.cornerRadius = 0.0f;
    glassConfig.enableGeekGlass = g_config.EnableGeekGlass;
    glassConfig.theme = IsLightThemeActive() ? QuickView::UI::GeekGlass::ThemeMode::Light : QuickView::UI::GeekGlass::ThemeMode::Dark;
    glassConfig.tintProfile = g_config.GlassTintProfile;
    
    // Boost gallery background opacity by a coefficient (e.g. 1.3x) to improve readability over complex image details.
    float galleryOpacityCoeff = 1.30f; 
    float boostedTintAlpha = (std::min)(1.0f, g_config.GlassTintAlpha * galleryOpacityCoeff);
    float boostedOpacity = (std::min)(1.0f, (g_config.GlassPanelsOpacity / 100.0f) * galleryOpacityCoeff);

    glassConfig.customTintColor = D2D1::ColorF(g_config.GlassCustomTintR, g_config.GlassCustomTintG, g_config.GlassCustomTintB, boostedTintAlpha);
    glassConfig.tintAlpha = boostedTintAlpha;
    glassConfig.specularOpacity = g_config.GlassSpecularOpacity;
    glassConfig.blurStandardDeviation = g_config.GlassBlurSigma * g_uiScale * m_transitionProgress;
    glassConfig.opacity = boostedOpacity * m_transitionProgress;
    glassConfig.strokeWeight = g_config.GetVectorStrokeWeight();
    glassConfig.shadowOpacity = g_config.GlassShadowOpacity;
    glassConfig.pBackgroundCommandList = pBgCmdList;
    glassConfig.backgroundTransform = bgTransform;
    
    bool isPinnedFilmstrip = (m_isPinned && m_mode == GalleryMode::Filmstrip);
    bool isLight = IsLightThemeActive();

    if (isPinnedFilmstrip) {
        // [Pinned Filmstrip Mode] Ambient Cyber Gradient Injection (3% Cold Slate / Cyber Blue Mist)
        // When pinned, the main image shifts down below galleryH, leaving a black void in pBgCmdList.
        // Instead of sampling the black void which turns the glass dark/dirty, we render a high-end ambient gradient base.
        if (!m_brushPinnedGradient || m_pinnedGradientIsLight != isLight || fabsf(m_pinnedGradientHeight - galleryH) > 1.0f) {
            m_pinnedGradientStops.Reset();
            m_brushPinnedGradient.Reset();

            D2D1_GRADIENT_STOP stops[3];
            if (isLight) {
                // [High-End Cyber-Mica 3-Stop Gradient - Light Mode] Glacier Aurora Crystal
                // Top: Crisp Glacier Specular Shine (99% White with subtle ice tint)
                stops[0].position = 0.0f;
                stops[0].color = D2D1::ColorF(0.990f, 0.992f, 1.000f, 1.0f);
                // Middle: Refined Cool Cyber-Slate Glass Core
                stops[1].position = 0.42f;
                stops[1].color = D2D1::ColorF(0.915f, 0.935f, 0.970f, 1.0f);
                // Bottom: Deep Structural Cyan-Titanium Edge providing noticeable 3D levitation
                stops[2].position = 1.0f;
                stops[2].color = D2D1::ColorF(0.825f, 0.855f, 0.910f, 1.0f);
            } else {
                // [High-End Cyber-Mica 3-Stop Gradient - Dark Mode] Midnight Titanium Cyber-Mica
                // Top: Cyan-Titanium Crest reflecting top ambient lighting
                stops[0].position = 0.0f;
                stops[0].color = D2D1::ColorF(0.145f, 0.165f, 0.220f, 1.0f);
                // Middle: Deep Cyber-Blue Obsidian Core (atmospheric & durable)
                stops[1].position = 0.38f;
                stops[1].color = D2D1::ColorF(0.088f, 0.105f, 0.150f, 1.0f);
                // Bottom: Heavy Deep Space Void anchoring the suspended top band
                stops[2].position = 1.0f;
                stops[2].color = D2D1::ColorF(0.035f, 0.040f, 0.060f, 1.0f);
            }

            pDC->CreateGradientStopCollection(stops, 3, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &m_pinnedGradientStops);
            if (m_pinnedGradientStops) {
                pDC->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, galleryH)),
                    D2D1::BrushProperties(),
                    m_pinnedGradientStops.Get(),
                    &m_brushPinnedGradient
                );
                m_pinnedGradientIsLight = isLight;
                m_pinnedGradientHeight = galleryH;
            }
        }

        if (m_brushPinnedGradient) {
            m_brushPinnedGradient->SetOpacity(m_transitionProgress);
            pDC->FillRectangle(panelRect, m_brushPinnedGradient.Get());
        }

        // Apply GeekGlass toppings (specular border, vector stroke, lighting reflections) on top of the ambient gradient
        if (g_config.EnableGeekGlass) {
            m_geekGlass.DrawGeekGlassToppings(pDC, glassConfig);
        }
    } else {
        // [Floating Mode] Normal GeekGlass sampling from background image
        m_geekGlass.DrawGeekGlassPanel(pDC, glassConfig);
        
        // Setup brushes
        if (!m_brushBg) pDC->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &m_brushBg);
        
        D2D1_COLOR_F bgClr = isLight ? D2D1::ColorF(0.95f, 0.95f, 0.97f, 1.0f) : D2D1::ColorF(0.08f, 0.08f, 0.10f, 1.0f);
        
        // Material Boost Fill - only if GeekGlass is enabled (matches InfoPanel and Toolbar)
        if (g_config.EnableGeekGlass) {
            m_brushBg->SetColor(bgClr);
            m_brushBg->SetOpacity(glassConfig.opacity);
            pDC->FillRectangle(panelRect, m_brushBg.Get());
            
            m_geekGlass.DrawGeekGlassToppings(pDC, glassConfig);
        }
    }

    if (!m_brushSelection) pDC->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::DodgerBlue), &m_brushSelection);
    if (!m_brushText) pDC->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &m_brushText);
    if (!m_brushOverlay) pDC->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.5f), &m_brushOverlay);

    bool isLightForText = IsLightThemeActive();
    D2D1_COLOR_F txtClr = isLightForText ? D2D1::ColorF(0.12f, 0.12f, 0.15f, 1.0f) : D2D1::ColorF(D2D1::ColorF::White);
    D2D1_COLOR_F accClr = isLightForText ? D2D1::ColorF(0.0f, 0.45f, 0.9f, 1.0f) : D2D1::ColorF(D2D1::ColorF::DodgerBlue);
    
    m_brushSelection->SetColor(accClr);
    m_brushText->SetColor(txtClr);
    
    // 2. Text Format Initialization
    static float lastScale = 0.0f;
    if (fabsf(lastScale - g_uiScale) >= 0.001f) {
        m_textFormat.Reset();
        m_textFormatStats.Reset();
        m_textFormatOSD.Reset();
        m_textFormatBadge.Reset();
        m_textFormatBar.Reset();
        m_barEllipsis.Reset();
        m_barFonts.clear();
        m_barLabelWidths.clear();
        lastScale = g_uiScale;
    }
    if (!m_dwriteFactory) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(m_dwriteFactory.GetAddressOf()));
    }
    if (m_dwriteFactory && !m_textFormat) {
        m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f * g_uiScale, AppStrings::CurrentLocale, &m_textFormat);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 10.0f * g_uiScale, AppStrings::CurrentLocale, &m_textFormatStats);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 20.0f * g_uiScale, AppStrings::CurrentLocale, &m_textFormatOSD);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 9.0f * g_uiScale, AppStrings::CurrentLocale, &m_textFormatBadge);
        if (m_textFormatBadge) {
            m_textFormatBadge->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_textFormatBadge->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.0f * g_uiScale, AppStrings::CurrentLocale, &m_textFormatBar);
        if (m_textFormatBar) {
            m_textFormatBar->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_textFormatBar->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_textFormatBar->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            // 窄格子（物理最小 80px）放不下长标签（如 JPEG+CR3）时省略号收尾，绝不溢出到邻格
            if (SUCCEEDED(m_dwriteFactory->CreateEllipsisTrimmingSign(m_textFormatBar.Get(), &m_barEllipsis))) {
                DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                m_textFormatBar->SetTrimming(&trim, m_barEllipsis.Get());
            }
        }
    }
    
    size_t count = m_pNav->Count();
    if (count == 0) return;
    
    // Save state
    D2D1_MATRIX_3X2_F originalTransform;
    pDC->GetTransform(&originalTransform);
    
    // 3. Layout calculation & Interpolation
    // 3. Layout calculation & Interpolation
    int gridCols = m_cols;
    if (gridCols < 1) gridCols = 1;
    
    // Dynamic GAP based on cell size to maintain spatial feel during zoom
    float gridCellW = availWidth / (gridCols + (gridCols - 1) * gapRatio);
    float gridGap = gridCellW * gapRatio;
    
    float filmCellW = GetFilmCellSize() * scale;
    float filmGap = filmCellW * gapRatio;
    
    float currentGap = filmGap + (gridGap - filmGap) * m_gridProgress;
    float gridCellH = gridCellW;
    m_cellHeight = gridCellH;
    
    float gridViewportH = size.height - m_gridTopOffset - m_gridBottomReserved;
    if (gridViewportH < 1.0f) gridViewportH = 1.0f;
    
    int gridRows = (int)((count + gridCols - 1) / gridCols);
    m_maxScroll = std::max(0.0f, gridRows * (gridCellH + currentGap) - currentGap - gridViewportH);
    
    float filmLeftMargin = FILM_LEFT_MARGIN * scale;
    m_maxScrollLeft = std::max(0.0f, filmLeftMargin * 2.0f + count * (filmCellW + currentGap) - currentGap - size.width);
    
    // If newly opened or size changed, ensure selection is visible (centered)
    if (m_needsEnsureVisible && m_selectedIndex >= 0) {
        EnsureVisible(m_selectedIndex, size, false);
        m_needsEnsureVisible = false;
    }
    
    // Keep scroll offsets in bounds
    m_scrollTop = std::clamp(m_scrollTop, 0.0f, m_maxScroll);
    m_scrollLeft = std::clamp(m_scrollLeft, 0.0f, m_maxScrollLeft);
    
    // Virtualization: compute the actual visible index range [visStart, visEnd]
    // instead of iterating all files. This is the key fix for scroll lag.
    int visStart = 0;
    int visEnd = (int)count - 1;
    {
        // Filmstrip mode: horizontal layout, item i at x = filmLeftMargin + i*(cellW+gap) - scrollLeft
        if (m_gridProgress < 0.5f) {
            float filmCellW2 = filmCellW + currentGap;
            if (filmCellW2 > 0.5f) {
                float visLeft = m_scrollLeft - filmLeftMargin - currentGap;
                float visRight = visLeft + size.width + currentGap * 2.0f;
                visStart = (int)std::max(0.0f, std::floor(visLeft / filmCellW2)) - 2;
                visEnd = (int)std::min((float)count - 1.0f, std::ceil(visRight / filmCellW2)) + 2;
            }
        } else {
            // Grid mode: vertical scroll, each row has gridCols items
            float gridStep = gridCellH + currentGap;
            if (gridStep > 0.5f && gridCols > 0) {
                float visTop = m_scrollTop - currentGap;
                float visBottom = visTop + gridViewportH + currentGap * 2.0f;
                int rowStart = (int)std::max(0.0f, std::floor(visTop / gridStep)) - 1;
                int rowEnd = (int)std::min((float)gridRows - 1.0f, std::ceil(visBottom / gridStep)) + 1;
                visStart = rowStart * gridCols;
                visEnd = std::min((int)count - 1, (rowEnd + 1) * gridCols - 1);
            }
        }
        visStart = std::max(0, visStart);
        visEnd = std::min((int)count - 1, visEnd);
        // Safety fallback
        if (visStart > visEnd) { visStart = 0; visEnd = (int)count - 1; }
    }
    // Prioritize thumbnail loading around the current visible viewport center
    // (not m_selectedIndex, which may be hundreds of items away while scrolling).
    const int centerIdx = (visStart + visEnd) / 2;
    m_pThumbMgr->UpdateOptimizedPriority(visStart, visEnd, centerIdx);
    
    // Clip drawing area to the visual panel area
    pDC->PushAxisAlignedClip(panelRect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    
    // Clip thumbnails to scrollable region (to avoid overlapping Pin button and arrows)
    // Add scaled buffer on left/right to ensure selection DodgerBlue outline is not clipped
    float currentLeftMargin = filmLeftMargin + (currentPadding - filmLeftMargin) * m_gridProgress;
    // In FullGrid mode, clip to the viewport between title bar and toolbar
    float clipTop = (m_gridTopOffset - thumbTopMargin) * m_gridProgress;
    float clipBottom = galleryH - m_gridBottomReserved * m_gridProgress;
    if (clipBottom < clipTop + 1.0f) clipBottom = clipTop + 1.0f;
    D2D1_RECT_F thumbsClip = D2D1::RectF(currentLeftMargin - 6.0f * scale, clipTop, size.width - currentLeftMargin + 6.0f * scale, clipBottom);
    pDC->PushAxisAlignedClip(thumbsClip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    
    // Per-frame queue budget: counts only truly new requests (already cached/queued items are free).
    int frameQueueBudget = 96;

    // [v6.0.8] Pre-compute extension badges for visible range to avoid per-item
    // per-frame string operations (rfind + substr + towupper + BadgeColorFor).
    struct BadgeInfo {
        std::wstring label;
        D2D1_COLOR_F color;
        bool valid = false;
    };
    std::vector<BadgeInfo> visBadges;
    if (visEnd >= visStart) {
        visBadges.resize(visEnd - visStart + 1);
        for (int i = visStart; i <= visEnd; ++i) {
            const std::wstring& path = m_pNav->GetFile(i);
            BadgeInfo& bi = visBadges[i - visStart];
            if (size_t dot = path.rfind(L'.'); dot != std::wstring::npos) {
                std::wstring ext = path.substr(dot + 1);
                for (auto& c : ext) c = (wchar_t)std::towupper((wint_t)c);
                if (!ext.empty()) {
                    ImageID imgId = m_pNav->GetImageID(i);
                    if (const FileNavigator::PairedRaw* pairedRaw = m_pNav->GetPairedRaw(imgId))
                        bi.label = ext + FileNavigator::PairedRawLabel(*pairedRaw);
                    else
                        bi.label = ext;
                    bi.color = BadgeColorFor(ext);
                    bi.valid = true;
                }
            }
        }
    }

    // Single item draw lambda to keep Z-Order multipass loops clean and hyper-efficient
    auto drawItem = [&](int i) {
        D2D1_RECT_F cellRect = GetItemRect(i, size.width);
        
        // Frustum Culling check
        if (cellRect.right < 0.0f || cellRect.left > size.width || cellRect.bottom < 0.0f || cellRect.top > galleryH) {
            return; // Skip out of bounds thumbnails
        }
        
        // Adaptive non-linear hover/selection expansion:
        // Capping the maximum physical expansion pixels prevents giant thumbnails from ballooning and overlapping neighbors excessively
        float cw = cellRect.right - cellRect.left;
        float ch = cellRect.bottom - cellRect.top;
        // 顶部类型条高度（小格子收窄到 20px）
        const float barH = (ch < 110.0f * scale ? 20.0f : 25.0f) * scale;
        float expandW = 0.0f;
        float expandH = 0.0f;
        
        if (i == m_hoverIndex) {
            // Dynamic cap based on gap to prevent overlapping adjacent thumbnails
            float maxExpand = currentGap * 0.45f; 
            expandW = (std::min)(cw * 0.05f, maxExpand);
            expandH = (std::min)(ch * 0.05f, maxExpand);
        } else if (i == m_selectedIndex) {
            float maxExpandSelected = currentGap * 0.15f; 
            expandW = (std::min)(cw * 0.02f, maxExpandSelected);
            expandH = (std::min)(ch * 0.02f, maxExpandSelected);
        }
        
        // Clamp the expansion so the selection outline / enlarged thumbnail never
        // crosses the thumbsClip boundary (with clearance for the selection
        // border). Prevents the top/bottom/side edges from cropping the selected
        // or hovered thumbnail when it expands.
        float borderClearance = 1.5f * scale + 1.0f * scale; // borderOffset 1.5 + half borderWidth 1.0
        if (cellRect.top - thumbsClip.top < expandH + borderClearance)
            expandH = std::max(0.0f, cellRect.top - thumbsClip.top - borderClearance);
        if (thumbsClip.bottom - cellRect.bottom < expandH + borderClearance)
            expandH = std::min(expandH, std::max(0.0f, thumbsClip.bottom - cellRect.bottom - borderClearance));
        if (cellRect.left - thumbsClip.left < expandW + borderClearance)
            expandW = std::max(0.0f, cellRect.left - thumbsClip.left - borderClearance);
        if (thumbsClip.right - cellRect.right < expandW + borderClearance)
            expandW = std::min(expandW, std::max(0.0f, thumbsClip.right - cellRect.right - borderClearance));

        if (expandW > 0.0f || expandH > 0.0f) {
            cellRect.left -= expandW;
            cellRect.top -= expandH;
            cellRect.right += expandW;
            cellRect.bottom += expandH;
        }
        

        // Selection border (rounded, DodgerBlue/Accent, single crisp ring)
        if (i == m_selectedIndex) {
            float borderOffset = 1.5f * scale;
            float borderRadius = 6.5f * scale;
            float borderWidth = 2.0f * scale;
            m_brushSelection->SetOpacity(1.0f * m_transitionProgress);
            pDC->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(cellRect.left - borderOffset, cellRect.top - borderOffset, cellRect.right + borderOffset, cellRect.bottom + borderOffset), borderRadius, borderRadius),
                m_brushSelection.Get(), borderWidth);
            m_brushSelection->SetOpacity(1.0f);
        }
        
        // Draw thumbnail
        ImageID imgId = m_pNav->GetImageID(i);
        const std::wstring& path = m_pNav->GetFile(i);
        auto bmp = m_pThumbMgr->GetThumbnail(imgId, path.c_str(), pDC);
        
        if (bmp) {
            D2D1_SIZE_F bmpSize = bmp->GetSize();
            float cellW = cellRect.right - cellRect.left;
            float cellH = cellRect.bottom - cellRect.top;

            // Inner padding so image doesn't touch cell edges（图片让出顶部类型条）
            float innerPad = 3.0f * scale;
            float innerW = cellW - innerPad * 2.0f;
            float innerH = cellH - barH - innerPad * 2.0f;
            if (innerW < 1.0f) innerW = 1.0f;
            if (innerH < 1.0f) innerH = 1.0f;

            // 1. Fill cell background (for letterboxing / pillarboxing)
            // [Adaptive Contrast Background] 对透明背景图像（如黑字/白字/黑白线稿）应用实测最佳反衬卡片底
            D2D1_COLOR_F bgClr = isLight ? D2D1::ColorF(0.88f, 0.88f, 0.90f, 1.0f) : D2D1::ColorF(0.22f, 0.22f, 0.24f, 1.0f);
            const uint32_t adaptiveBg = m_pThumbMgr ? m_pThumbMgr->GetAdaptiveBgColor(imgId) : 0;
            const bool hasTrans = m_pThumbMgr ? m_pThumbMgr->HasTransparency(imgId) : false;
            const bool wantsTrans = QuickView::WantsTransparentBackground(path);
            if (adaptiveBg != 0) {
                const float ar = static_cast<float>((adaptiveBg >> 16) & 0xFF) / 255.0f;
                const float ag = static_cast<float>((adaptiveBg >> 8) & 0xFF) / 255.0f;
                const float ab = static_cast<float>(adaptiveBg & 0xFF) / 255.0f;
                bgClr = D2D1::ColorF(ar, ag, ab, 1.0f);
            } else if (hasTrans || wantsTrans) {
                // 透明图像自适应底未就绪时默认优先采用亮白微灰（#F5F5F7），确保黑字100%可见
                bgClr = D2D1::ColorF(0.96f, 0.96f, 0.97f, 1.0f);
            }
            bgClr.a *= m_transitionProgress;
            m_brushBg->SetColor(bgClr);
            m_brushBg->SetOpacity(1.0f);
            pDC->FillRoundedRectangle(D2D1::RoundedRect(cellRect, 6.0f * scale, 6.0f * scale), m_brushBg.Get());

            if (bmpSize.width > 0.0f && bmpSize.height > 0.0f) {
                // 2. Calculate fit rect (contain mode - preserve aspect ratio)
                float fitScaleVal = std::min(innerW / bmpSize.width, innerH / bmpSize.height);
                float drawW = bmpSize.width * fitScaleVal;
                float drawH = bmpSize.height * fitScaleVal;
                float fitX = cellRect.left + innerPad + (innerW - drawW) * 0.5f;
                float fitY = cellRect.top + barH + innerPad + (innerH - drawH) * 0.5f;
                D2D1_RECT_F fitRect = D2D1::RectF(fitX, fitY, fitX + drawW, fitY + drawH);

                // [v6.0.8] Use DrawBitmap instead of CreateBitmapBrush + FillRoundedRectangle.
                // This avoids creating a D2D brush resource per item per frame (GPU allocation).
                // The rounded-corner effect is approximated by the cell background fill.
                pDC->DrawBitmap(bmp.Get(), &fitRect, m_transitionProgress, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);

                // 4. Draw thin border around thumbnail
                D2D1_COLOR_F borderClr = isLight
                    ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.15f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f);
                borderClr.a *= m_transitionProgress;
                m_brushBg->SetColor(borderClr);
                m_brushBg->SetOpacity(1.0f);
                pDC->DrawRoundedRectangle(D2D1::RoundedRect(fitRect, 4.0f * scale, 4.0f * scale), m_brushBg.Get(), 1.0f * scale);
            }
        } else {
            // Draw placeholder box (matching 6px rounded corners)
            if (m_brushBg) {
                D2D1_COLOR_F phBase = isLight ? D2D1::ColorF(0.85f, 0.85f, 0.85f, 1.0f) : D2D1::ColorF(0.2f, 0.2f, 0.2f, 1.0f);
                if (QuickView::WantsTransparentBackground(path)) {
                    phBase = D2D1::ColorF(0.95f, 0.95f, 0.97f, 1.0f);
                }
                phBase.a *= m_transitionProgress;
                
                m_brushBg->SetColor(phBase);
                m_brushBg->SetOpacity(1.0f);
                pDC->FillRoundedRectangle(D2D1::RoundedRect(cellRect, 6.0f * scale, 6.0f * scale), m_brushBg.Get());
            }
            
            // Queue request only if NOT actively columns-zooming (performance LOD)
            if (!m_isZooming && frameQueueBudget > 0) {
                int prio = std::abs(i - centerIdx);
                if (m_pThumbMgr->QueueRequest(imgId, path.c_str(), prio, i,
                                              static_cast<uint64_t>(m_pNav->GetFileSize(i)))) {
                    --frameQueueBudget;
                }
            }
        }
        // [类型条] 顶部整宽实色玻璃条：每格式一色 + 反光高光（效果图 v2 定稿）
        {
            int bi = i - visStart;
            if (bi >= 0 && bi < (int)visBadges.size() && visBadges[bi].valid) {
                const auto& badgeInfo = visBadges[bi];
                DrawGlassTypeBar(pDC, cellRect, badgeInfo.label, badgeInfo.color, scale, barH, m_transitionProgress);
            }
        }
    };
    
    // Phase 1: Draw all standard (non-selected, non-hovered) thumbnails first
    // [v6.0.7] Only iterate the visible range instead of all files to fix scroll lag
    for (int i = visStart; i <= visEnd; ++i) {
        if (i != m_selectedIndex && i != m_hoverIndex) {
            drawItem(i);
        }
    }
    
    // Phase 2: Draw the selected item above normal items
    if (m_selectedIndex >= 0 && m_selectedIndex < (int)count && m_selectedIndex != m_hoverIndex) {
        drawItem(m_selectedIndex);
    }
    
    // Phase 3: Draw the hovered (enlarged) item on TOP of everything to guarantee it overlaps adjacent items without cutoff
    if (m_hoverIndex >= 0 && m_hoverIndex < (int)count) {
        drawItem(m_hoverIndex);
    }

    // Prefetch adjacent items just outside the visible viewport when budget remains
    if (!m_isZooming && frameQueueBudget > 0 && m_pThumbMgr) {
        constexpr int kPrefetchCount = 12;
        for (int offset = 1; offset <= kPrefetchCount && frameQueueBudget > 0; ++offset) {
            const int afterIdx = visEnd + offset;
            if (afterIdx < static_cast<int>(count)) {
                if (m_pThumbMgr->QueueRequest(m_pNav->GetImageID(afterIdx), m_pNav->GetFile(afterIdx).c_str(),
                                              10000 + offset, afterIdx,
                                              static_cast<uint64_t>(m_pNav->GetFileSize(afterIdx)))) {
                    --frameQueueBudget;
                }
            }
            const int beforeIdx = visStart - offset;
            if (beforeIdx >= 0 && frameQueueBudget > 0) {
                if (m_pThumbMgr->QueueRequest(m_pNav->GetImageID(beforeIdx), m_pNav->GetFile(beforeIdx).c_str(),
                                              10000 + offset, beforeIdx,
                                              static_cast<uint64_t>(m_pNav->GetFileSize(beforeIdx)))) {
                    --frameQueueBudget;
                }
            }
        }
    }
    
    pDC->PopAxisAlignedClip(); // Pop thumbsClip
    
    // 4. Hover Tooltip Rendering
    if (m_hoverIndex >= 0 && m_hoverIndex < (int)count) {
        D2D1_RECT_F cellRect = GetItemRect(m_hoverIndex, size.width);
        
        if (cellRect.right >= 0.0f && cellRect.left <= size.width && cellRect.bottom >= 0.0f && cellRect.top <= galleryH) {
            ImageID imgId = m_pNav->GetImageID(m_hoverIndex);
            ThumbnailManager::ImageInfo info = m_pThumbMgr->GetImageInfo(imgId);
            const std::wstring& path = m_pNav->GetFile(m_hoverIndex);
            size_t lastSlash = path.find_last_of(L"\\/");
            std::wstring_view filename = (lastSlash != std::wstring::npos) ? std::wstring_view(path).substr(lastSlash + 1) : std::wstring_view(path);
            
            std::wstring filenameStr(filename);
            wchar_t statsBuf[128];
            if (info.isValid) {
                if (info.isFailed) {
                    swprintf_s(statsBuf, L"Failed to load");
                } else {
                    swprintf_s(statsBuf, L"%d x %d  •  %I64u KB", info.origWidth, info.origHeight, info.fileSize / 1024);
                }
            } else {
                swprintf_s(statsBuf, L"Loading...");
            }
            // [RAW+JPEG Pairing] Flag the hidden RAW in the hover stats
            if (const FileNavigator::PairedRaw* pairedRaw = m_pNav->GetPairedRaw(imgId); pairedRaw && !info.isFailed) {
                wcscat_s(statsBuf, L"  •  ");
                wcscat_s(statsBuf, FileNavigator::PairedRawLabel(*pairedRaw).c_str());
            }

            // [UX Fix] Auto-fit width based on content (filename and info text) using DWrite text layout measurements
            float wName = 0.0f;
            float wStats = 0.0f;
            if (m_dwriteFactory) {
                ComPtr<IDWriteTextLayout> layoutName, layoutStats;
                if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(filenameStr.c_str(), (UINT32)filenameStr.length(), m_textFormat.Get(), 1000.0f * g_uiScale, 100.0f * g_uiScale, &layoutName))) {
                    DWRITE_TEXT_METRICS m = {};
                    if (SUCCEEDED(layoutName->GetMetrics(&m))) wName = m.width;
                }
                if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(statsBuf, (UINT32)wcslen(statsBuf), m_textFormatStats.Get(), 1000.0f * g_uiScale, 100.0f * g_uiScale, &layoutStats))) {
                    DWRITE_TEXT_METRICS m = {};
                    if (SUCCEEDED(layoutStats->GetMetrics(&m))) wStats = m.width;
                }
            }
            if (wName <= 0.0f) wName = filenameStr.length() * 8.0f * g_uiScale;
            if (wStats <= 0.0f) wStats = wcslen(statsBuf) * 7.0f * g_uiScale;

            float maxTooltipW = 240.0f * g_uiScale;
            float textPadding = 24.0f * g_uiScale; // 12px padding on each side
            float measuredW = (std::max)(wName, wStats) + textPadding;
            float tooltipW = (std::min)(maxTooltipW, measuredW);
            float tooltipH = 54.0f * g_uiScale;

            extern std::unique_ptr<UIRenderer> g_uiRenderer;
            if (g_uiRenderer) {
                filenameStr = g_uiRenderer->MakeMiddleEllipsis(tooltipW - 20.0f * g_uiScale, filenameStr, m_textFormat.Get());
            }

            // Layout calculation based on Grid/Filmstrip mode
            bool isFilmstrip = (m_gridProgress < 0.5f);
            float tooltipX = 0.0f;
            float tooltipY = 0.0f;
            bool placeLeft = false;
            bool placeAbove = false;
            float arrowSizeVal = 5.0f * g_uiScale;

            if (isFilmstrip) {
                // Filmstrip mode: place on the left or right of the thumbnail
                float cellMidX = cellRect.left + (cellRect.right - cellRect.left) * 0.5f;
                placeLeft = (cellMidX > size.width * 0.5f);
                
                if (placeLeft) {
                    tooltipX = cellRect.left - tooltipW - arrowSizeVal - 3.0f * g_uiScale;
                } else {
                    tooltipX = cellRect.right + arrowSizeVal + 3.0f * g_uiScale;
                }
                
                // Center vertically
                tooltipY = cellRect.top + (cellRect.bottom - cellRect.top - tooltipH) * 0.5f;
                
                // Clamp vertically
                float topSafety = 12.0f * g_uiScale;
                float bottomSafety = galleryH - 12.0f * g_uiScale;
                if (tooltipY < topSafety) tooltipY = topSafety;
                if (tooltipY + tooltipH > bottomSafety) tooltipY = bottomSafety - tooltipH;
            } else {
                // Grid mode: place below or above
                tooltipX = cellRect.left + (cellRect.right - cellRect.left - tooltipW) * 0.5f;
                tooltipY = cellRect.bottom + arrowSizeVal + 3.0f * g_uiScale;
                
                if (tooltipY + tooltipH > galleryH - 12.0f * g_uiScale) {
                    tooltipY = cellRect.top - tooltipH - arrowSizeVal - 3.0f * g_uiScale;
                    placeAbove = true;
                    if (tooltipY < 12.0f * g_uiScale) {
                        tooltipY = 12.0f * g_uiScale;
                    }
                }
            }

            // Keep horizontally within bounds
            float rightSafetyMargin = 12.0f * g_uiScale;
            if (tooltipX + tooltipW > size.width - rightSafetyMargin) {
                tooltipX = size.width - rightSafetyMargin - tooltipW;
            }
            if (tooltipX < 8.0f * g_uiScale) {
                tooltipX = 8.0f * g_uiScale;
            }

            D2D1_RECT_F tooltipRect = D2D1::RectF(tooltipX, tooltipY, tooltipX + tooltipW, tooltipY + tooltipH);

            // Compute arrow triangle vertices (Width: 12px, Height: 6px for elegant 2:1 ratio)
            D2D1_POINT_2F tipPoint = {};
            D2D1_POINT_2F base1 = {};
            D2D1_POINT_2F base2 = {};
            float overlap = 1.0f; // 1px overlap to cover the rounded rectangle's border

            if (isFilmstrip) {
                float arrowCenterY = cellRect.top + (cellRect.bottom - cellRect.top) * 0.5f;
                arrowCenterY = std::clamp(arrowCenterY, tooltipY + 10.0f * g_uiScale, tooltipY + tooltipH - 10.0f * g_uiScale);
                
                if (placeLeft) {
                    tipPoint = D2D1::Point2F(cellRect.left - 2.0f * g_uiScale, arrowCenterY);
                    base1 = D2D1::Point2F(tooltipX + tooltipW - overlap, arrowCenterY - 6.0f * g_uiScale);
                    base2 = D2D1::Point2F(tooltipX + tooltipW - overlap, arrowCenterY + 6.0f * g_uiScale);
                } else {
                    tipPoint = D2D1::Point2F(cellRect.right + 2.0f * g_uiScale, arrowCenterY);
                    base1 = D2D1::Point2F(tooltipX + overlap, arrowCenterY - 6.0f * g_uiScale);
                    base2 = D2D1::Point2F(tooltipX + overlap, arrowCenterY + 6.0f * g_uiScale);
                }
            } else {
                float arrowCenterX = cellRect.left + (cellRect.right - cellRect.left) * 0.5f;
                arrowCenterX = std::clamp(arrowCenterX, tooltipX + 10.0f * g_uiScale, tooltipX + tooltipW - 10.0f * g_uiScale);
                
                if (placeAbove) {
                    tipPoint = D2D1::Point2F(arrowCenterX, cellRect.top - 2.0f * g_uiScale);
                    base1 = D2D1::Point2F(arrowCenterX - 6.0f * g_uiScale, tooltipY + tooltipH - overlap);
                    base2 = D2D1::Point2F(arrowCenterX + 6.0f * g_uiScale, tooltipY + tooltipH - overlap);
                } else {
                    tipPoint = D2D1::Point2F(arrowCenterX, cellRect.bottom + 2.0f * g_uiScale);
                    base1 = D2D1::Point2F(arrowCenterX - 6.0f * g_uiScale, tooltipY + overlap);
                    base2 = D2D1::Point2F(arrowCenterX + 6.0f * g_uiScale, tooltipY + overlap);
                }
            }

            // [UX Design] Readability ceiling: we want 100% full opacity at 100% panels concentration,
            // while retaining 60% minimum opacity at 0% panels concentration to protect text contrast.
            float panelsOpacity = g_config.GlassPanelsOpacity / 100.0f;
            float protectedOpacity = 0.60f + panelsOpacity * 0.40f;
            float finalAlpha = protectedOpacity * m_transitionProgress;
            
            D2D1_COLOR_F tipBgClr = isLight 
                ? D2D1::ColorF(0.96f, 0.96f, 0.98f, finalAlpha) 
                : D2D1::ColorF(0.11f, 0.11f, 0.13f, finalAlpha);
                
            m_brushOverlay->SetColor(tipBgClr);
            m_brushOverlay->SetOpacity(1.0f);
            
            // 1. Fill body
            pDC->FillRoundedRectangle(D2D1::RoundedRect(tooltipRect, 6.0f * g_uiScale, 6.0f * g_uiScale), m_brushOverlay.Get());

            // 2. Draw body border
            D2D1_COLOR_F tipBorderClr = isLight ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.15f);
            m_brushBg->SetColor(tipBorderClr);
            m_brushBg->SetOpacity(m_transitionProgress);
            pDC->DrawRoundedRectangle(D2D1::RoundedRect(tooltipRect, 6.0f * g_uiScale, 6.0f * g_uiScale), m_brushBg.Get(), 1.0f);

            // 3. Fill triangle pointer ON TOP of body border to erase the base border line segment
            ComPtr<ID2D1PathGeometry> pathGeometry;
            ComPtr<ID2D1Factory> factory;
            pDC->GetFactory(&factory);
            if (SUCCEEDED(factory->CreatePathGeometry(&pathGeometry))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(pathGeometry->Open(&sink))) {
                    sink->BeginFigure(tipPoint, D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(base1);
                    sink->AddLine(base2);
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    
                    pDC->FillGeometry(pathGeometry.Get(), m_brushOverlay.Get());
                }
            }
            
            // 4. Draw triangle pointer borders (only the two outer diagonal edges)
            pDC->DrawLine(tipPoint, base1, m_brushBg.Get(), 1.0f);
            pDC->DrawLine(tipPoint, base2, m_brushBg.Get(), 1.0f);
            
            // Draw title (filename)
            D2D1_COLOR_F tipTxtClr = isLight ? D2D1::ColorF(0.12f, 0.12f, 0.15f) : D2D1::ColorF(D2D1::ColorF::White);
            D2D1_COLOR_F oldTextClr = m_brushText->GetColor();
            m_brushText->SetColor(tipTxtClr);
            m_brushText->SetOpacity(m_transitionProgress);
            pDC->DrawText(filenameStr.c_str(), (UINT32)filenameStr.length(), m_textFormat.Get(),
                D2D1::RectF(tooltipRect.left + 10.0f * g_uiScale, tooltipRect.top + 8.0f * g_uiScale, tooltipRect.right - 10.0f * g_uiScale, tooltipRect.top + 26.0f * g_uiScale),
                m_brushText.Get());
            
            // Draw subtitle (stats)
            m_brushText->SetOpacity(m_transitionProgress * 0.65f);
            pDC->DrawText(statsBuf, (UINT32)wcslen(statsBuf), m_textFormatStats.Get(),
                D2D1::RectF(tooltipRect.left + 10.0f * g_uiScale, tooltipRect.top + 28.0f * g_uiScale, tooltipRect.right - 10.0f * g_uiScale, tooltipRect.bottom - 6.0f * g_uiScale),
                m_brushText.Get());
                
            m_brushText->SetColor(oldTextClr);
            m_brushText->SetOpacity(1.0f);
        }
    }
    
    // 5. Left/Right Navigation Arrows Rendering (Circle-less Slim Tall Vector Arrows with Accent Color Highlight)
    if (m_gridProgress < 0.2f && g_config.NavIndicator == 0) {
        float strokeW = 1.75f * g_uiScale;
        float filmLeftMargin = FILM_LEFT_MARGIN * scale;
        float filmCellSize = GetFilmCellSize() * scale;
        float filmGap = filmCellSize * 0.10f;
        float filmPadding = filmGap + 3.0f * scale;
        float arrowCy = filmPadding + filmCellSize / 2.0f;
        
        // Slim-tall arrow coordinates (~6px width x ~23px height)
        float dx = 2.5f * g_uiScale;
        float dy = 11.5f * g_uiScale;
        float tipDx = 3.5f * g_uiScale;

        // Left Arrow
        if (m_arrowLeftAlpha > 0.01f) {
            float cx = filmLeftMargin / 2.0f;
            float cy = arrowCy;
            
            m_brushSelection->SetOpacity(m_arrowLeftAlpha * m_transitionProgress);
            pDC->DrawLine(D2D1::Point2F(cx + dx, cy - dy), D2D1::Point2F(cx - tipDx, cy), m_brushSelection.Get(), strokeW);
            pDC->DrawLine(D2D1::Point2F(cx - tipDx, cy), D2D1::Point2F(cx + dx, cy + dy), m_brushSelection.Get(), strokeW);
        }
        
        // Right Arrow
        if (m_arrowRightAlpha > 0.01f) {
            float cx = size.width - filmLeftMargin / 2.0f;
            float cy = arrowCy;
            
            m_brushSelection->SetOpacity(m_arrowRightAlpha * m_transitionProgress);
            pDC->DrawLine(D2D1::Point2F(cx - dx, cy - dy), D2D1::Point2F(cx + tipDx, cy), m_brushSelection.Get(), strokeW);
            pDC->DrawLine(D2D1::Point2F(cx + tipDx, cy), D2D1::Point2F(cx - dx, cy + dy), m_brushSelection.Get(), strokeW);
        }
        
        m_brushSelection->SetOpacity(1.0f); // Reset opacity
    }
    
    // 6a. Pin button (top-left corner of filmstrip) - only visible in filmstrip mode
    if (m_gridProgress < 0.2f) {
        float pinSize = 12.0f * g_uiScale;
        float pinX = 14.0f * g_uiScale;
        float pinY = 14.0f * g_uiScale;
        D2D1_RECT_F pinRect = D2D1::RectF(pinX, pinY, pinX + pinSize, pinY + pinSize);
        
        ID2D1SolidColorBrush* pPinBrush = nullptr;
        if (m_pinHover) {
            m_brushSelection->SetOpacity(m_transitionProgress * (1.0f - m_gridProgress / 0.2f) * 0.95f);
            pPinBrush = m_brushSelection.Get();
        } else if (m_isPinned) {
            // Pinned state should stand out with active accent selection color, just like the toolbar
            m_brushSelection->SetOpacity(m_transitionProgress * (1.0f - m_gridProgress / 0.2f) * 1.0f);
            pPinBrush = m_brushSelection.Get();
        } else {
            // Unpinned and not hovered: make it clear and visible but not overwhelming (increased contrast to 0.85)
            D2D1_COLOR_F pinClr = isLight ? D2D1::ColorF(0.12f, 0.12f, 0.15f, 0.85f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.85f);
            m_brushBg->SetColor(pinClr);
            m_brushBg->SetOpacity(m_transitionProgress * (1.0f - m_gridProgress / 0.2f));
            pPinBrush = m_brushBg.Get();
        }
        if (pPinBrush) {
            const auto& icon = m_isPinned ? GeekIcons::UnpinVector : GeekIcons::PinVector;
            QuickView::UI::GeekIconRenderer::DrawVectorIcon(pDC, icon, pinRect, pPinBrush);
        }
        m_brushSelection->SetOpacity(1.0f); // Reset opacity
    }
    
    pDC->PopAxisAlignedClip(); // Pop panelRect
    
    // 7. FullGrid bottom toolbar (thumbnail size slider + close button)
    // Draw OUTSIDE panelRect clip so it's not cut off
    if (m_gridProgress > 0.5f) {
        float barH = BOTTOM_BAR_HEIGHT * scale;
        float barY = galleryH - barH;
        float barAlpha = (m_gridProgress - 0.5f) * 2.0f; // Fade in as grid expands (0.5→1.0 → 0→1)
        D2D1_RECT_F barRect = D2D1::RectF(0.0f, barY, size.width, barY + barH);
        
        // Bar background
        D2D1_COLOR_F barBgClr = isLight
            ? D2D1::ColorF(0.96f, 0.96f, 0.98f, 0.88f)
            : D2D1::ColorF(0.06f, 0.06f, 0.08f, 0.88f);
        m_brushBg->SetColor(barBgClr);
        m_brushBg->SetOpacity(barAlpha * m_transitionProgress);
        pDC->FillRectangle(barRect, m_brushBg.Get());
        
        // Top separator line
        D2D1_COLOR_F sepClr = isLight
            ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.06f)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f);
        m_brushOverlay->SetColor(sepClr);
        m_brushOverlay->SetOpacity(barAlpha * m_transitionProgress);
        pDC->DrawLine(D2D1::Point2F(0.0f, barY), D2D1::Point2F(size.width, barY), m_brushOverlay.Get(), 1.0f);
        
        float barCenterY = barY + barH / 2.0f;
        float opacityFinal = barAlpha * m_transitionProgress;
        
        // --- Slider ---
        float sliderW = 120.0f * scale;
        float sliderCx = size.width / 2.0f;
        float sliderLeft = sliderCx - sliderW / 2.0f;
        float sliderRight = sliderCx + sliderW / 2.0f;
        float trackH = 2.0f * scale;
        
        // Thumb position: map m_preferredCellWidth strictly to [80px, 300px] using discrete snapping
        bool isAutoMode = (g_config.GalleryThumbnailSize == 0);
        
        // Recalculate columns dynamic limits in Render Bottom Bar
        int minCols = std::clamp((int)(availWidth / (300.0f * scale + 1e-5f)), 2, 12);
        int maxCols = std::clamp((int)(availWidth / (80.0f * scale + 1e-5f)), minCols, 32);
        
        float normalized = 0.5f;
        if (maxCols > minCols) {
            normalized = std::clamp((float)(maxCols - m_cols) / (float)(maxCols - minCols), 0.0f, 1.0f);
        }
        
        float thumbX = sliderLeft + normalized * sliderW;
        float thumbR = (m_gridSliderHover || m_gridSliderDragging) ? 6.5f * scale : 5.5f * scale;
        
        // Draw track background
        D2D1_COLOR_F trackBgClr = isLight
            ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.15f);
        m_brushOverlay->SetColor(trackBgClr);
        m_brushOverlay->SetOpacity(opacityFinal);
        D2D1_RECT_F trackRect = D2D1::RectF(sliderLeft, barCenterY - trackH / 2.0f, sliderRight, barCenterY + trackH / 2.0f);
        pDC->FillRoundedRectangle(D2D1::RoundedRect(trackRect, trackH / 2.0f, trackH / 2.0f), m_brushOverlay.Get());
        
        // Draw filled portion (accent tint) - only in manual mode
        if (!isAutoMode && normalized > 0.001f) {
            D2D1_RECT_F filledRect = D2D1::RectF(sliderLeft, barCenterY - trackH / 2.0f, thumbX, barCenterY + trackH / 2.0f);
            m_brushSelection->SetOpacity(opacityFinal * 0.5f);
            pDC->FillRoundedRectangle(D2D1::RoundedRect(filledRect, trackH / 2.0f, trackH / 2.0f), m_brushSelection.Get());
        }
        
        // Draw thumb circle (gray in auto mode, accent high-light in manual mode)
        D2D1_COLOR_F thumbClr = isAutoMode ? txtClr : accClr;
        float thumbOpacity = isAutoMode ? 0.35f : 1.0f;
        m_brushText->SetColor(thumbClr);
        m_brushText->SetOpacity(opacityFinal * thumbOpacity);
        pDC->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, barCenterY), thumbR, thumbR), m_brushText.Get());
        
        // "auto" label button at left end of slider (accent in auto mode, gray and interactive in manual mode)
        if (m_textFormatStats) {
            float labelOpacity = isAutoMode ? 1.0f : (m_gridAutoHover ? 0.75f : 0.45f); // Interactive hover state feedback
            D2D1_COLOR_F labelClr = isAutoMode ? accClr : txtClr;
            m_brushText->SetColor(labelClr);
            m_brushText->SetOpacity(opacityFinal * labelOpacity);
            
            // Set trailing alignment for perfect right-alignment matching the slider gap
            m_textFormatStats->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            
            D2D1_RECT_F labelRect = D2D1::RectF(sliderLeft - 100.0f * scale, barCenterY - 8.0f * scale, sliderLeft - 8.0f * scale, barCenterY + 8.0f * scale);
            pDC->DrawText(L"auto", 4, m_textFormatStats.Get(), labelRect, m_brushText.Get(),
                D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
                
            // Restore default leading alignment
            m_textFormatStats->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        
        // "+" label at right end of slider
        if (m_textFormatStats) {
            m_brushText->SetColor(txtClr);
            m_brushText->SetOpacity(opacityFinal * 0.45f);
            
            // Make sure leading alignment is active for the "+" label
            m_textFormatStats->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            
            D2D1_RECT_F plusRect = D2D1::RectF(sliderRight + 8.0f * scale, barCenterY - 8.0f * scale, sliderRight + 108.0f * scale, barCenterY + 8.0f * scale);
            pDC->DrawText(L"+", 1, m_textFormatStats.Get(), plusRect, m_brushText.Get(),
                D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
        }
        
        // --- Close button ---
        float closeSize = 14.0f * scale;
        float closeX = size.width - 20.0f * scale - closeSize;
        float closeY = barCenterY - closeSize / 2.0f;
        D2D1_RECT_F closeRect = D2D1::RectF(closeX, closeY, closeX + closeSize, closeY + closeSize);
        
        if (m_gridCloseHover) {
            m_brushSelection->SetOpacity(opacityFinal);
            QuickView::UI::GeekIconRenderer::DrawVectorIcon(pDC, GeekIcons::CloseVector, closeRect, m_brushSelection.Get());
        } else {
            D2D1_COLOR_F closeClr = isLight ? D2D1::ColorF(0.12f, 0.12f, 0.15f, 0.65f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.65f);
            m_brushText->SetColor(closeClr);
            m_brushText->SetOpacity(opacityFinal);
            QuickView::UI::GeekIconRenderer::DrawVectorIcon(pDC, GeekIcons::CloseVector, closeRect, m_brushText.Get());
        }
        
        // Reset brush states
        m_brushText->SetColor(txtClr);
        m_brushText->SetOpacity(1.0f);
        m_brushSelection->SetOpacity(1.0f);
    }
    
    // 6b. Bottom drag indicator / visual cue (handle strip)
    // Draw OUTSIDE clip area so it renders below the filmstrip edge
    {
        float handleW = 32.0f * g_uiScale;
        float handleH = 1.5f * g_uiScale;
        float cx = size.width / 2.0f;
        float cy = galleryH + 5.0f * g_uiScale; // Below filmstrip edge
        
        // Reusing m_brushOverlay for shadow brush
        m_brushOverlay->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f));
        m_brushOverlay->SetOpacity(m_transitionProgress * 0.35f);
        
        ID2D1SolidColorBrush* pHandleBrush = nullptr;
        if (m_bottomHintHover) {
            m_brushSelection->SetOpacity(m_transitionProgress);
            pHandleBrush = m_brushSelection.Get();
        } else {
            D2D1_COLOR_F handleClr = isLight ? D2D1::ColorF(0.12f, 0.12f, 0.15f) : D2D1::ColorF(0.90f, 0.90f, 0.92f);
            m_brushBg->SetColor(handleClr);
            m_brushBg->SetOpacity(m_transitionProgress);
            pHandleBrush = m_brushBg.Get();
        }
        
        if (pHandleBrush && m_brushOverlay) {
            // 1. Draw 1px Bottom Drop Shadow (Single-Edge displacement)
            if (m_gridProgress < 0.2f) {
                // [UX Design] Light theme uses white bottom-glow to contrast on dark backgrounds.
                // Dark theme uses black shadow to contrast on light backgrounds.
                // [UX Polish] Boost shadow opacities to ensure legibility on noisy background details.
                D2D1_COLOR_F strokeClr = isLight ? D2D1::ColorF(1.0f, 1.0f, 1.0f) : D2D1::ColorF(0.0f, 0.0f, 0.0f);
                float shadowOpacityMultiplier = isLight ? 0.75f : 0.60f;
                m_brushOverlay->SetColor(strokeClr);
                m_brushOverlay->SetOpacity(m_transitionProgress * shadowOpacityMultiplier);

                // Handle Shadow (shifted down by 1px)
                D2D1_RECT_F handleShadowRect = D2D1::RectF(
                    cx - handleW / 2.0f, cy - handleH / 2.0f + 1.0f * g_uiScale,
                    cx + handleW / 2.0f, cy + handleH / 2.0f + 1.0f * g_uiScale);
                pDC->FillRoundedRectangle(D2D1::RoundedRect(handleShadowRect, handleH / 2.0f, handleH / 2.0f), m_brushOverlay.Get());
                
                // Chevron Shadow (shifted down by 1px)
                float chevronSize = 4.5f * g_uiScale;
                float chevronY = cy + 4.0f * g_uiScale;
                float shadowY = chevronY + 1.0f * g_uiScale;
                pDC->DrawLine(D2D1::Point2F(cx - chevronSize, shadowY - chevronSize / 2.0f), D2D1::Point2F(cx, shadowY + chevronSize / 2.0f), m_brushOverlay.Get(), 1.2f * g_uiScale);
                pDC->DrawLine(D2D1::Point2F(cx, shadowY + chevronSize / 2.0f), D2D1::Point2F(cx + chevronSize, shadowY - chevronSize / 2.0f), m_brushOverlay.Get(), 1.2f * g_uiScale);
            }
            
            // 2. Draw Foreground (White/Light/Hover Solid)
            if (m_gridProgress < 0.2f) {
                D2D1_RECT_F handleRect = D2D1::RectF(cx - handleW / 2.0f, cy - handleH / 2.0f, cx + handleW / 2.0f, cy + handleH / 2.0f);
                pDC->FillRoundedRectangle(D2D1::RoundedRect(handleRect, handleH / 2.0f, handleH / 2.0f), pHandleBrush);
                
                // Chevron Foreground
                float chevronSize = 4.5f * g_uiScale;
                float chevronY = cy + 4.0f * g_uiScale;
                pDC->DrawLine(D2D1::Point2F(cx - chevronSize, chevronY - chevronSize / 2.0f), D2D1::Point2F(cx, chevronY + chevronSize / 2.0f), pHandleBrush, 1.2f * g_uiScale);
                pDC->DrawLine(D2D1::Point2F(cx, chevronY + chevronSize / 2.0f), D2D1::Point2F(cx + chevronSize, chevronY - chevronSize / 2.0f), pHandleBrush, 1.2f * g_uiScale);
            }
        }
        
        m_brushSelection->SetOpacity(1.0f); // Reset opacity
    }
    
    pDC->SetTransform(originalTransform);
}

bool GalleryOverlay::OnKeyDown(UINT key) {
    if (!IsVisible()) return false;
    
    switch (key) {
        case VK_ESCAPE:
        case 'T':
            Close();
            return true;
            
        case VK_RETURN:
            if (m_selectedIndex >= 0) {
                if (!m_isPinned) {
                    Close(true);
                } else if (m_mode == GalleryMode::FullGrid) {
                    SetMode(GalleryMode::Filmstrip);
                }
            }
            return true;
            
        case VK_LEFT:
            if (m_isPinned && m_mode == GalleryMode::Filmstrip) return false;
            m_selectedIndex = std::max(0, m_selectedIndex - 1);
            EnsureVisible(m_selectedIndex, m_lastSize, true);
            break;
        case VK_RIGHT:
            if (m_isPinned && m_mode == GalleryMode::Filmstrip) return false;
            m_selectedIndex = std::min((int)m_pNav->Count() - 1, m_selectedIndex + 1);
            EnsureVisible(m_selectedIndex, m_lastSize, true);
            break;
        case VK_UP:
            if (m_mode == GalleryMode::FullGrid) {
                m_selectedIndex = std::max(0, m_selectedIndex - m_cols);
            }
            break;
        case VK_DOWN:
            if (m_mode == GalleryMode::FullGrid) {
                m_selectedIndex = std::min((int)m_pNav->Count() - 1, m_selectedIndex + m_cols);
            }
            break;
    }
    
    RequestRepaint(QuickView::PaintLayer::Gallery);
    return true;
}

bool GalleryOverlay::OnMouseWheel(int delta) {
    if (!IsVisible()) return false;
    
    bool isCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    
    if (isCtrl && m_gridProgress > 0.5f) {
        // Ctrl+Wheel: zoom preferred cell size
        float step = 15.0f; // 15 logical pixels per wheel notch
        m_preferredCellWidth = std::clamp(m_preferredCellWidth + (delta > 0 ? step : -step), 80.0f, 300.0f);
        
        // Cancel Auto mode on scroll zoom and persist immediately
        g_config.GalleryThumbnailSize = std::clamp((int)m_preferredCellWidth, 80, 300);
        SaveConfig();
        
        m_isZooming = true;
        m_zoomDebounceTimer = 0.15f; // 150ms debounce
        return true;
    }
    
    // Horizontal scroll in filmstrip / vertical scroll in grid
    if (m_gridProgress < 0.5f) {
        m_scrollLeft -= delta * 0.5f;
        m_scrollLeft = std::clamp(m_scrollLeft, 0.0f, m_maxScrollLeft);
        m_targetScrollLeft = m_scrollLeft; // Sync target to prevent smooth-scroll snap-back
        m_velocityX = 0.0f;               // Kill any residual inertia
        m_lastUserScrollTime = GetTickCount(); // Suppress auto-centering while user browses
        m_recenterPending = true;
    } else {
        m_scrollTop -= delta * 0.5f;
        m_scrollTop = std::clamp(m_scrollTop, 0.0f, m_maxScroll);
    }
    return true;
}

bool GalleryOverlay::OnLButtonDown(int x, int y) {
    if (!IsVisible()) return false;
    
    float fx = (float)x;
    float fy = (float)y;
    float galleryH = GetVisualHeight(m_lastSize.height);
    
    // Outside gallery area — ignore (including bottom handle zone)
    if (fy > galleryH + 16.0f * g_uiScale) return false;
    
    // Check Pin button click (top-left corner) - only in filmstrip mode
    if (m_gridProgress < 0.2f) {
        float pinSize = 16.0f * g_uiScale;
        float pinX = 16.0f * g_uiScale;
        float pinY = 16.0f * g_uiScale;
        if (fx >= pinX && fx <= pinX + pinSize && fy >= pinY && fy <= pinY + pinSize) {
            TogglePin();
            RequestRepaint(QuickView::PaintLayer::Gallery);
            return true;
        }
    }
    
    // Check filmstrip left/right arrows
    if (m_gridProgress < 0.2f) {
        float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
        float filmLeftMargin = FILM_LEFT_MARGIN * scale;
        float galleryH = GetVisualHeight(m_lastSize.height);
        bool isLeftPinZone = (fx >= 6.0f * scale && fx <= 30.0f * scale && fy >= 6.0f * scale && fy <= 30.0f * scale);
        bool inYRange = (fy >= 2.0f * scale && fy <= galleryH - 2.0f * scale);
        
        if (inYRange && (fx >= 2.0f * scale && fx <= filmLeftMargin - 2.0f * scale) && !isLeftPinZone) {
            if (m_targetScrollLeft < 0.0f) m_targetScrollLeft = m_scrollLeft;
            m_targetScrollLeft = std::max(0.0f, m_targetScrollLeft - 300.0f);
            RequestRepaint(QuickView::PaintLayer::Gallery);
            return true;
        }
        if (inYRange && (fx >= m_lastSize.width - filmLeftMargin + 2.0f * scale && fx <= m_lastSize.width - 2.0f * scale)) {
            if (m_targetScrollLeft < 0.0f) m_targetScrollLeft = m_scrollLeft;
            m_targetScrollLeft = std::min(m_maxScrollLeft, m_targetScrollLeft + 300.0f);
            RequestRepaint(QuickView::PaintLayer::Gallery);
            return true;
        }
    }
    
    // Check bottom handle click → expand to FullGrid
    {
        float handleCx = m_lastSize.width / 2.0f;
        float handleCy = galleryH + 5.0f * g_uiScale; // Outside clip edge (matches cy = galleryH + 5.0f * g_uiScale)
        float hitW = 40.0f * g_uiScale;
        float hitH = 12.0f * g_uiScale;
        if (fabsf(fx - handleCx) < hitW && fabsf(fy - handleCy) < hitH && m_gridProgress < 0.2f) {
            SetMode(GalleryMode::FullGrid);
            return true;
        }
    }
    
    // FullGrid bottom bar interaction (close + slider)
    if (m_gridProgress > 0.5f) {
        float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
        float barH = BOTTOM_BAR_HEIGHT * scale;
        float barY = galleryH - barH;
        
        if (fy >= barY) {
            // Close button
            float closeSize = 14.0f * scale;
            float closeX = m_lastSize.width - 20.0f * scale - closeSize;
            float closeCY = barY + barH / 2.0f;
            float closeHitR = 16.0f * scale;
            if (fabsf(fx - (closeX + closeSize / 2.0f)) < closeHitR && fabsf(fy - closeCY) < closeHitR) {
                Close();
                return true;
            }
            
            // Slider: click-to-jump or drag start
            float sliderW = 120.0f * scale;
            float sliderCx = m_lastSize.width / 2.0f;
            float sliderLeft = sliderCx - sliderW / 2.0f;
            float sliderRight = sliderCx + sliderW / 2.0f;
            float sliderHitH = 14.0f * scale; // Generous vertical hit area
            float barCenterY = barY + barH / 2.0f;
            
            // 1. Check auto button hit (independent of slider bounds check)
            float autoLeft = sliderLeft - 42.0f * scale;
            float autoRight = sliderLeft - 8.0f * scale;
            if (fx >= autoLeft && fx <= autoRight && fabsf(fy - barCenterY) < 10.0f * scale) {
                bool isAuto = (g_config.GalleryThumbnailSize == 0);
                if (isAuto) {
                    // Switch to manual mode
                    g_config.GalleryThumbnailSize = std::clamp((int)m_preferredCellWidth, 80, 300);
                } else {
                    // Switch to auto mode
                    g_config.GalleryThumbnailSize = 0;
                    m_preferredCellWidth = 140.0f;
                }
                SaveConfig();
                RequestRepaint(QuickView::PaintLayer::Gallery);
                return true;
            }
            
            // 2. Check slider hit (discrete snap mapping 80px ~ 300px)
            if (fx >= sliderLeft - 8.0f * scale && fx <= sliderRight + 8.0f * scale &&
                fabsf(fy - barCenterY) < sliderHitH) {
                m_gridSliderDragging = true;
                
                float currentPadding = PADDING * scale;
                float availWidth = m_lastSize.width - currentPadding * 2;
                int minCols = std::clamp((int)(availWidth / (300.0f * scale + 1e-5f)), 2, 12);
                int maxCols = std::clamp((int)(availWidth / (80.0f * scale + 1e-5f)), minCols, 32);
                
                float t = std::clamp((fx - sliderLeft) / sliderW, 0.0f, 1.0f);
                int cols = maxCols;
                if (maxCols > minCols) {
                    cols = maxCols - (int)std::round(t * (maxCols - minCols));
                }
                m_preferredCellWidth = (availWidth / (cols * 1.10f - 0.10f)) / scale;
                
                // Clicking the slider cancels Auto mode
                g_config.GalleryThumbnailSize = std::clamp((int)m_preferredCellWidth, 80, 300);
                
                m_isZooming = true;
                m_zoomDebounceTimer = 0.15f;
                RequestRepaint(QuickView::PaintLayer::Gallery);
                return true;
            }
            
            return true; // Consume click on bar area (prevent thumbnail drag)
        }
    }
    
    // Begin drag (axis undecided until slop threshold)
    m_isLButtonDown = true;
    m_dragMode = DragMode::None;
    m_dragStartX = fx;
    m_dragStartY = fy;
    m_dragStartScrollLeft = m_scrollLeft;
    m_dragStartScrollTop = m_scrollTop;
    m_dragYOffset = 0.0f;
    m_velocityX = 0.0f;
    m_lastMousePos = { x, y };
    m_lastMouseMoveTime = GetTickCount();
    
    return true;
}

bool GalleryOverlay::OnMouseMove(int x, int y) {
    if (!IsVisible()) return false;
    
    float fx = (float)x;
    float fy = (float)y;
    bool changed = false;
    
    // Update arrow hover states (filmstrip mode)
    if (m_gridProgress < 0.2f) {
        float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
        float filmLeftMargin = FILM_LEFT_MARGIN * scale;
        float galleryH = GetVisualHeight(m_lastSize.height);
        bool isLeftPinZone = (fx >= 6.0f * scale && fx <= 30.0f * scale && fy >= 6.0f * scale && fy <= 30.0f * scale);
        bool inYRange = (fy >= 2.0f * scale && fy <= galleryH - 2.0f * scale);
        bool leftHover = inYRange && (fx >= 2.0f * scale && fx <= filmLeftMargin - 2.0f * scale) && !isLeftPinZone;
        bool rightHover = inYRange && (fx >= m_lastSize.width - filmLeftMargin + 2.0f * scale && fx <= m_lastSize.width - 2.0f * scale);
        if (leftHover != m_arrowLeftHover || rightHover != m_arrowRightHover) {
            m_arrowLeftHover = leftHover;
            m_arrowRightHover = rightHover;
            changed = true;
        }
    }
    
    // Pin button hover - only in filmstrip mode
    {
        float pinSize = 12.0f * g_uiScale;
        float pinX = 14.0f * g_uiScale;
        float pinY = 14.0f * g_uiScale;
        bool pinHover = (m_gridProgress < 0.2f) && (fx >= pinX && fx <= pinX + pinSize && fy >= pinY && fy <= pinY + pinSize);
        if (pinHover != m_pinHover) {
            m_pinHover = pinHover;
            changed = true;
        }
    }
    
    // Bottom hint hover (outside clip edge)
    {
        float galleryH = GetVisualHeight(m_lastSize.height);
        float handleCx = m_lastSize.width / 2.0f;
        float handleCy = galleryH + 5.0f * g_uiScale; // Match new position
        float hitW = 40.0f * g_uiScale;
        float hitH = 12.0f * g_uiScale;
        bool hintHover = (fabsf(fx - handleCx) < hitW && fabsf(fy - handleCy) < hitH);
        if (hintHover != m_bottomHintHover) {
            m_bottomHintHover = hintHover;
            changed = true;
        }
    }
    
    // FullGrid bottom bar hover + slider drag
    if (m_gridProgress > 0.5f) {
        float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
        float galleryH = GetVisualHeight(m_lastSize.height);
        float barH = BOTTOM_BAR_HEIGHT * scale;
        float barY = galleryH - barH;
        float barCenterY = barY + barH / 2.0f;
        
        // Close button hover
        float closeSize = 14.0f * scale;
        float closeX = m_lastSize.width - 20.0f * scale - closeSize;
        float closeHitR = 16.0f * scale;
        bool closeHover = (fabsf(fx - (closeX + closeSize / 2.0f)) < closeHitR && fabsf(fy - barCenterY) < closeHitR && fy >= barY);
        if (closeHover != m_gridCloseHover) {
            m_gridCloseHover = closeHover;
            changed = true;
        }
        
        // Slider hover
        float sliderW = 120.0f * scale;
        float sliderCx = m_lastSize.width / 2.0f;
        float sliderLeft = sliderCx - sliderW / 2.0f;
        float sliderRight = sliderCx + sliderW / 2.0f;
        float sliderHitH = 14.0f * scale;
        bool sliderHover = (fx >= sliderLeft - 10.0f * scale && fx <= sliderRight + 10.0f * scale && fabsf(fy - barCenterY) < sliderHitH && fy >= barY);
        if (sliderHover != m_gridSliderHover) {
            m_gridSliderHover = sliderHover;
            changed = true;
        }
        
        // Auto button hover
        float autoLeft = sliderLeft - 42.0f * scale;
        float autoRight = sliderLeft - 8.0f * scale;
        bool autoHover = (fx >= autoLeft && fx <= autoRight && fabsf(fy - barCenterY) < 10.0f * scale && fy >= barY);
        if (autoHover != m_gridAutoHover) {
            m_gridAutoHover = autoHover;
            changed = true;
        }
        
        // Slider drag tracking
        if (m_gridSliderDragging) {
            float t = std::clamp((fx - sliderLeft) / sliderW, 0.0f, 1.0f);
            
            float currentPadding = PADDING * scale;
            float availWidth = m_lastSize.width - currentPadding * 2;
            int minCols = std::clamp((int)(availWidth / (300.0f * scale + 1e-5f)), 2, 12);
            int maxCols = std::clamp((int)(availWidth / (80.0f * scale + 1e-5f)), minCols, 32);
            
            int cols = maxCols;
            if (maxCols > minCols) {
                cols = maxCols - (int)std::round(t * (maxCols - minCols));
            }
            m_preferredCellWidth = (availWidth / (cols * 1.10f - 0.10f)) / scale;
            
            // Dragging the slider cancels Auto mode
            g_config.GalleryThumbnailSize = std::clamp((int)m_preferredCellWidth, 80, 300);
            
            m_isZooming = true;
            m_zoomDebounceTimer = 0.15f;
            changed = true;
        }
    } else {
        // Reset hover states when not in FullGrid
        if (m_gridCloseHover || m_gridSliderHover || m_gridAutoHover) {
            m_gridCloseHover = false;
            m_gridSliderHover = false;
            m_gridAutoHover = false;
            changed = true;
        }
    }
    
    // Drag handling with axis-locking slop
    if (m_isLButtonDown) {
        float dx = fx - m_dragStartX;
        float dy = fy - m_dragStartY;
        
        // Axis locking: decide on first significant movement (8px slop)
        if (m_dragMode == DragMode::None) {
            float dist = sqrtf(dx * dx + dy * dy);
            if (dist > 8.0f) {
                m_dragMode = (fabsf(dx) > fabsf(dy)) ? DragMode::Horizontal : DragMode::Vertical;
            }
        }
        
        if (m_dragMode == DragMode::Horizontal) {
            m_scrollLeft = m_dragStartScrollLeft - dx;
            m_scrollLeft = std::clamp(m_scrollLeft, 0.0f, m_maxScrollLeft);
            m_lastUserScrollTime = GetTickCount(); // Suppress auto-centering while user drags
            m_recenterPending = true;
            
            // Track velocity for inertia
            DWORD now = GetTickCount();
            float dt = (now - m_lastMouseMoveTime) / 1000.0f;
            if (dt > 0.001f && dt < 0.1f) {
                float moveX = (float)(x - m_lastMousePos.x);
                m_velocityX = moveX / dt;
            }
            changed = true;
        } else if (m_dragMode == DragMode::Vertical) {
            if (m_gridProgress < 0.5f) {
                // Pull down to expand: track vertical offset
                m_dragYOffset = std::max(0.0f, dy);
                if (m_dragYOffset > 50.0f) {
                    SetMode(GalleryMode::FullGrid);
                    m_isLButtonDown = false;
                    m_dragMode = DragMode::None;
                }
            } else {
                // In grid mode: vertical scroll
                m_scrollTop = m_dragStartScrollTop - dy;
                m_scrollTop = std::clamp(m_scrollTop, 0.0f, m_maxScroll);
            }
            changed = true;
        }
        
        m_lastMousePos = { x, y };
        m_lastMouseMoveTime = GetTickCount();
    } else {
        // Hover hit test
        int newHover = HitTest(fx, fy);
        if (newHover != m_hoverIndex) {
            m_hoverIndex = newHover;
            changed = true;
        }
    }
    
    return changed;
}

bool GalleryOverlay::OnLButtonUp(int x, int y, int& outSelectedIndex) {
    if (!IsVisible()) return false;
    
    // Finalize slider drag → persist to config
    if (m_gridSliderDragging) {
        m_gridSliderDragging = false;
        // Persistence was already updated continuously in OnMouseMove / OnLButtonDown.
        // We now just finalize by calling SaveConfig() on mouse release.
        SaveConfig();
        RequestRepaint(QuickView::PaintLayer::Gallery);
        return true;
    }
    
    bool wasDragging = m_isLButtonDown;
    m_isLButtonDown = false;
    
    // Always reset dragging modes on release
    m_dragYOffset = 0.0f;
    m_dragMode = DragMode::None;
    
    if (!wasDragging) return false;
    
    float dx = (float)x - m_dragStartX;
    float dy = (float)y - m_dragStartY;
    float dist = sqrtf(dx * dx + dy * dy);
    
    // If no significant movement (< slop threshold) → treat as click-to-select
    if (dist < 8.0f) {
        int idx = HitTest((float)x, (float)y);
        if (idx >= 0) {
            m_selectedIndex = idx;
            outSelectedIndex = idx;
            if (!m_isPinned) {
                if (!g_config.GalleryKeepVisibleOnThumbnailClick) {
                    Close(true);
                }
            } else if (m_mode == GalleryMode::FullGrid) {
                SetMode(GalleryMode::Filmstrip);
            }
            return true; // Clicked and selected a cell
        }
    }
    
    return false; // Did not select a cell (it was a drag release)
}


void GalleryOverlay::EnsureVisible(int index, const D2D1_SIZE_F& size, bool smooth) {
    if (index < 0) return;
    
    float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    float currentPadding = PADDING * scale;
    
    float availWidth = size.width - currentPadding * 2;
    float gapRatio = 0.10f;
    float gridCellW = availWidth / (m_cols + (m_cols - 1) * gapRatio);
    float gridGap = gridCellW * gapRatio;
    
    float filmCellW = GetFilmCellSize() * scale;
    float filmGap = filmCellW * gapRatio;
    
    float currentGap = filmGap + (gridGap - filmGap) * m_gridProgress;
    
    if (m_mode == GalleryMode::FullGrid) {
        if (m_cellHeight <= 0.0f) return;
        float gridViewportH = size.height - m_gridTopOffset - m_gridBottomReserved;
        if (gridViewportH < 1.0f) gridViewportH = 1.0f;
        int row = index / m_cols;
        float itemTop = row * (m_cellHeight + currentGap);
        float itemBottom = itemTop + m_cellHeight;
        
        if (itemTop < m_scrollTop) {
            m_scrollTop = itemTop;
        } else if (itemBottom > m_scrollTop + gridViewportH) {
            m_scrollTop = itemBottom - gridViewportH;
        }
    } else {
        float cellW = GetFilmCellSize() * scale;
        float filmLeftMargin = FILM_LEFT_MARGIN * scale;
        float itemLeft = filmLeftMargin + index * (cellW + currentGap);
        
        float itemCenter = itemLeft + cellW * 0.5f;
        float target = itemCenter - size.width * 0.5f;
        float clampedTarget = std::clamp(target, 0.0f, m_maxScrollLeft);
        
        m_targetScrollLeft = clampedTarget;
        if (!smooth) {
            m_scrollLeft = clampedTarget;
        }
    }
}

int GalleryOverlay::HitTestClient(int x, int y) {
    if (!IsVisible()) return -1;
    return HitTest((float)x, (float)y);
}

D2D1_RECT_F GalleryOverlay::GetItemRect(int index, float winW) const {
    float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    float gridPadding = PADDING * scale;
    float availWidth = winW - gridPadding * 2;
    int gridCols = m_cols;
    if (gridCols < 1) gridCols = 1;
    
    float gapRatio = 0.10f;
    float gridCellW = availWidth / (gridCols + (gridCols - 1) * gapRatio);
    float gridGap = gridCellW * gapRatio;
    
    float filmCellW = GetFilmCellSize() * scale;
    float filmGap = filmCellW * gapRatio;
    
    float currentGap = filmGap + (gridGap - filmGap) * m_gridProgress;
    
    float gridCellH = gridCellW;
    
    float filmCellH = GetFilmCellSize() * scale;
    float filmLeftMargin = FILM_LEFT_MARGIN * scale;
    
    float fx = filmLeftMargin + index * (filmCellW + currentGap) - m_scrollLeft;
    float filmPadding = filmGap + 3.0f * scale;
    float fy = filmPadding + (gridPadding - filmPadding) * m_gridProgress;
    
    int col = index % gridCols;
    int row = index / gridCols;
    float gx = gridPadding + col * (gridCellW + currentGap);
    float gy = m_gridTopOffset + row * (gridCellH + currentGap) - m_scrollTop;
    
    float cx = fx + (gx - fx) * m_gridProgress;
    float cy = fy + (gy - fy) * m_gridProgress;
    float cw = filmCellW + (gridCellW - filmCellW) * m_gridProgress;
    float ch = filmCellH + (gridCellH - filmCellH) * m_gridProgress;
    
    return D2D1::RectF(cx, cy, cx + cw, cy + ch);
}

// 类型条画笔缓存：只在 DC 切换时重建，单元宽高变化走 SetStartPoint/SetEndPoint 零分配更新
void GalleryOverlay::EnsureBarBrushes(ID2D1DeviceContext *pDC) {
    if (m_barBrushDC == static_cast<void *>(pDC) && m_barGlossBrush && m_barStreakBrush) return;
    m_barBrushDC = static_cast<void *>(pDC);
    m_barColorBrushes.clear();

    // 上半光泽 → 下半轻压暗（玻璃顶面）
    D2D1_GRADIENT_STOP gloss[] = {
        {0.0f,  D2D1::ColorF(1, 1, 1, 0.36f)},
        {0.42f, D2D1::ColorF(1, 1, 1, 0.10f)},
        {0.54f, D2D1::ColorF(1, 1, 1, 0.0f)},
        {0.80f, D2D1::ColorF(0, 0, 0, 0.08f)},
        {1.0f,  D2D1::ColorF(0, 0, 0, 0.15f)},
    };
    ComPtr<ID2D1GradientStopCollection> gs;
    if (SUCCEEDED(pDC->CreateGradientStopCollection(gloss, ARRAYSIZE(gloss), &gs))) {
        pDC->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 1.0f)),
            gs.Get(), &m_barGlossBrush);
    }

    // 斜向反光光带（左下 → 右上）
    D2D1_GRADIENT_STOP streak[] = {
        {0.30f, D2D1::ColorF(1, 1, 1, 0.0f)},
        {0.44f, D2D1::ColorF(1, 1, 1, 0.30f)},
        {0.53f, D2D1::ColorF(1, 1, 1, 0.10f)},
        {0.66f, D2D1::ColorF(1, 1, 1, 0.0f)},
    };
    gs.Reset();
    if (SUCCEEDED(pDC->CreateGradientStopCollection(streak, ARRAYSIZE(streak), &gs))) {
        pDC->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 1.0f), D2D1::Point2F(1.0f, 0)),
            gs.Get(), &m_barStreakBrush);
    }
}

// 每格式颜色渐变（顶 +16% 提亮 / 中基色 / 底 -14% 压暗，过渡平滑）
ID2D1LinearGradientBrush *GalleryOverlay::GetBarColorBrush(ID2D1DeviceContext *pDC, const D2D1_COLOR_F &color) {
    const uint32_t key = (uint32_t(color.r * 255.f) << 16) | (uint32_t(color.g * 255.f) << 8) | uint32_t(color.b * 255.f);
    auto it = m_barColorBrushes.find(key);
    if (it != m_barColorBrushes.end()) return it->second.Get();
    D2D1_COLOR_F top = D2D1::ColorF(std::min(1.0f, color.r + (1.0f - color.r) * 0.16f),
                                    std::min(1.0f, color.g + (1.0f - color.g) * 0.16f),
                                    std::min(1.0f, color.b + (1.0f - color.b) * 0.16f), 1.0f);
    D2D1_COLOR_F bot = D2D1::ColorF(color.r * 0.86f, color.g * 0.86f, color.b * 0.86f, 1.0f);
    D2D1_GRADIENT_STOP stops[] = {
        {0.0f, top},
        {0.5f, D2D1::ColorF(color.r, color.g, color.b, 1.0f)},
        {1.0f, bot},
    };
    ComPtr<ID2D1GradientStopCollection> gs;
    if (FAILED(pDC->CreateGradientStopCollection(stops, ARRAYSIZE(stops), &gs))) return nullptr;
    ComPtr<ID2D1LinearGradientBrush> brush;
    if (FAILED(pDC->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 1.0f)),
            gs.Get(), &brush))) return nullptr;
    auto ins = m_barColorBrushes.emplace(key, brush);
    return ins.first->second.Get();
}

// 类型条字号档位（0.5pt 一档，复用 TextFormat；粗体 + 省略号兜底）
IDWriteTextFormat *GalleryOverlay::GetBarTextFormat(float sizePt) {
    if (!m_dwriteFactory) return m_textFormatBar.Get();
    if (sizePt < 1.0f) sizePt = 1.0f;
    const int key = (int)(sizePt * 2.0f + 0.5f);
    auto it = m_barFonts.find(key);
    if (it != m_barFonts.end()) return it->second.Get();
    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, (float)key * 0.5f,
            AppStrings::CurrentLocale, &fmt)) || !fmt) {
        return m_textFormatBar.Get();
    }
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (m_barEllipsis) {
        DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        fmt->SetTrimming(&trim, m_barEllipsis.Get());
    }
    auto ins = m_barFonts.emplace(key, fmt);
    return ins.first->second.Get();
}

// 标签在基准字号（m_textFormatBar）下的实测宽度：按扩展名缓存，避免每帧建 layout
float GalleryOverlay::MeasureBarLabelWidth(const std::wstring &label) {
    auto it = m_barLabelWidths.find(label);
    if (it != m_barLabelWidths.end()) return it->second;
    float w = 0.0f;
    if (m_dwriteFactory && m_textFormatBar && !label.empty()) {
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(m_dwriteFactory->CreateTextLayout(label.c_str(), (UINT32)label.length(),
                m_textFormatBar.Get(), 4096.0f, 256.0f, &layout)) && layout) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) w = tm.width;
        }
    }
    m_barLabelWidths.emplace(label, w);
    return w;
}

// 顶部类型条：实色玻璃（每格式一色渐变 + 上半光泽 + 斜向反光光带 + 边缘高光）
void GalleryOverlay::DrawGlassTypeBar(ID2D1DeviceContext *pDC, const D2D1_RECT_F &cellRect,
                                      const std::wstring &label, const D2D1_COLOR_F &color,
                                      float scale, float barH, float progress) {
    const float cellW = cellRect.right - cellRect.left;
    EnsureBarBrushes(pDC);
    ID2D1LinearGradientBrush *colorBrush = GetBarColorBrush(pDC, color);
    if (!colorBrush || !m_barGlossBrush) return;

    // 角标全直角：整条一个矩形（无圆角）
    D2D1_RECT_F barRect = D2D1::RectF(cellRect.left, cellRect.top, cellRect.right, cellRect.top + barH);

    auto fillLayer = [&](ID2D1Brush *brush) {
        pDC->FillRectangle(barRect, brush);
    };

    // 1. 每格式颜色渐变（通过 SetEndPoint 零分配适配不同 barH）
    colorBrush->SetEndPoint(D2D1::Point2F(0.0f, barH));
    colorBrush->SetTransform(D2D1::Matrix3x2F::Translation(cellRect.left, cellRect.top));
    colorBrush->SetOpacity(progress);
    fillLayer(colorBrush);
    // 2. 上半光泽 + 下半轻压暗
    if (m_barGlossBrush) {
        m_barGlossBrush->SetEndPoint(D2D1::Point2F(0.0f, barH));
        m_barGlossBrush->SetTransform(D2D1::Matrix3x2F::Translation(cellRect.left, cellRect.top));
        m_barGlossBrush->SetOpacity(progress);
        fillLayer(m_barGlossBrush.Get());
    }
    // 3. 斜向反光光带（通过 SetStartPoint/SetEndPoint 零分配适配不同 cellW/barH）
    if (m_barStreakBrush) {
        m_barStreakBrush->SetStartPoint(D2D1::Point2F(0.0f, barH));
        m_barStreakBrush->SetEndPoint(D2D1::Point2F(cellW, 0.0f));
        m_barStreakBrush->SetTransform(D2D1::Matrix3x2F::Translation(cellRect.left, cellRect.top));
        m_barStreakBrush->SetOpacity(progress);
        fillLayer(m_barStreakBrush.Get());
    }
    // 4. 边缘高光（1px 内描边，直角）+ 顶部镜面线
    m_brushBg->SetColor(D2D1::ColorF(1, 1, 1, 0.25f * progress));
    m_brushBg->SetOpacity(1.0f);
    pDC->DrawRectangle(D2D1::RectF(cellRect.left + 0.5f * scale, cellRect.top + 0.5f * scale,
                                   cellRect.right - 0.5f * scale, cellRect.top + barH - 0.5f * scale),
                       m_brushBg.Get(), 1.0f * scale);
    m_brushBg->SetColor(D2D1::ColorF(1, 1, 1, 0.5f * progress));
    pDC->DrawLine(D2D1::Point2F(cellRect.left + 1.0f * scale, cellRect.top + 0.5f * scale),
                  D2D1::Point2F(cellRect.right - 1.0f * scale, cellRect.top + 0.5f * scale),
                  m_brushBg.Get(), 1.0f * scale);

    // 5. 图标（白描边图片图形）+ 名字（纯白字 + 投影）
    //    窄格子压缩图标与边距，再按可用宽度自动缩字号 —— 缩小也看得清、且完整显示
    if (!m_textFormatBar) return;
    const bool narrow = (cellW < 110.0f * scale);
    const float ic = (narrow ? 11.0f : 14.0f) * scale;
    const float leftPad = (narrow ? 7.0f : 10.0f) * scale;
    const float gap = (narrow ? 6.0f : 8.0f) * scale;
    const float ix = cellRect.left + leftPad;
    const float iy = cellRect.top + (barH - ic) * 0.5f;
    m_brushBg->SetColor(D2D1::ColorF(1, 1, 1, 0.95f * progress));
    m_brushBg->SetOpacity(1.0f);
    pDC->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ix, iy, ix + ic, iy + ic), 1.8f * scale, 1.8f * scale),
                              m_brushBg.Get(), 1.1f * scale);
    pDC->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ix + ic * 0.34f, iy + ic * 0.36f), ic * 0.10f, ic * 0.10f),
                     m_brushBg.Get());
    const float m = ic / 12.0f;
    D2D1_POINT_2F pts[] = {
        D2D1::Point2F(ix + 2.2f * m, iy + 9.3f * m),
        D2D1::Point2F(ix + 5.0f * m, iy + 6.5f * m),
        D2D1::Point2F(ix + 6.6f * m, iy + 8.0f * m),
        D2D1::Point2F(ix + 8.2f * m, iy + 6.3f * m),
        D2D1::Point2F(ix + 9.9f * m, iy + 8.0f * m),
    };
    for (size_t k = 0; k + 1 < ARRAYSIZE(pts); ++k)
        pDC->DrawLine(pts[k], pts[k + 1], m_brushBg.Get(), 1.2f * scale);

    // 名字（阴影 + 白字）：先按基准字号实测宽度，放不下就等比缩字号（完整显示优先）
    const float basePt = 11.0f * scale;
    const float textX = ix + ic + gap;
    const float availW = cellRect.right - 4.0f * scale - textX;
    float fontPt = basePt;
    const float measured = MeasureBarLabelWidth(label);
    if (measured > 0.0f && availW > 0.0f && measured > availW)
        fontPt = (std::max)(6.0f * scale, basePt * (availW / measured));
    IDWriteTextFormat *barFmt = (fontPt >= basePt - 0.01f) ? m_textFormatBar.Get() : GetBarTextFormat(fontPt);
    if (!barFmt) return;

    D2D1_RECT_F tr = D2D1::RectF(textX, cellRect.top, cellRect.right - 4.0f * scale, cellRect.top + barH);
    D2D1_RECT_F trSh = D2D1::RectF(tr.left, tr.top + 1.0f * scale, tr.right, tr.bottom + 1.0f * scale);
    m_brushBg->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * progress));
    pDC->DrawText(label.c_str(), (UINT32)label.length(), barFmt, trSh, m_brushBg.Get());
    m_brushBg->SetColor(D2D1::ColorF(1, 1, 1, 0.96f * progress));
    pDC->DrawText(label.c_str(), (UINT32)label.length(), barFmt, tr, m_brushBg.Get());
}

int GalleryOverlay::HitTest(float x, float y) {
    size_t count = m_pNav ? m_pNav->Count() : 0;
    if (count == 0) return -1;

    const float scale = g_uiScale > 0.0f ? g_uiScale : 1.0f;
    const float winW = m_lastSize.width;
    if (m_gridProgress < 0.2f) {
        const float filmLeftMargin = FILM_LEFT_MARGIN * scale;
        if (x < filmLeftMargin || x > winW - filmLeftMargin) {
            return -1;
        }
    }

    constexpr float gapRatio = 0.10f;
    const int gridCols = (std::max)(1, m_cols);
    const float gridPadding = PADDING * scale;
    const float availWidth = winW - gridPadding * 2.0f;
    const float gridCellW = availWidth / (gridCols + (gridCols - 1) * gapRatio);
    const float gridGap = gridCellW * gapRatio;
    const float filmCellW = GetFilmCellSize() * scale;
    const float filmGap = filmCellW * gapRatio;

    auto hitMatches = [&](int idx) -> bool {
        if (idx < 0 || idx >= static_cast<int>(count)) return false;
        D2D1_RECT_F rect = GetItemRect(idx, winW);
        return (x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom);
    };

    // O(1) direct inverse mapping for steady-state Filmstrip or FullGrid
    if (m_gridProgress < 0.01f) {
        const float filmLeftMargin = FILM_LEFT_MARGIN * scale;
        const float stride = filmCellW + filmGap;
        if (stride > 0.5f) {
            const int cand = static_cast<int>(std::floor((x + m_scrollLeft - filmLeftMargin) / stride));
            for (int d = -1; d <= 1; ++d) {
                if (hitMatches(cand + d)) return cand + d;
            }
        }
        return -1;
    }

    if (m_gridProgress > 0.99f) {
        const float stride = gridCellW + gridGap;
        if (stride > 0.5f) {
            const int col = static_cast<int>(std::floor((x - gridPadding) / stride));
            const int row = static_cast<int>(std::floor((y - m_gridTopOffset + m_scrollTop) / stride));
            if (col >= 0 && col < gridCols && row >= 0) {
                const int idx = row * gridCols + col;
                if (hitMatches(idx)) return idx;
            }
        }
        return -1;
    }

    // Mid-transition animation: scan only items around the visible viewport
    const float currentGap = filmGap + (gridGap - filmGap) * m_gridProgress;
    int scanStart = 0;
    int scanEnd = static_cast<int>(count) - 1;
    if (m_gridProgress < 0.5f) {
        const float step = filmCellW + currentGap;
        if (step > 0.5f) {
            scanStart = (std::max)(0, static_cast<int>(std::floor((m_scrollLeft - FILM_LEFT_MARGIN * scale) / step)) - 4);
            scanEnd = (std::min)(static_cast<int>(count) - 1, static_cast<int>(std::ceil((m_scrollLeft + winW) / step)) + 4);
        }
    } else {
        const float step = gridCellW + currentGap;
        if (step > 0.5f) {
            const int r0 = (std::max)(0, static_cast<int>(std::floor(m_scrollTop / step)) - 2);
            const int r1 = static_cast<int>(std::ceil((m_scrollTop + m_lastSize.height) / step)) + 2;
            scanStart = (std::max)(0, r0 * gridCols);
            scanEnd = (std::min)(static_cast<int>(count) - 1, (r1 + 1) * gridCols - 1);
        }
    }
    for (int i = scanStart; i <= scanEnd; ++i) {
        if (hitMatches(i)) return i;
    }
    return -1;
}

void GalleryOverlay::SetMouseInGallery(bool inGallery) {
    if (m_mouseInGallery != inGallery) {
        m_mouseInGallery = inGallery;
        if (inGallery) {
            m_dismissalTimer = 0.0f;
        } else {
            // Trigger a repaint to start the auto-dismissal timer loop in Update()
            if (m_mode != GalleryMode::Hidden && !m_isPinned) {
                RequestRepaint(QuickView::PaintLayer::Gallery);
                if (g_mainHwnd) {
                    ::PostMessageW(g_mainHwnd, WM_APP + 4, 0, 0); // WM_DEFERRED_REPAINT
                }
            }
        }
    }
}
