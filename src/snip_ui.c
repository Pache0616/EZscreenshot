/**
 * @file snip_ui.c
 * @brief 全屏截屏遮罩、瓷白/曜石黑 HUD 渲染器与选区标注交互状态机。
 */

#include "snip_ui.h"
#include "annotate.h"
#include "capture.h"
#include "image_io.h"
#include "ocr.h"
#include "pin_ui.h"
#include <math.h>
#include <string.h>

#define SNIP_WND_CLASS L"EZscreenshotSnipWnd"
#define TIMER_TOAST    1
#define TIMER_HOVER    2

/** @brief 交互式截屏会话状态机阶段枚举。 */
typedef enum SnipState {
    SNIP_IDLE = 0,
    SNIP_MAYBE_SELECT,
    SNIP_DRAG_CREATE,
    SNIP_SELECTED,
    SNIP_DRAG_MOVE,
    SNIP_DRAG_RESIZE,
    SNIP_DRAG_TOOLBAR,
    SNIP_DRAWING,
    SNIP_TEXT_EDITING
} SnipState;

typedef enum HitHandle {
    HR_NONE = 0,
    HR_TL,
    HR_T,
    HR_TR,
    HR_R,
    HR_BR,
    HR_B,
    HR_BL,
    HR_L
} HitHandle;

typedef enum ToolbarBtnId {
    TB_NONE = 0,
    TB_RECT,
    TB_ELLIPSE,
    TB_ARROW,
    TB_BRUSH,
    TB_HIGHLIGHTER,
    TB_MOSAIC,
    TB_TEXT,
    TB_STEP,
    TB_UNDO,
    TB_REDO,
    TB_OCR,
    TB_PIN,
    TB_SAVE,
    TB_CANCEL,
    TB_DONE
} ToolbarBtnId;

typedef struct ToolbarButton {
    ToolbarBtnId id;
    RECT rect;
    const wchar_t *tooltip;
    BOOL isSeparatorBefore;
} ToolbarButton;

typedef struct SwatchItem {
    ARGB color;
    RECT rect;
} SwatchItem;

typedef struct SizeItem {
    int level;
    RECT rect;
} SizeItem;

static const ARGB kPaletteColors[8] = {
    0xFFFF3B30u, /* Red */
    0xFFFF9500u, /* Orange */
    0xFFFFCC00u, /* Yellow */
    0xFF34C759u, /* Green */
    0xFF00A8FFu, /* Cyan/Blue */
    0xFFAF52DEu, /* Purple */
    0xFFFFFFFFu, /* White */
    0xFF1A1D24u  /* Dark */
};

/** @brief 当前截屏会话的缓冲句柄、选区坐标与悬浮工具栏布局状态。 */
typedef struct SnipSession {
    HWND hwnd;
    BOOL active;
    BOOL classRegistered;

    CapturedScreen screen;
    WindowTree windows;

    /* Precomputed dimmed screen buffer for flicker-free fast repaint */
    HBITMAP dimBmp;
    uint32_t *dimPixels;

    /* Double-buffered window backbuffer */
    HBITMAP backBmp;
    uint32_t *backPixels;
    HDC backDC;
    HDC screenDC;
    HDC dimDC;

    /* Cached rendered selection region (source + mosaic + annotations) */
    HBITMAP selCacheBmp;
    uint32_t *selCachePixels;
    HDC selCacheDC;
    int selCacheW;
    int selCacheH;
    BOOL selCacheDirty;

    SnipState state;
    int detectDepth;      /* 0: control, 1: window, 2: monitor */
    RECT hoverRect;       /* Buffer coords */
    RECT selRect;         /* Buffer coords, normalized */
    RECT dragOrigRect;
    POINT dragStartPt;    /* Buffer coords */
    POINT curPt;          /* Buffer coords */
    HitHandle activeHandle;

    /* Annotation state */
    AnnotationList annots;
    AnnotationItem draftItem;
    BOOL hasDraft;
    AnnotTool activeTool;
    int colorIdx;
    int sizeIdx;          /* 0, 1, 2 */
    BOOL mosaicBrushMode; /* TRUE = brush mosaic (QQ/WeChat), FALSE = rect mosaic */

    /* Text editing */
    HWND hTextEdit;
    WNDPROC origEditProc;
    HFONT hEditFont;
    HBRUSH hEditBgBrush;
    POINT textEditPos;    /* Buffer coords */
    BOOL cancellingText;

    /* Toolbar & Style Sub-bar layout (buffer coords) */
    ToolbarButton buttons[15];
    int buttonCount;
    RECT toolbarRect;
    RECT toolbarGripRect;
    RECT styleBarRect;
    BOOL toolbarDragged;
    POINT toolbarCustomPos;
    POINT toolbarDragOffset;
    BOOL hoverGrip;
    SwatchItem swatches[8];
    SizeItem sizeItems[3];
    RECT mosaicModeRects[2];
    ToolbarBtnId hoverBtn;
    int hoverSwatch;
    int hoverSize;
    int hoverMosaicMode;

    /* Toast message */
    wchar_t toastText[96];
    BOOL toastVisible;
} SnipSession;

static SnipSession g_snip;

static int ClampI(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static RECT NormalizeRect(int x0, int y0, int x1, int y1, int maxW, int maxH) {
    RECT r;
    r.left   = ClampI((x0 < x1) ? x0 : x1, 0, maxW);
    r.top    = ClampI((y0 < y1) ? y0 : y1, 0, maxH);
    r.right  = ClampI((x0 > x1) ? x0 : x1, 0, maxW);
    r.bottom = ClampI((y0 > y1) ? y0 : y1, 0, maxH);
    return r;
}

static float GetActiveStrokeWidth(float dpiScale) {
    static const float widths[3] = {2.5f, 4.5f, 8.0f};
    return widths[ClampI(g_snip.sizeIdx, 0, 2)] * dpiScale;
}

static float GetActiveFontSize(float dpiScale) {
    static const float sizes[3] = {16.0f, 22.0f, 30.0f};
    return sizes[ClampI(g_snip.sizeIdx, 0, 2)] * dpiScale;
}

static float GetActiveStepRadius(float dpiScale) {
    static const float radii[3] = {12.0f, 15.0f, 19.0f};
    return radii[ClampI(g_snip.sizeIdx, 0, 2)] * dpiScale;
}

static float GetSnipDpiScale(POINT bufPt) {
    POINT screenPt = {g_snip.screen.vx + bufPt.x, g_snip.screen.vy + bufPt.y};
    return App_GetDpiScaleForPoint(screenPt);
}

static void ShowToast(const wchar_t *msg) {
    if (!msg) return;
    wcsncpy(g_snip.toastText, msg, 95);
    g_snip.toastText[95] = L'\0';
    g_snip.toastVisible = TRUE;
    if (g_snip.hwnd) {
        SetTimer(g_snip.hwnd, TIMER_TOAST, 1100, NULL);
        InvalidateRect(g_snip.hwnd, NULL, FALSE);
    }
}

static void AddRoundRectPath(GpPath *path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    if (d < 1.0f) d = 1.0f;
    GdipAddPathArc(path, x, y, d, d, 180.0f, 90.0f);
    GdipAddPathArc(path, x + w - d, y, d, d, 270.0f, 90.0f);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    GdipAddPathArc(path, x, y + h - d, d, d, 90.0f, 90.0f);
    GdipClosePathFigure(path);
}

static void FillRoundRect(GpGraphics *gfx, ARGB fill, ARGB border, float borderW,
                          float x, float y, float w, float h, float r) {
    GpPath *path = NULL;
    if (GdipCreatePath(FillModeAlternate, &path) != Ok || !path) return;
    AddRoundRectPath(path, x, y, w, h, r);

    if ((fill >> 24) > 0) {
        GpSolidFill *br = NULL;
        if (GdipCreateSolidFill(fill, &br) == Ok && br) {
            GdipFillPath(gfx, (GpBrush *)br, path);
            GdipDeleteBrush((GpBrush *)br);
        }
    }
    if ((border >> 24) > 0 && borderW > 0.0f) {
        GpPen *pen = NULL;
        if (GdipCreatePen1(border, borderW, UnitPixel, &pen) == Ok && pen) {
            GdipDrawPath(gfx, pen, path);
            GdipDeletePen(pen);
        }
    }
    GdipDeletePath(path);
}

static void CommitOrCancelTextEdit(BOOL commit) {
    if (!g_snip.hTextEdit) return;
    HWND hEdit = g_snip.hTextEdit;
    g_snip.hTextEdit = NULL;

    if (commit && !g_snip.cancellingText) {
        int len = GetWindowTextLengthW(hEdit);
        if (len > 0) {
            wchar_t *buf = (wchar_t *)malloc(((size_t)len + 1) * sizeof(wchar_t));
            if (buf) {
                GetWindowTextW(hEdit, buf, len + 1);
                /* Trim trailing whitespace-only check */
                BOOL hasContent = FALSE;
                for (int i = 0; i < len; i++) {
                    if (buf[i] != L' ' && buf[i] != L'\t' && buf[i] != L'\r' && buf[i] != L'\n') {
                        hasContent = TRUE;
                        break;
                    }
                }
                if (hasContent) {
                    POINT pt = g_snip.textEditPos;
                    float scale = GetSnipDpiScale(pt);
                    AnnotationItem item;
                    ZeroMemory(&item, sizeof(item));
                    item.tool = TOOL_TEXT;
                    item.color = kPaletteColors[g_snip.colorIdx];
                    item.fontSize = GetActiveFontSize(scale);
                    item.x0 = (float)pt.x;
                    item.y0 = (float)pt.y;
                    item.text = buf;
                    Annot_PushItem(&g_snip.annots, &item);
                    g_snip.selCacheDirty = TRUE;
                }
                free(buf);
            }
        }
    }

    if (g_snip.origEditProc) {
        SetWindowLongPtrW(hEdit, GWLP_WNDPROC, (LONG_PTR)g_snip.origEditProc);
        g_snip.origEditProc = NULL;
    }
    DestroyWindow(hEdit);
    if (g_snip.hEditFont) {
        DeleteObject(g_snip.hEditFont);
        g_snip.hEditFont = NULL;
    }
    if (g_snip.hEditBgBrush) {
        DeleteObject(g_snip.hEditBgBrush);
        g_snip.hEditBgBrush = NULL;
    }
    if (g_snip.state == SNIP_TEXT_EDITING) {
        g_snip.state = SNIP_SELECTED;
    }
    if (g_snip.hwnd) {
        SetFocus(g_snip.hwnd);
        InvalidateRect(g_snip.hwnd, NULL, FALSE);
    }
}

static LRESULT CALLBACK TextEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            g_snip.cancellingText = TRUE;
            CommitOrCancelTextEdit(FALSE);
            g_snip.cancellingText = FALSE;
            return 0;
        }
        if (wParam == VK_RETURN && !(GetKeyState(VK_SHIFT) & 0x8000)) {
            CommitOrCancelTextEdit(TRUE);
            return 0;
        }
    }
    return CallWindowProcW(g_snip.origEditProc, hwnd, msg, wParam, lParam);
}

static void BeginTextEditAt(POINT pt) {
    CommitOrCancelTextEdit(TRUE);

    float scale = GetSnipDpiScale(pt);
    float fs = GetActiveFontSize(scale);
    int editW = ClampI((int)(240.0f * scale), 100, g_snip.selRect.right - pt.x);
    if (editW < 80) editW = 80;
    int editH = ClampI((int)(fs * 2.6f), 32, g_snip.selRect.bottom - pt.y);
    if (editH < 28) editH = 28;

    int ex = ClampI(pt.x, g_snip.selRect.left, g_snip.selRect.right - editW);
    int ey = ClampI(pt.y, g_snip.selRect.top, g_snip.selRect.bottom - editH);
    g_snip.textEditPos.x = ex;
    g_snip.textEditPos.y = ey;

    g_snip.hEditFont = CreateFontW(-(int)fs, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                                   L"Microsoft YaHei UI");
    g_snip.hEditBgBrush = CreateSolidBrush(RGB(26, 30, 38));

    g_snip.hTextEdit = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_WANTRETURN,
        ex, ey, editW, editH,
        g_snip.hwnd, (HMENU)2001, App_GetInstance(), NULL);

    if (g_snip.hTextEdit) {
        if (g_snip.hEditFont) {
            SendMessageW(g_snip.hTextEdit, WM_SETFONT, (WPARAM)g_snip.hEditFont, TRUE);
        }
        g_snip.origEditProc = (WNDPROC)SetWindowLongPtrW(g_snip.hTextEdit, GWLP_WNDPROC,
                                                         (LONG_PTR)TextEditSubclassProc);
        g_snip.state = SNIP_TEXT_EDITING;
        SetFocus(g_snip.hTextEdit);
    }
}

/** @brief 计算悬浮工具栏、六点拖拽手柄及属性子栏布局矩形。 */
static void LayoutToolbar(void) {
    g_snip.buttonCount = 0;
    SetRectEmpty(&g_snip.toolbarRect);
    SetRectEmpty(&g_snip.toolbarGripRect);
    SetRectEmpty(&g_snip.styleBarRect);
    SetRectEmpty(&g_snip.mosaicModeRects[0]);
    SetRectEmpty(&g_snip.mosaicModeRects[1]);
    if (g_snip.state != SNIP_SELECTED && g_snip.state != SNIP_DRAG_TOOLBAR &&
        g_snip.state != SNIP_DRAWING && g_snip.state != SNIP_TEXT_EDITING) {
        return;
    }

    int selW = g_snip.selRect.right - g_snip.selRect.left;
    int selH = g_snip.selRect.bottom - g_snip.selRect.top;
    if (selW <= 0 || selH <= 0) return;

    POINT anchor = {g_snip.selRect.right, g_snip.selRect.bottom};
    float scale = GetSnipDpiScale(anchor);

    static const struct {
        ToolbarBtnId id;
        const wchar_t *tip;
        BOOL sep;
    } defs[15] = {
        {TB_RECT,        L"矩形",               FALSE},
        {TB_ELLIPSE,     L"椭圆",               FALSE},
        {TB_ARROW,       L"箭头",               FALSE},
        {TB_BRUSH,       L"画笔",               FALSE},
        {TB_HIGHLIGHTER, L"荧光笔",             FALSE},
        {TB_MOSAIC,      L"马赛克",             FALSE},
        {TB_TEXT,        L"文字",               FALSE},
        {TB_STEP,        L"序号",               FALSE},
        {TB_UNDO,        L"撤销 (Ctrl+Z)",      TRUE},
        {TB_REDO,        L"重做 (Ctrl+Y)",      FALSE},
        {TB_OCR,         L"OCR 识别文字 (O)",   TRUE},
        {TB_PIN,         L"贴图到屏幕 (Ctrl+T)", FALSE},
        {TB_SAVE,        L"保存 (Ctrl+S)",      FALSE},
        {TB_CANCEL,      L"取消 (Esc)",         FALSE},
        {TB_DONE,        L"完成并复制 (Enter)", FALSE}
    };

    int gripW   = (int)(16.0f * scale);
    int btnSize = (int)(30.0f * scale);
    int doneW   = (int)(58.0f * scale);
    int btnGap  = (int)(2.0f * scale);
    int sepW    = (int)(9.0f * scale);
    int padX    = (int)(6.0f * scale);
    int padY    = (int)(5.0f * scale);

    int barW = padX * 2 + gripW;
    for (int i = 0; i < 15; i++) {
        if (defs[i].sep) barW += sepW;
        barW += (defs[i].id == TB_DONE) ? doneW : btnSize;
        if (i + 1 < 15) barW += btnGap;
    }
    int barH = btnSize + padY * 2;

    BOOL showStyle = (g_snip.activeTool != TOOL_NONE);
    int styleH = showStyle ? (int)(34.0f * scale) : 0;
    int styleGap = showStyle ? (int)(6.0f * scale) : 0;
    int totalH = barH + styleGap + styleH;

    /* Determine monitor containing selection or custom toolbar anchor */
    POINT monRef = g_snip.toolbarDragged ? g_snip.toolbarCustomPos : anchor;
    POINT monPt = {g_snip.screen.vx + ClampI(monRef.x - 1, 0, g_snip.screen.width - 1),
                   g_snip.screen.vy + ClampI(monRef.y - 1, 0, g_snip.screen.height - 1)};
    HMONITOR hMon = MonitorFromPoint(monPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT monRect = {0, 0, g_snip.screen.width, g_snip.screen.height};
    if (GetMonitorInfoW(hMon, &mi)) {
        monRect.left   = ClampI(mi.rcMonitor.left   - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.top    = ClampI(mi.rcMonitor.top    - g_snip.screen.vy, 0, g_snip.screen.height);
        monRect.right  = ClampI(mi.rcMonitor.right  - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.bottom = ClampI(mi.rcMonitor.bottom - g_snip.screen.vy, 0, g_snip.screen.height);
    }

    int margin = (int)(10.0f * scale);
    int bx, by;
    BOOL placeAbove = FALSE;

    if (g_snip.toolbarDragged) {
        bx = ClampI(g_snip.toolbarCustomPos.x, monRect.left + margin, monRect.right - barW - margin);
        by = ClampI(g_snip.toolbarCustomPos.y, monRect.top + margin, monRect.bottom - barH - margin);
        if (showStyle && by + barH + styleGap + styleH + margin > monRect.bottom) {
            placeAbove = TRUE;
        }
    } else {
        bx = g_snip.selRect.right - barW;
        bx = ClampI(bx, monRect.left + margin, monRect.right - barW - margin);
        if (bx < monRect.left + margin) bx = monRect.left + margin;

        by = g_snip.selRect.bottom + margin;
        if (by + totalH + margin > monRect.bottom) {
            if (g_snip.selRect.top - totalH - margin >= monRect.top) {
                placeAbove = TRUE;
                by = g_snip.selRect.top - totalH - margin;
            } else {
                by = monRect.bottom - totalH - margin - (int)(6.0f * scale);
            }
        }
    }

    int mainY = (!g_snip.toolbarDragged && showStyle && placeAbove) ? (by + styleH + styleGap) : by;
    SetRect(&g_snip.toolbarRect, bx, mainY, bx + barW, mainY + barH);
    SetRect(&g_snip.toolbarGripRect, bx + 2, mainY + 2, bx + padX + gripW - 2, mainY + barH - 2);

    int cx = bx + padX + gripW;
    for (int i = 0; i < 15; i++) {
        if (defs[i].sep) cx += sepW;
        int bw = (defs[i].id == TB_DONE) ? doneW : btnSize;
        g_snip.buttons[i].id = defs[i].id;
        g_snip.buttons[i].tooltip = defs[i].tip;
        g_snip.buttons[i].isSeparatorBefore = defs[i].sep;
        SetRect(&g_snip.buttons[i].rect, cx, mainY + padY, cx + bw, mainY + padY + btnSize);
        cx += bw + btnGap;
    }
    g_snip.buttonCount = 15;

    if (showStyle) {
        int sy = placeAbove ? (mainY - styleH - styleGap) : (mainY + barH + styleGap);
        int swPad = (int)(10.0f * scale);
        int dotSize = (int)(22.0f * scale);
        int dotGap  = (int)(4.0f * scale);
        int swSize  = (int)(18.0f * scale);
        int swGap   = (int)(6.0f * scale);
        int modeW   = (int)(44.0f * scale);
        int modeGap = (int)(6.0f * scale);

        int styleW;
        if (g_snip.activeTool == TOOL_MOSAIC) {
            styleW = swPad * 2 + 3 * dotSize + 2 * dotGap + sepW + 2 * modeW + modeGap;
        } else {
            styleW = swPad * 2 + 3 * dotSize + 2 * dotGap + sepW + 8 * swSize + 7 * swGap;
        }
        int sx = ClampI(g_snip.toolbarRect.left, monRect.left + margin, monRect.right - styleW - margin);
        SetRect(&g_snip.styleBarRect, sx, sy, sx + styleW, sy + styleH);

        int px = sx + swPad;
        int cy = sy + styleH / 2;
        for (int i = 0; i < 3; i++) {
            g_snip.sizeItems[i].level = i;
            SetRect(&g_snip.sizeItems[i].rect, px, cy - dotSize / 2, px + dotSize, cy + dotSize / 2);
            px += dotSize + dotGap;
        }
        px += sepW - dotGap;
        if (g_snip.activeTool == TOOL_MOSAIC) {
            int mh = (int)(22.0f * scale);
            SetRect(&g_snip.mosaicModeRects[0], px, cy - mh / 2, px + modeW, cy + mh / 2);
            px += modeW + modeGap;
            SetRect(&g_snip.mosaicModeRects[1], px, cy - mh / 2, px + modeW, cy + mh / 2);
            for (int i = 0; i < 8; i++) SetRectEmpty(&g_snip.swatches[i].rect);
        } else {
            for (int i = 0; i < 8; i++) {
                g_snip.swatches[i].color = kPaletteColors[i];
                SetRect(&g_snip.swatches[i].rect, px, cy - swSize / 2, px + swSize, cy + swSize / 2);
                px += swSize + swGap;
            }
        }
    }
}

/** @brief 对选区四角及四条完整边框执行拖拽调整命中测试。 */
static HitHandle HitTestResizeHandle(POINT pt) {
    if (g_snip.state != SNIP_SELECTED) return HR_NONE;
    float scale = GetSnipDpiScale(pt);
    int cornerR = (int)(10.0f * scale);
    int edgeR   = (int)(6.0f * scale);
    RECT sr = g_snip.selRect;

    /* 1. Check the 4 corners first */
    if (abs(pt.x - sr.left)  <= cornerR && abs(pt.y - sr.top)    <= cornerR) return HR_TL;
    if (abs(pt.x - sr.right) <= cornerR && abs(pt.y - sr.top)    <= cornerR) return HR_TR;
    if (abs(pt.x - sr.right) <= cornerR && abs(pt.y - sr.bottom) <= cornerR) return HR_BR;
    if (abs(pt.x - sr.left)  <= cornerR && abs(pt.y - sr.bottom) <= cornerR) return HR_BL;

    /* 2. Check the entire length of each of the 4 borders */
    if (pt.x >= sr.left - edgeR && pt.x <= sr.right + edgeR) {
        if (abs(pt.y - sr.top)    <= edgeR) return HR_T;
        if (abs(pt.y - sr.bottom) <= edgeR) return HR_B;
    }
    if (pt.y >= sr.top - edgeR && pt.y <= sr.bottom + edgeR) {
        if (abs(pt.x - sr.left)  <= edgeR) return HR_L;
        if (abs(pt.x - sr.right) <= edgeR) return HR_R;
    }
    return HR_NONE;
}

static ToolbarBtnId HitTestToolbar(POINT pt) {
    if (!PtInRect(&g_snip.toolbarRect, pt)) return TB_NONE;
    for (int i = 0; i < g_snip.buttonCount; i++) {
        if (PtInRect(&g_snip.buttons[i].rect, pt)) {
            return g_snip.buttons[i].id;
        }
    }
    return TB_NONE;
}

static BOOL HitTestStyleBar(POINT pt, int *outSizeIdx, int *outSwatchIdx, int *outMosaicMode) {
    if (outSizeIdx) *outSizeIdx = -1;
    if (outSwatchIdx) *outSwatchIdx = -1;
    if (outMosaicMode) *outMosaicMode = -1;
    if (IsRectEmpty(&g_snip.styleBarRect) || !PtInRect(&g_snip.styleBarRect, pt)) return FALSE;

    for (int i = 0; i < 3; i++) {
        if (PtInRect(&g_snip.sizeItems[i].rect, pt)) {
            if (outSizeIdx) *outSizeIdx = i;
            return TRUE;
        }
    }
    if (g_snip.activeTool == TOOL_MOSAIC) {
        for (int i = 0; i < 2; i++) {
            if (PtInRect(&g_snip.mosaicModeRects[i], pt)) {
                if (outMosaicMode) *outMosaicMode = i;
                return TRUE;
            }
        }
        return TRUE;
    }
    for (int i = 0; i < 8; i++) {
        if (PtInRect(&g_snip.swatches[i].rect, pt)) {
            if (outSwatchIdx) *outSwatchIdx = i;
            return TRUE;
        }
    }
    return TRUE;
}

static AnnotTool ToolbarBtnToAnnotTool(ToolbarBtnId id) {
    switch (id) {
        case TB_RECT:        return TOOL_RECT;
        case TB_ELLIPSE:     return TOOL_ELLIPSE;
        case TB_ARROW:       return TOOL_ARROW;
        case TB_BRUSH:       return TOOL_BRUSH;
        case TB_HIGHLIGHTER: return TOOL_HIGHLIGHTER;
        case TB_MOSAIC:      return TOOL_MOSAIC;
        case TB_TEXT:        return TOOL_TEXT;
        case TB_STEP:        return TOOL_STEP;
        default:             return TOOL_NONE;
    }
}

static GpBitmap *RenderFinalSelectionBitmap(void) {
    CommitOrCancelTextEdit(TRUE);
    return Annot_RenderRegionToGpBitmap(
        g_snip.screen.width, g_snip.screen.height, g_snip.screen.pixels,
        g_snip.selRect, &g_snip.annots, NULL);
}

static void ActionCopyAndExit(void) {
    GpBitmap *bmp = RenderFinalSelectionBitmap();
    if (bmp) {
        Img_CopyGpBitmapToClipboard(g_snip.hwnd, bmp);
        GdipDisposeImage((GpImage *)bmp);
    }
    Snip_Cancel();
}

static void ActionPinAndExit(void) {
    GpBitmap *bmp = RenderFinalSelectionBitmap();
    int sx = g_snip.screen.vx + g_snip.selRect.left;
    int sy = g_snip.screen.vy + g_snip.selRect.top;
    Snip_Cancel();
    if (bmp) {
        Pin_CreateFromGpBitmap(bmp, sx, sy, TRUE);
    }
}

static void ActionOcrAndExit(void) {
    GpBitmap *bmp = RenderFinalSelectionBitmap();
    POINT anchor = {
        g_snip.screen.vx + g_snip.selRect.left,
        g_snip.screen.vy + g_snip.selRect.bottom + 8
    };
    Snip_Cancel();
    if (bmp) {
        Ocr_RecognizeAndShowAsync(App_GetMainHwnd(), bmp, anchor, TRUE);
    }
}

static void ActionSaveAndExit(void) {
    GpBitmap *bmp = RenderFinalSelectionBitmap();
    if (!bmp) return;

    AppConfig *cfg = App_GetConfig();
    SetWindowPos(g_snip.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    BOOL saved = Img_SaveDialogAndExport(g_snip.hwnd, bmp, cfg->lastSaveDir, MAX_PATH);
    GdipDisposeImage((GpImage *)bmp);

    if (saved) {
        App_SaveConfig();
        Snip_Cancel();
    } else if (g_snip.hwnd) {
        SetWindowPos(g_snip.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(g_snip.hwnd);
        SetFocus(g_snip.hwnd);
    }
}

static void CopyCursorColor(void) {
    int x = ClampI(g_snip.curPt.x, 0, g_snip.screen.width - 1);
    int y = ClampI(g_snip.curPt.y, 0, g_snip.screen.height - 1);
    uint32_t px = g_snip.screen.pixels[(size_t)y * (size_t)g_snip.screen.width + x];
    uint8_t r = (uint8_t)((px >> 16) & 0xFFu);
    uint8_t g = (uint8_t)((px >> 8) & 0xFFu);
    uint8_t b = (uint8_t)(px & 0xFFu);

    wchar_t colStr[48];
    if (App_GetConfig()->colorFormatRgb) {
        swprintf(colStr, 48, L"rgb(%d, %d, %d)", r, g, b);
    } else {
        swprintf(colStr, 48, L"#%02X%02X%02X", r, g, b);
    }
    Img_CopyTextToClipboard(g_snip.hwnd, colStr);

    wchar_t toast[80];
    swprintf(toast, 80, L"已复制 %s", colStr);
    ShowToast(toast);
}

static void DrawToolbarIcon(GpGraphics *gfx, ToolbarBtnId id, RECT r, ARGB color, float scale) {
    float cx = (r.left + r.right) * 0.5f;
    float cy = (r.top + r.bottom) * 0.5f;
    float u = 7.5f * scale;

    GpPen *pen = NULL;
    GpSolidFill *fill = NULL;
    GdipCreatePen1(color, 1.7f * scale, UnitPixel, &pen);
    GdipCreateSolidFill(color, &fill);
    if (!pen || !fill) {
        if (pen) GdipDeletePen(pen);
        if (fill) GdipDeleteBrush((GpBrush *)fill);
        return;
    }
    GdipSetPenStartCap(pen, LineCapRound);
    GdipSetPenEndCap(pen, LineCapRound);
    GdipSetPenLineJoin(pen, LineJoinRound);

    switch (id) {
        case TB_RECT:
            GdipDrawRectangle(gfx, pen, cx - u, cy - u * 0.78f, u * 2.0f, u * 1.56f);
            break;
        case TB_ELLIPSE:
            GdipDrawEllipse(gfx, pen, cx - u, cy - u * 0.78f, u * 2.0f, u * 1.56f);
            break;
        case TB_ARROW: {
            float x0 = cx - u * 0.9f, y0 = cy + u * 0.85f;
            float x1 = cx + u * 0.9f, y1 = cy - u * 0.85f;
            GdipDrawLine(gfx, pen, x0, y0, x1, y1);
            GdipDrawLine(gfx, pen, x1, y1, x1 - u * 0.75f, y1 + u * 0.12f);
            GdipDrawLine(gfx, pen, x1, y1, x1 - u * 0.12f, y1 + u * 0.75f);
            break;
        }
        case TB_BRUSH: {
            PointF pts[4] = {
                {cx - u * 0.9f, cy + u * 0.4f},
                {cx - u * 0.25f, cy - u * 0.65f},
                {cx + u * 0.35f, cy + u * 0.6f},
                {cx + u * 0.95f, cy - u * 0.45f}
            };
            GdipDrawCurve2(gfx, pen, pts, 4, 0.5f);
            break;
        }
        case TB_HIGHLIGHTER: {
            GpPen *wide = NULL;
            ARGB hlCol = (color & 0x00FFFFFFu) | 0xAA000000u;
            GdipCreatePen1(hlCol, 4.0f * scale, UnitPixel, &wide);
            if (wide) {
                GdipSetPenStartCap(wide, LineCapRound);
                GdipSetPenEndCap(wide, LineCapRound);
                GdipDrawLine(gfx, wide, cx - u * 0.85f, cy + u * 0.4f, cx + u * 0.85f, cy - u * 0.4f);
                GdipDeletePen(wide);
            }
            break;
        }
        case TB_MOSAIC: {
            float s = u * 0.62f;
            float ox = cx - s * 1.5f;
            float oy = cy - s * 1.5f;
            for (int rIdx = 0; rIdx < 3; rIdx++) {
                for (int cIdx = 0; cIdx < 3; cIdx++) {
                    if ((rIdx + cIdx) % 2 == 0) {
                        GdipFillRectangle(gfx, (GpBrush *)fill, ox + cIdx * s, oy + rIdx * s, s * 0.92f, s * 0.92f);
                    } else {
                        GpSolidFill *dimFill = NULL;
                        GdipCreateSolidFill((color & 0x00FFFFFFu) | 0x55000000u, &dimFill);
                        if (dimFill) {
                            GdipFillRectangle(gfx, (GpBrush *)dimFill, ox + cIdx * s, oy + rIdx * s, s * 0.92f, s * 0.92f);
                            GdipDeleteBrush((GpBrush *)dimFill);
                        }
                    }
                }
            }
            break;
        }
        case TB_TEXT: {
            GdipDrawLine(gfx, pen, cx - u * 0.8f, cy - u * 0.78f, cx + u * 0.8f, cy - u * 0.78f);
            GdipDrawLine(gfx, pen, cx, cy - u * 0.78f, cx, cy + u * 0.85f);
            GdipDrawLine(gfx, pen, cx - u * 0.35f, cy + u * 0.85f, cx + u * 0.35f, cy + u * 0.85f);
            break;
        }
        case TB_STEP: {
            GdipDrawEllipse(gfx, pen, cx - u * 0.9f, cy - u * 0.9f, u * 1.8f, u * 1.8f);
            GdipDrawLine(gfx, pen, cx, cy - u * 0.42f, cx, cy + u * 0.45f);
            GdipDrawLine(gfx, pen, cx - u * 0.28f, cy - u * 0.2f, cx, cy - u * 0.42f);
            break;
        }
        case TB_UNDO: {
            GdipDrawArc(gfx, pen, cx - u * 0.75f, cy - u * 0.35f, u * 1.55f, u * 1.25f, 190.0f, 195.0f);
            GdipDrawLine(gfx, pen, cx - u * 0.82f, cy - u * 0.1f, cx - u * 0.82f, cy - u * 0.72f);
            GdipDrawLine(gfx, pen, cx - u * 0.82f, cy - u * 0.1f, cx - u * 0.22f, cy - u * 0.15f);
            break;
        }
        case TB_REDO: {
            GdipDrawArc(gfx, pen, cx - u * 0.8f, cy - u * 0.35f, u * 1.55f, u * 1.25f, 350.0f, -195.0f);
            GdipDrawLine(gfx, pen, cx + u * 0.82f, cy - u * 0.1f, cx + u * 0.82f, cy - u * 0.72f);
            GdipDrawLine(gfx, pen, cx + u * 0.82f, cy - u * 0.1f, cx + u * 0.22f, cy - u * 0.15f);
            break;
        }
        case TB_OCR: {
            /* Scanner corners + text lines */
            float m = u * 0.9f;
            float arm = u * 0.48f;
            GdipDrawLine(gfx, pen, cx - m, cy - m, cx - m + arm, cy - m);
            GdipDrawLine(gfx, pen, cx - m, cy - m, cx - m, cy - m + arm);
            GdipDrawLine(gfx, pen, cx + m, cy - m, cx + m - arm, cy - m);
            GdipDrawLine(gfx, pen, cx + m, cy - m, cx + m, cy - m + arm);
            GdipDrawLine(gfx, pen, cx - m, cy + m, cx - m + arm, cy + m);
            GdipDrawLine(gfx, pen, cx - m, cy + m, cx - m, cy + m - arm);
            GdipDrawLine(gfx, pen, cx + m, cy + m, cx + m - arm, cy + m);
            GdipDrawLine(gfx, pen, cx + m, cy + m, cx + m, cy + m - arm);
            /* Inner text bars */
            GdipDrawLine(gfx, pen, cx - u * 0.48f, cy - u * 0.32f, cx + u * 0.48f, cy - u * 0.32f);
            GdipDrawLine(gfx, pen, cx - u * 0.48f, cy, cx + u * 0.48f, cy);
            GdipDrawLine(gfx, pen, cx - u * 0.48f, cy + u * 0.32f, cx + u * 0.18f, cy + u * 0.32f);
            break;
        }
        case TB_PIN: {
            /* Pushpin icon */
            GdipDrawLine(gfx, pen, cx - u * 0.2f, cy - u * 0.85f, cx + u * 0.85f, cy + u * 0.2f);
            GdipDrawLine(gfx, pen, cx - u * 0.55f, cy - u * 0.15f, cx + u * 0.15f, cy + u * 0.55f);
            GdipDrawLine(gfx, pen, cx - u * 0.05f, cy - u * 0.65f, cx - u * 0.4f, cy - u * 0.02f);
            GdipDrawLine(gfx, pen, cx + u * 0.65f, cy + u * 0.05f, cx + u * 0.02f, cy + u * 0.4f);
            GdipDrawLine(gfx, pen, cx - u * 0.2f, cy + u * 0.2f, cx - u * 0.85f, cy + u * 0.85f);
            break;
        }
        case TB_SAVE: {
            GdipDrawLine(gfx, pen, cx, cy - u * 0.85f, cx, cy + u * 0.35f);
            GdipDrawLine(gfx, pen, cx - u * 0.48f, cy - u * 0.08f, cx, cy + u * 0.4f);
            GdipDrawLine(gfx, pen, cx + u * 0.48f, cy - u * 0.08f, cx, cy + u * 0.4f);
            GdipDrawLine(gfx, pen, cx - u * 0.85f, cy + u * 0.55f, cx - u * 0.85f, cy + u * 0.82f);
            GdipDrawLine(gfx, pen, cx - u * 0.85f, cy + u * 0.82f, cx + u * 0.85f, cy + u * 0.82f);
            GdipDrawLine(gfx, pen, cx + u * 0.85f, cy + u * 0.82f, cx + u * 0.85f, cy + u * 0.55f);
            break;
        }
        case TB_CANCEL: {
            GdipDrawLine(gfx, pen, cx - u * 0.68f, cy - u * 0.68f, cx + u * 0.68f, cy + u * 0.68f);
            GdipDrawLine(gfx, pen, cx + u * 0.68f, cy - u * 0.68f, cx - u * 0.68f, cy + u * 0.68f);
            break;
        }
        case TB_DONE: {
            GdipDrawLine(gfx, pen, cx - u * 0.82f, cy + u * 0.05f, cx - u * 0.2f, cy + u * 0.68f);
            GdipDrawLine(gfx, pen, cx - u * 0.2f, cy + u * 0.68f, cx + u * 0.86f, cy - u * 0.58f);
            break;
        }
        default:
            break;
    }

    GdipDeletePen(pen);
    GdipDeleteBrush((GpBrush *)fill);
}

static void EnsureSelectionCache(RECT sr) {
    int sw = sr.right - sr.left;
    int sh = sr.bottom - sr.top;
    if (sw <= 0 || sh <= 0) return;

    BOOL hasAnnots = (g_snip.annots.count > 0) || g_snip.hasDraft;
    if (!hasAnnots) {
        g_snip.selCacheDirty = FALSE;
        return;
    }

    if (!g_snip.selCacheBmp || g_snip.selCacheW != sw || g_snip.selCacheH != sh) {
        if (g_snip.selCacheBmp) {
            DeleteObject(g_snip.selCacheBmp);
            g_snip.selCacheBmp = NULL;
            g_snip.selCachePixels = NULL;
        }
        g_snip.selCacheBmp = Img_CreateDIB32(sw, sh, &g_snip.selCachePixels);
        if (!g_snip.selCacheBmp) return;
        if (!g_snip.selCacheDC) g_snip.selCacheDC = CreateCompatibleDC(g_snip.screenDC);
        SelectObject(g_snip.selCacheDC, g_snip.selCacheBmp);
        g_snip.selCacheW = sw;
        g_snip.selCacheH = sh;
        g_snip.selCacheDirty = TRUE;
    }

    if (g_snip.selCacheDirty && g_snip.selCachePixels) {
        const AnnotationItem *draft = g_snip.hasDraft ? &g_snip.draftItem : NULL;
        Annot_RenderRegionToDIB32(
            g_snip.screen.width, g_snip.screen.height, g_snip.screen.pixels,
            sr, &g_snip.annots, draft, g_snip.selCachePixels, sw);
        g_snip.selCacheDirty = FALSE;
    }
}

typedef struct {
    const wchar_t *key;
    const wchar_t *label;
} KeycapHintItem;

static float MeasureTextW(GpGraphics *gfx, GpFont *font, GpStringFormat *sf, const wchar_t *text, float scale) {
    if (!gfx || !font || !sf || !text || !text[0]) return 0.0f;
    RectF layout = {0.0f, 0.0f, 600.0f * scale, 48.0f * scale};
    RectF bound = {0};
    GdipMeasureString(gfx, text, -1, font, &layout, sf, &bound, NULL, NULL);
    return bound.Width;
}

static float MeasureKeycapItemsWidth(GpGraphics *gfx, GpFont *fontKey, GpFont *fontLabel,
                                     GpStringFormat *sf, const KeycapHintItem *items, int count,
                                     float padX, float gapX, float scale) {
    float total = 0.0f;
    for (int i = 0; i < count; i++) {
        float kw = MeasureTextW(gfx, fontKey, sf, items[i].key, scale) + padX * 2.0f;
        float lw = (items[i].label && items[i].label[0])
                   ? (3.5f * scale + MeasureTextW(gfx, fontLabel, sf, items[i].label, scale))
                   : 0.0f;
        total += kw + lw;
        if (i + 1 < count) total += gapX;
    }
    return total;
}

static void DrawKeycapItems(GpGraphics *gfx, GpFont *fontKey, GpFont *fontLabel,
                            GpStringFormat *sfCenter, GpStringFormat *sfNear,
                            const KeycapHintItem *items, int count,
                            float startX, float rowY, float rowH, float padX, float gapX,
                            ARGB capBg, ARGB capBorder, ARGB keyCol, ARGB labelCol, float scale) {
    GpSolidFill *keyBrush = NULL;
    GpSolidFill *lblBrush = NULL;
    GdipCreateSolidFill(keyCol, &keyBrush);
    GdipCreateSolidFill(labelCol, &lblBrush);
    float x = startX;
    float capH = rowH - 2.0f * scale;
    float capY = rowY + 1.0f * scale;

    for (int i = 0; i < count; i++) {
        float kw = MeasureTextW(gfx, fontKey, sfNear, items[i].key, scale) + padX * 2.0f;
        if (kw < 14.0f * scale) kw = 14.0f * scale;
        FillRoundRect(gfx, capBg, capBorder, 1.0f * scale, x, capY, kw, capH, 3.5f * scale);
        if (keyBrush && fontKey && sfCenter) {
            RectF kr = {x, capY, kw, capH};
            GdipDrawString(gfx, items[i].key, -1, fontKey, &kr, sfCenter, (GpBrush *)keyBrush);
        }
        x += kw;
        if (items[i].label && items[i].label[0]) {
            x += 3.5f * scale;
            float lw = MeasureTextW(gfx, fontLabel, sfNear, items[i].label, scale) + 4.0f * scale;
            if (lblBrush && fontLabel && sfNear) {
                RectF lr = {x, rowY, lw, rowH};
                GdipDrawString(gfx, items[i].label, -1, fontLabel, &lr, sfNear, (GpBrush *)lblBrush);
            }
            x += lw - 4.0f * scale;
        }
        x += gapX;
    }

    if (keyBrush) GdipDeleteBrush((GpBrush *)keyBrush);
    if (lblBrush) GdipDeleteBrush((GpBrush *)lblBrush);
}

/** @brief 绘制 25x13 像素网格放大镜及曜石黑色值/快捷键信息舱。 */
static void DrawMagnifier(GpGraphics *gfx, POINT pt, const RECT *activeRect) {
    float scale = GetSnipDpiScale(pt);
    int gridW = 25; /* Tools3000-style wide 25x13 pixel loupe */
    int gridH = 13;
    int cell = (int)(8.0f * scale);
    if (cell < 6) cell = 6;
    int zoomW = gridW * cell;
    int zoomH = gridH * cell;
    int infoH = (int)(64.0f * scale);
    int boxW = zoomW;
    int boxH = zoomH + infoH;

    /* Monitor bounds for clean placement */
    POINT screenPt = {g_snip.screen.vx + pt.x, g_snip.screen.vy + pt.y};
    HMONITOR hMon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT monRect = {0, 0, g_snip.screen.width, g_snip.screen.height};
    if (GetMonitorInfoW(hMon, &mi)) {
        monRect.left   = ClampI(mi.rcMonitor.left   - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.top    = ClampI(mi.rcMonitor.top    - g_snip.screen.vy, 0, g_snip.screen.height);
        monRect.right  = ClampI(mi.rcMonitor.right  - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.bottom = ClampI(mi.rcMonitor.bottom - g_snip.screen.vy, 0, g_snip.screen.height);
    }

    int off = (int)(18.0f * scale);
    int bx = pt.x + off;
    int by = pt.y + off;
    if (bx + boxW + 8 > monRect.right)  bx = pt.x - boxW - off;
    if (by + boxH + 8 > monRect.bottom) by = pt.y - boxH - off;
    bx = ClampI(bx, monRect.left + 4, monRect.right - boxW - 4);
    by = ClampI(by, monRect.top + 4, monRect.bottom - boxH - 4);

    if (bx < 0 || by < 0 || bx + boxW > g_snip.screen.width || by + boxH > g_snip.screen.height) {
        return;
    }

    /* Flush pending GDI+ operations before writing zoomed pixels directly to backPixels */
    GdipFlush(gfx, FlushIntentionSync);

    /* Render 25x13 crisp zoomed cells directly into backPixels */
    int halfW = gridW / 2;
    int halfH = gridH / 2;
    for (int gy = 0; gy < gridH; gy++) {
        int sy = pt.y + gy - halfH;
        for (int gx = 0; gx < gridW; gx++) {
            int sx = pt.x + gx - halfW;
            uint32_t px = 0xFF0C0E13u;
            if (sx >= 0 && sx < g_snip.screen.width && sy >= 0 && sy < g_snip.screen.height) {
                px = g_snip.screen.pixels[(size_t)sy * (size_t)g_snip.screen.width + sx] | 0xFF000000u;
            }
            int dx0 = bx + gx * cell;
            int dy0 = by + gy * cell;
            for (int py = 0; py < cell; py++) {
                uint32_t *row = g_snip.backPixels + (size_t)(dy0 + py) * (size_t)g_snip.screen.width + dx0;
                for (int pxIdx = 0; pxIdx < cell; pxIdx++) {
                    row[pxIdx] = px;
                }
            }
        }
    }

    /* Tools3000 Obsidian Ink crosshair bands (#3B82F6 @ 34%) + center pixel frame */
    float cx = (float)(bx + halfW * cell);
    float cy = (float)(by + halfH * cell);
    GpSolidFill *bandFill = NULL;
    GdipCreateSolidFill(0x573B82F6u, &bandFill);
    if (bandFill) {
        GdipFillRectangle(gfx, (GpBrush *)bandFill, (REAL)bx, cy, cx - (float)bx, (REAL)cell);
        GdipFillRectangle(gfx, (GpBrush *)bandFill, cx + (float)cell, cy,
                          (float)(bx + zoomW) - (cx + (float)cell), (REAL)cell);
        GdipFillRectangle(gfx, (GpBrush *)bandFill, cx, (REAL)by, (REAL)cell, cy - (float)by);
        GdipFillRectangle(gfx, (GpBrush *)bandFill, cx, cy + (float)cell,
                          (REAL)cell, (float)(by + zoomH) - (cy + (float)cell));
        GdipDeleteBrush((GpBrush *)bandFill);
    }

    GpPen *centerDarkPen = NULL, *centerWhitePen = NULL;
    GdipCreatePen1(0xBB0F172Au, 2.2f * scale, UnitPixel, &centerDarkPen);
    GdipCreatePen1(0xFFFFFFFFu, 1.2f * scale, UnitPixel, &centerWhitePen);
    if (centerDarkPen) {
        GdipDrawRectangle(gfx, centerDarkPen, cx, cy, (REAL)cell, (REAL)cell);
        GdipDeletePen(centerDarkPen);
    }
    if (centerWhitePen) {
        GdipDrawRectangle(gfx, centerWhitePen, cx, cy, (REAL)cell, (REAL)cell);
        GdipDeletePen(centerWhitePen);
    }

    /* Obsidian Ink bottom info dock */
    GpSolidFill *infoBg = NULL;
    GdipCreateSolidFill(0xEB0C0E13u, &infoBg);
    if (infoBg) {
        GdipFillRectangle(gfx, (GpBrush *)infoBg, (REAL)bx, (REAL)(by + zoomH), (REAL)boxW, (REAL)infoH);
        GdipDeleteBrush((GpBrush *)infoBg);
    }

    GpPen *divPen = NULL, *outerPen = NULL, *innerPen = NULL;
    GdipCreatePen1(0x28FFFFFFu, 1.0f * scale, UnitPixel, &divPen);
    GdipCreatePen1(0x550F172Au, 2.2f * scale, UnitPixel, &outerPen);
    GdipCreatePen1(0x38FFFFFFu, 1.0f * scale, UnitPixel, &innerPen);
    if (divPen) {
        GdipDrawLine(gfx, divPen, (REAL)bx, (REAL)(by + zoomH), (REAL)(bx + boxW), (REAL)(by + zoomH));
        GdipDeletePen(divPen);
    }
    if (outerPen) {
        GdipDrawRectangle(gfx, outerPen, (REAL)bx - 0.5f, (REAL)by - 0.5f, (REAL)boxW + 1.0f, (REAL)boxH + 1.0f);
        GdipDeletePen(outerPen);
    }
    if (innerPen) {
        GdipDrawRectangle(gfx, innerPen, (REAL)bx + 0.5f, (REAL)by + 0.5f, (REAL)boxW - 1.0f, (REAL)boxH - 1.0f);
        GdipDeletePen(innerPen);
    }

    int sampleX = ClampI(pt.x, 0, g_snip.screen.width - 1);
    int sampleY = ClampI(pt.y, 0, g_snip.screen.height - 1);
    uint32_t centerPx = g_snip.screen.pixels[(size_t)sampleY * (size_t)g_snip.screen.width + sampleX];
    uint8_t cr = (uint8_t)((centerPx >> 16) & 0xFFu);
    uint8_t cg = (uint8_t)((centerPx >> 8) & 0xFFu);
    uint8_t cb = (uint8_t)(centerPx & 0xFFu);

    float pad = 8.0f * scale;
    float row1Y = (float)(by + zoomH) + 6.0f * scale;
    float swSize = 11.5f * scale;
    FillRoundRect(gfx, 0xFF000000u | (centerPx & 0x00FFFFFFu), 0x80FFFFFFu, 1.0f * scale,
                  (REAL)bx + pad, row1Y + 1.5f * scale, swSize, swSize, 2.5f * scale);

    GpFontFamily *ff = NULL, *ffMono = NULL;
    GpFont *fontColor = NULL, *fontText = NULL, *fontKey = NULL, *fontHint = NULL;
    GpStringFormat *sfNear = NULL, *sfCenter = NULL, *sfFar = NULL;
    GpSolidFill *txtWhite = NULL, *txtMuted = NULL, *txtInfo = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    if (GdipCreateFontFamilyFromName(L"Consolas", NULL, &ffMono) != Ok) {
        ffMono = NULL;
    }
    if (ffMono) {
        GdipCreateFont(ffMono, 11.5f * scale, FontStyleBold, UnitPixel, &fontColor);
    } else if (ff) {
        GdipCreateFont(ff, 11.5f * scale, FontStyleBold, UnitPixel, &fontColor);
    }
    if (ff) {
        GdipCreateFont(ff, 10.0f * scale, FontStyleRegular, UnitPixel, &fontText);
        GdipCreateFont(ff, 9.0f * scale, FontStyleBold, UnitPixel, &fontKey);
        GdipCreateFont(ff, 9.0f * scale, FontStyleRegular, UnitPixel, &fontHint);
    }
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sfNear);
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sfCenter);
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sfFar);
    if (sfNear)   GdipSetStringFormatLineAlign(sfNear, StringAlignmentCenter);
    if (sfCenter) {
        GdipSetStringFormatAlign(sfCenter, StringAlignmentCenter);
        GdipSetStringFormatLineAlign(sfCenter, StringAlignmentCenter);
    }
    if (sfFar) {
        GdipSetStringFormatAlign(sfFar, StringAlignmentFar);
        GdipSetStringFormatLineAlign(sfFar, StringAlignmentCenter);
    }
    GdipCreateSolidFill(0xFFF8FAFCu, &txtWhite);
    GdipCreateSolidFill(0xFF94A3B8u, &txtMuted);
    GdipCreateSolidFill(0xFFCBD5E1u, &txtInfo);

    wchar_t colorStr[40];
    if (App_GetConfig()->colorFormatRgb) {
        swprintf(colorStr, 40, L"%d, %d, %d", cr, cg, cb);
    } else {
        swprintf(colorStr, 40, L"#%02X%02X%02X", cr, cg, cb);
    }
    wchar_t coordStr[40];
    swprintf(coordStr, 40, L"%d, %d", g_snip.screen.vx + sampleX, g_snip.screen.vy + sampleY);

    wchar_t midStr[64];
    if (activeRect && activeRect->right > activeRect->left && activeRect->bottom > activeRect->top) {
        swprintf(midStr, 64, L"当前范围: %d × %d px",
                 (int)(activeRect->right - activeRect->left),
                 (int)(activeRect->bottom - activeRect->top));
    } else {
        wcscpy(midStr, L"点击选窗口 · 按住拖拽自定义");
    }

    if (fontColor && fontText && sfNear && sfFar && txtWhite && txtMuted && txtInfo) {
        RectF rCol = {(REAL)bx + pad + swSize + 6.0f * scale, row1Y - 1.0f * scale,
                      (REAL)boxW * 0.56f, 16.0f * scale};
        RectF rPos = {(REAL)bx + pad, row1Y - 1.0f * scale,
                      (REAL)boxW - pad * 2.0f, 16.0f * scale};
        RectF rMid = {(REAL)bx + pad, row1Y + 17.0f * scale,
                      (REAL)boxW - pad * 2.0f, 16.0f * scale};
        GdipDrawString(gfx, colorStr, -1, fontColor, &rCol, sfNear, (GpBrush *)txtWhite);
        GdipDrawString(gfx, coordStr, -1, fontText, &rPos, sfFar, (GpBrush *)txtMuted);
        GdipDrawString(gfx, midStr, -1, fontText, &rMid, sfNear, (GpBrush *)txtInfo);
    }

    if (fontKey && fontHint && sfCenter && sfNear) {
        const KeycapHintItem keys[3] = {
            {L"C", L"取色"},
            {L"Shift", L"格式"},
            {L"Tab", L"探测"}
        };
        DrawKeycapItems(gfx, fontKey, fontHint, sfCenter, sfNear, keys, 3,
                        (REAL)bx + pad, row1Y + 35.5f * scale, 16.5f * scale,
                        4.0f * scale, 7.0f * scale,
                        0x26FFFFFFu, 0x3DFFFFFFu, 0xFFFFFFFFu, 0xFF94A3B8u, scale);
    }

    if (txtInfo)   GdipDeleteBrush((GpBrush *)txtInfo);
    if (txtMuted)  GdipDeleteBrush((GpBrush *)txtMuted);
    if (txtWhite)  GdipDeleteBrush((GpBrush *)txtWhite);
    if (sfFar)     GdipDeleteStringFormat(sfFar);
    if (sfCenter)  GdipDeleteStringFormat(sfCenter);
    if (sfNear)    GdipDeleteStringFormat(sfNear);
    if (fontHint)  GdipDeleteFont(fontHint);
    if (fontKey)   GdipDeleteFont(fontKey);
    if (fontText)  GdipDeleteFont(fontText);
    if (fontColor) GdipDeleteFont(fontColor);
    if (ffMono)    GdipDeleteFontFamily(ffMono);
    if (ff)        GdipDeleteFontFamily(ff);
}

static void DrawSizeBadge(GpGraphics *gfx, RECT sr) {
    int rw = sr.right - sr.left;
    int rh = sr.bottom - sr.top;
    if (rw <= 0 || rh <= 0) return;

    POINT pt = {sr.left, sr.top};
    float scale = GetSnipDpiScale(pt);

    wchar_t dimText[48];
    swprintf(dimText, 48, L"%d × %d", rw, rh);
    const wchar_t *unitText = L" px";

    GpFontFamily *ff = NULL;
    GpFont *fontDim = NULL, *fontUnit = NULL;
    GpStringFormat *sfNear = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    if (ff) {
        GdipCreateFont(ff, 11.5f * scale, FontStyleBold, UnitPixel, &fontDim);
        GdipCreateFont(ff, 10.5f * scale, FontStyleRegular, UnitPixel, &fontUnit);
    }
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sfNear);
    if (sfNear) GdipSetStringFormatLineAlign(sfNear, StringAlignmentCenter);

    float dimW = MeasureTextW(gfx, fontDim, sfNear, dimText, scale);
    float unitW = MeasureTextW(gfx, fontUnit, sfNear, unitText, scale);
    if (dimW <= 0.0f) dimW = (float)wcslen(dimText) * 7.2f * scale;
    if (unitW <= 0.0f) unitW = 20.0f * scale;

    float padX = 10.0f * scale;
    float badgeW = padX * 2.0f + dimW + unitW + 2.0f * scale;
    float badgeH = 24.0f * scale;

    POINT monPt = {g_snip.screen.vx + sr.left, g_snip.screen.vy + sr.top};
    HMONITOR hMon = MonitorFromPoint(monPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT monRect = {0, 0, g_snip.screen.width, g_snip.screen.height};
    if (GetMonitorInfoW(hMon, &mi)) {
        monRect.left   = ClampI(mi.rcMonitor.left   - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.top    = ClampI(mi.rcMonitor.top    - g_snip.screen.vy, 0, g_snip.screen.height);
        monRect.right  = ClampI(mi.rcMonitor.right  - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.bottom = ClampI(mi.rcMonitor.bottom - g_snip.screen.vy, 0, g_snip.screen.height);
    }

    float bx = (float)sr.left;
    float by = (float)sr.top - badgeH - 7.0f * scale;
    if (by < (float)monRect.top + 4.0f) {
        bx = (float)sr.left + 8.0f * scale;
        by = (float)sr.top + 8.0f * scale;
    }
    if (bx + badgeW > (float)monRect.right - 4.0f) {
        bx = (float)monRect.right - badgeW - 4.0f;
    }
    if (bx < (float)monRect.left + 4.0f) {
        bx = (float)monRect.left + 4.0f;
    }

    /* Tools3000 Porcelain White capsule with subtle outer shadow */
    FillRoundRect(gfx, 0x160F172Au, 0, 0, bx - 1.0f, by + 1.0f * scale, badgeW + 2.0f, badgeH + 2.0f, 6.5f * scale);
    FillRoundRect(gfx, 0xF7FDFEFFu, 0x240F172Au, 1.0f * scale, bx, by, badgeW, badgeH, 5.5f * scale);

    if (fontDim && fontUnit && sfNear) {
        GpSolidFill *dimBrush = NULL, *unitBrush = NULL;
        GdipCreateSolidFill(0xFF0F172Au, &dimBrush);
        GdipCreateSolidFill(0xFF64748Bu, &unitBrush);
        if (dimBrush) {
            RectF dr = {bx + padX, by, dimW + 4.0f * scale, badgeH};
            GdipDrawString(gfx, dimText, -1, fontDim, &dr, sfNear, (GpBrush *)dimBrush);
            GdipDeleteBrush((GpBrush *)dimBrush);
        }
        if (unitBrush) {
            RectF ur = {bx + padX + dimW, by + 0.5f * scale, unitW + 6.0f * scale, badgeH};
            GdipDrawString(gfx, unitText, -1, fontUnit, &ur, sfNear, (GpBrush *)unitBrush);
            GdipDeleteBrush((GpBrush *)unitBrush);
        }
    }

    if (sfNear) GdipDeleteStringFormat(sfNear);
    if (fontUnit) GdipDeleteFont(fontUnit);
    if (fontDim) GdipDeleteFont(fontDim);
    if (ff) GdipDeleteFontFamily(ff);
}

/** @brief 绘制黑色悬浮工具栏、2x3 拖拽手柄及样式选择子栏。 */
static void DrawToolbarUI(GpGraphics *gfx) {
    if (g_snip.buttonCount <= 0 || IsRectEmpty(&g_snip.toolbarRect)) return;
    POINT anchor = {g_snip.toolbarRect.left, g_snip.toolbarRect.top};
    float scale = GetSnipDpiScale(anchor);

    float tbX = (float)g_snip.toolbarRect.left;
    float tbY = (float)g_snip.toolbarRect.top;
    float tbW = (float)(g_snip.toolbarRect.right - g_snip.toolbarRect.left);
    float tbH = (float)(g_snip.toolbarRect.bottom - g_snip.toolbarRect.top);
    float panelR = 4.0f * scale;
    float itemR  = 3.0f * scale;

    /* 黑色高对比悬浮面板与轻微阴影 */
    FillRoundRect(gfx, 0x36000000u, 0, 0, tbX - 1.0f, tbY + 1.5f * scale, tbW + 2.0f, tbH + 2.0f, panelR + 1.0f * scale);
    FillRoundRect(gfx, 0xEB12151Cu, 0x30FFFFFFu, 1.0f * scale, tbX, tbY, tbW, tbH, panelR);

    /* 左侧 2x3 六点拖拽手柄 */
    if (!IsRectEmpty(&g_snip.toolbarGripRect)) {
        RECT gr = g_snip.toolbarGripRect;
        BOOL gripActive = (g_snip.hoverGrip || g_snip.state == SNIP_DRAG_TOOLBAR);
        if (gripActive) {
            FillRoundRect(gfx, 0x1FFFFFFFu, 0, 0,
                          (REAL)gr.left + 1.0f * scale, (REAL)gr.top + 3.0f * scale,
                          (REAL)(gr.right - gr.left) - 2.0f * scale,
                          (REAL)(gr.bottom - gr.top) - 6.0f * scale, itemR);
        }
        GpSolidFill *dotFill = NULL;
        GdipCreateSolidFill(gripActive ? 0xFFF8FAFCu : 0xFF94A3B8u, &dotFill);
        if (dotFill) {
            float gcx = (gr.left + gr.right) * 0.5f;
            float gcy = (gr.top + gr.bottom) * 0.5f;
            float colGap = 4.2f * scale;
            float rowGap = 4.5f * scale;
            float dotR = 1.35f * scale;
            for (int row = -1; row <= 1; row++) {
                for (int col = 0; col < 2; col++) {
                    float dx = gcx + (col == 0 ? -colGap * 0.5f : colGap * 0.5f);
                    float dy = gcy + (float)row * rowGap;
                    GdipFillEllipse(gfx, (GpBrush *)dotFill, dx - dotR, dy - dotR, dotR * 2.0f, dotR * 2.0f);
                }
            }
            GdipDeleteBrush((GpBrush *)dotFill);
        }

        GpPen *gripDivPen = NULL;
        GdipCreatePen1(0x24FFFFFFu, 1.0f * scale, UnitPixel, &gripDivPen);
        if (gripDivPen) {
            float divX = ((float)gr.right + (float)g_snip.buttons[0].rect.left) * 0.5f;
            GdipDrawLine(gfx, gripDivPen, divX, tbY + 7.0f * scale, divX, tbY + tbH - 7.0f * scale);
            GdipDeletePen(gripDivPen);
        }
    }

    GpPen *sepPen = NULL;
    GdipCreatePen1(0x24FFFFFFu, 1.0f * scale, UnitPixel, &sepPen);

    for (int i = 0; i < g_snip.buttonCount; i++) {
        const ToolbarButton *b = &g_snip.buttons[i];
        if (b->isSeparatorBefore && sepPen) {
            float divX = (float)b->rect.left - 4.5f * scale;
            GdipDrawLine(gfx, sepPen, divX, (REAL)b->rect.top + 4.0f * scale,
                         divX, (REAL)b->rect.bottom - 4.0f * scale);
        }

        AnnotTool mapped = ToolbarBtnToAnnotTool(b->id);
        BOOL isActive = (mapped != TOOL_NONE && g_snip.activeTool == mapped);
        BOOL isDisabled = (b->id == TB_UNDO && !Annot_CanUndo(&g_snip.annots)) ||
                          (b->id == TB_REDO && !Annot_CanRedo(&g_snip.annots));
        BOOL isHover = (!isDisabled && g_snip.hoverBtn == b->id);

        if (b->id == TB_DONE) {
            FillRoundRect(gfx, isHover ? 0xFF059669u : 0xFF10B981u, 0, 0,
                          (REAL)b->rect.left, (REAL)b->rect.top,
                          (REAL)(b->rect.right - b->rect.left),
                          (REAL)(b->rect.bottom - b->rect.top), itemR);
            GpFontFamily *dff = NULL;
            GpFont *dfont = NULL;
            GpStringFormat *dsf = NULL;
            GpSolidFill *dtxt = NULL;
            if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &dff) != Ok) {
                GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &dff);
            }
            if (dff) GdipCreateFont(dff, 11.5f * scale, FontStyleBold, UnitPixel, &dfont);
            GdipCreateStringFormat(0, LANG_NEUTRAL, &dsf);
            GdipCreateSolidFill(0xFFFFFFFFu, &dtxt);
            if (dfont && dsf && dtxt) {
                GdipSetStringFormatAlign(dsf, StringAlignmentCenter);
                GdipSetStringFormatLineAlign(dsf, StringAlignmentCenter);
                RectF dr = {(REAL)b->rect.left, (REAL)b->rect.top,
                            (REAL)(b->rect.right - b->rect.left),
                            (REAL)(b->rect.bottom - b->rect.top)};
                GdipDrawString(gfx, L"✓ 完成", -1, dfont, &dr, dsf, (GpBrush *)dtxt);
            }
            if (dtxt) GdipDeleteBrush((GpBrush *)dtxt);
            if (dsf) GdipDeleteStringFormat(dsf);
            if (dfont) GdipDeleteFont(dfont);
            if (dff) GdipDeleteFontFamily(dff);
            continue;
        }

        if (isActive) {
            FillRoundRect(gfx, 0xFF2563EBu, 0x8860A5FAu, 1.0f * scale,
                          (REAL)b->rect.left, (REAL)b->rect.top,
                          (REAL)(b->rect.right - b->rect.left),
                          (REAL)(b->rect.bottom - b->rect.top), itemR);
        } else if (isHover) {
            FillRoundRect(gfx, 0x1CFFFFFFu, 0, 0,
                          (REAL)b->rect.left, (REAL)b->rect.top,
                          (REAL)(b->rect.right - b->rect.left),
                          (REAL)(b->rect.bottom - b->rect.top), itemR);
        }

        ARGB iconColor = 0xFFE2E8F0u;
        if (isDisabled) iconColor = 0x4594A3B8u;
        else if (isActive) iconColor = 0xFFFFFFFFu;
        else if (b->id == TB_CANCEL) iconColor = 0xFFF87171u;
        else if (b->id == TB_PIN) iconColor = 0xFF38BDF8u;
        else if (b->id == TB_OCR) iconColor = 0xFFC084FCu;

        DrawToolbarIcon(gfx, b->id, b->rect, iconColor, scale);
    }
    if (sepPen) GdipDeletePen(sepPen);

    /* 黑色属性选择子栏（粗细、调色板/马赛克模式） */
    if (!IsRectEmpty(&g_snip.styleBarRect)) {
        float sbX = (float)g_snip.styleBarRect.left;
        float sbY = (float)g_snip.styleBarRect.top;
        float sbW = (float)(g_snip.styleBarRect.right - g_snip.styleBarRect.left);
        float sbH = (float)(g_snip.styleBarRect.bottom - g_snip.styleBarRect.top);
        FillRoundRect(gfx, 0x36000000u, 0, 0, sbX - 1.0f, sbY + 1.5f * scale, sbW + 2.0f, sbH + 2.0f, panelR + 1.0f * scale);
        FillRoundRect(gfx, 0xEB12151Cu, 0x30FFFFFFu, 1.0f * scale, sbX, sbY, sbW, sbH, panelR);

        /* 3 size dots */
        static const float dotRadii[3] = {2.5f, 4.2f, 6.2f};
        for (int i = 0; i < 3; i++) {
            RECT dr = g_snip.sizeItems[i].rect;
            BOOL act = (g_snip.sizeIdx == i);
            BOOL hov = (g_snip.hoverSize == i);
            if (act || hov) {
                FillRoundRect(gfx, act ? 0xFF2563EBu : 0x1CFFFFFFu, act ? 0x8860A5FAu : 0, act ? 1.0f * scale : 0,
                              (REAL)dr.left, (REAL)dr.top,
                              (REAL)(dr.right - dr.left), (REAL)(dr.bottom - dr.top), itemR);
            }
            float r = dotRadii[i] * scale;
            float dcx = (dr.left + dr.right) * 0.5f;
            float dcy = (dr.top + dr.bottom) * 0.5f;
            GpSolidFill *dotBr = NULL;
            GdipCreateSolidFill(act ? 0xFFFFFFFFu : 0xFFCBD5E1u, &dotBr);
            if (dotBr) {
                GdipFillEllipse(gfx, (GpBrush *)dotBr, dcx - r, dcy - r, r * 2.0f, r * 2.0f);
                GdipDeleteBrush((GpBrush *)dotBr);
            }
        }

        /* Separator between sizes and colors / mosaic modes */
        GpPen *sPen = NULL;
        GdipCreatePen1(0x24FFFFFFu, 1.0f * scale, UnitPixel, &sPen);
        if (sPen) {
            float sepX = (g_snip.activeTool == TOOL_MOSAIC)
                         ? ((float)g_snip.mosaicModeRects[0].left - 5.0f * scale)
                         : ((float)g_snip.swatches[0].rect.left - 5.0f * scale);
            GdipDrawLine(gfx, sPen, sepX, (REAL)g_snip.styleBarRect.top + 6.0f * scale,
                         sepX, (REAL)g_snip.styleBarRect.bottom - 6.0f * scale);
            GdipDeletePen(sPen);
        }

        if (g_snip.activeTool == TOOL_MOSAIC) {
            static const wchar_t *modeLabels[2] = {L"涂抹", L"框选"};
            GpFontFamily *mff = NULL;
            GpFont *mfont = NULL;
            GpStringFormat *msf = NULL;
            if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &mff) != Ok) {
                GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &mff);
            }
            if (mff) GdipCreateFont(mff, 11.0f * scale, FontStyleRegular, UnitPixel, &mfont);
            GdipCreateStringFormat(0, LANG_NEUTRAL, &msf);
            if (msf) {
                GdipSetStringFormatAlign(msf, StringAlignmentCenter);
                GdipSetStringFormatLineAlign(msf, StringAlignmentCenter);
            }
            for (int i = 0; i < 2; i++) {
                RECT mr = g_snip.mosaicModeRects[i];
                BOOL act = ((i == 0 && g_snip.mosaicBrushMode) || (i == 1 && !g_snip.mosaicBrushMode));
                BOOL hov = (g_snip.hoverMosaicMode == i);
                FillRoundRect(gfx, act ? 0xFF2563EBu : (hov ? 0x24FFFFFFu : 0x12FFFFFFu),
                              0, 0, (REAL)mr.left, (REAL)mr.top,
                              (REAL)(mr.right - mr.left), (REAL)(mr.bottom - mr.top), itemR);
                if (mfont && msf) {
                    GpSolidFill *mtb = NULL;
                    GdipCreateSolidFill(act ? 0xFFFFFFFFu : 0xFFE2E8F0u, &mtb);
                    if (mtb) {
                        RectF tr = {(REAL)mr.left, (REAL)mr.top,
                                    (REAL)(mr.right - mr.left), (REAL)(mr.bottom - mr.top)};
                        GdipDrawString(gfx, modeLabels[i], -1, mfont, &tr, msf, (GpBrush *)mtb);
                        GdipDeleteBrush((GpBrush *)mtb);
                    }
                }
            }
            if (msf) GdipDeleteStringFormat(msf);
            if (mfont) GdipDeleteFont(mfont);
            if (mff) GdipDeleteFontFamily(mff);
        } else {
            /* 8 color swatches */
            for (int i = 0; i < 8; i++) {
                RECT sr = g_snip.swatches[i].rect;
                BOOL act = (g_snip.colorIdx == i);
                BOOL hov = (g_snip.hoverSwatch == i);
                if (act) {
                    FillRoundRect(gfx, 0, 0xFFFFFFFFu, 1.6f * scale,
                                  (REAL)sr.left - 1.5f * scale, (REAL)sr.top - 1.5f * scale,
                                  (REAL)(sr.right - sr.left) + 3.0f * scale,
                                  (REAL)(sr.bottom - sr.top) + 3.0f * scale, 3.5f * scale);
                }
                FillRoundRect(gfx, g_snip.swatches[i].color,
                              hov ? 0xCCFFFFFFu : 0x44FFFFFFu, 1.0f * scale,
                              (REAL)sr.left, (REAL)sr.top,
                              (REAL)(sr.right - sr.left), (REAL)(sr.bottom - sr.top),
                              2.5f * scale);
            }
        }
    }

    /* Tooltip near hovered toolbar button or drag grip */
    const wchar_t *tipText = NULL;
    RECT tipAnchorRect = {0};
    if (g_snip.hoverGrip && g_snip.hoverBtn == TB_NONE && g_snip.state != SNIP_DRAG_TOOLBAR) {
        tipText = L"拖拽移动工具栏 · 双击复位";
        tipAnchorRect = g_snip.toolbarGripRect;
    } else if (g_snip.hoverBtn != TB_NONE) {
        for (int i = 0; i < g_snip.buttonCount; i++) {
            if (g_snip.buttons[i].id == g_snip.hoverBtn && g_snip.buttons[i].tooltip) {
                tipText = g_snip.buttons[i].tooltip;
                tipAnchorRect = g_snip.buttons[i].rect;
                break;
            }
        }
    }

    if (tipText) {
        GpFontFamily *ff = NULL;
        GpFont *font = NULL;
        GpStringFormat *sf = NULL;
        if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
            GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
        }
        if (ff) GdipCreateFont(ff, 11.5f * scale, FontStyleRegular, UnitPixel, &font);
        GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
        if (font && sf) {
            RectF layout = {0, 0, 320.0f * scale, 40.0f * scale};
            RectF bound = {0};
            GdipMeasureString(gfx, tipText, -1, font, &layout, sf, &bound, NULL, NULL);
            float tw = bound.Width + 16.0f * scale;
            float th = 23.0f * scale;
            float tx = (tipAnchorRect.left + tipAnchorRect.right) * 0.5f - tw * 0.5f;
            float ty = (float)g_snip.toolbarRect.top - th - 7.0f * scale;
            if (ty < 4.0f) {
                float bottomRef = !IsRectEmpty(&g_snip.styleBarRect)
                                  ? (float)g_snip.styleBarRect.bottom
                                  : (float)g_snip.toolbarRect.bottom;
                ty = bottomRef + 7.0f * scale;
            }
            tx = (float)ClampI((int)tx, 4, g_snip.screen.width - (int)tw - 4);

            FillRoundRect(gfx, 0xF00B0D11u, 0x38FFFFFFu, 1.0f * scale, tx, ty, tw, th, 3.5f * scale);
            GpSolidFill *tb = NULL;
            GdipCreateSolidFill(0xFFF8FAFCu, &tb);
            if (tb) {
                GdipSetStringFormatAlign(sf, StringAlignmentCenter);
                GdipSetStringFormatLineAlign(sf, StringAlignmentCenter);
                RectF tr = {tx, ty, tw, th};
                GdipDrawString(gfx, tipText, -1, font, &tr, sf, (GpBrush *)tb);
                GdipDeleteBrush((GpBrush *)tb);
            }
        }
        if (sf) GdipDeleteStringFormat(sf);
        if (font) GdipDeleteFont(font);
        if (ff) GdipDeleteFontFamily(ff);
    }
}

static void DrawToastOverlay(GpGraphics *gfx) {
    if (!g_snip.toastVisible || !g_snip.toastText[0]) return;
    float scale = GetSnipDpiScale(g_snip.curPt);

    GpFontFamily *ff = NULL;
    GpFont *font = NULL;
    GpStringFormat *sf = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    if (ff) GdipCreateFont(ff, 12.5f * scale, FontStyleBold, UnitPixel, &font);
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
    if (font && sf) {
        RectF layout = {0, 0, 320.0f * scale, 40.0f * scale};
        RectF bound = {0};
        GdipMeasureString(gfx, g_snip.toastText, -1, font, &layout, sf, &bound, NULL, NULL);
        float tw = bound.Width + 22.0f * scale;
        float th = 28.0f * scale;
        float tx = (float)ClampI(g_snip.curPt.x + (int)(16 * scale), 8, g_snip.screen.width - (int)tw - 8);
        float ty = (float)ClampI(g_snip.curPt.y - (int)(36 * scale), 8, g_snip.screen.height - (int)th - 8);

        FillRoundRect(gfx, 0xEC0D1117u, 0xFF00A8FFu, 1.3f * scale, tx, ty, tw, th, 6.0f * scale);
        GpSolidFill *tb = NULL;
        GdipCreateSolidFill(0xFFFFFFFFu, &tb);
        if (tb) {
            GdipSetStringFormatAlign(sf, StringAlignmentCenter);
            GdipSetStringFormatLineAlign(sf, StringAlignmentCenter);
            RectF tr = {tx, ty, tw, th};
            GdipDrawString(gfx, g_snip.toastText, -1, font, &tr, sf, (GpBrush *)tb);
            GdipDeleteBrush((GpBrush *)tb);
        }
    }
    if (sf) GdipDeleteStringFormat(sf);
    if (font) GdipDeleteFont(font);
    if (ff) GdipDeleteFontFamily(ff);
}

static BOOL RectsIntersectF(float ax, float ay, float aw, float ah, RECT r) {
    if (IsRectEmpty(&r)) return FALSE;
    return (ax < (float)r.right && (ax + aw) > (float)r.left &&
            ay < (float)r.bottom && (ay + ah) > (float)r.top);
}

static void DrawBrushRadiusRing(GpGraphics *gfx) {
    if (g_snip.state != SNIP_SELECTED && g_snip.state != SNIP_DRAWING) return;
    BOOL isBrushTool = (g_snip.activeTool == TOOL_BRUSH ||
                        g_snip.activeTool == TOOL_HIGHLIGHTER ||
                        (g_snip.activeTool == TOOL_MOSAIC && g_snip.mosaicBrushMode));
    if (!isBrushTool) return;
    if (!PtInRect(&g_snip.selRect, g_snip.curPt)) return;
    if (g_snip.state == SNIP_SELECTED &&
        (PtInRect(&g_snip.toolbarRect, g_snip.curPt) ||
         PtInRect(&g_snip.styleBarRect, g_snip.curPt) ||
         HitTestResizeHandle(g_snip.curPt) != HR_NONE)) {
        return;
    }

    float scale = GetSnipDpiScale(g_snip.curPt);
    float sw = GetActiveStrokeWidth(scale);
    float radius = sw * 0.5f;
    if (g_snip.activeTool == TOOL_HIGHLIGHTER) {
        radius = sw * 1.7f;
    } else if (g_snip.activeTool == TOOL_MOSAIC) {
        radius = sw * 2.2f + 8.0f;
    }
    if (radius < 3.5f * scale) radius = 3.5f * scale;

    float cx = (float)g_snip.curPt.x;
    float cy = (float)g_snip.curPt.y;
    GpPen *darkPen = NULL, *lightPen = NULL;
    GdipCreatePen1(0x990F172Au, 2.6f * scale, UnitPixel, &darkPen);
    GdipCreatePen1(0xF5FFFFFFu, 1.2f * scale, UnitPixel, &lightPen);
    if (darkPen) {
        GdipDrawEllipse(gfx, darkPen, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);
        GdipDeletePen(darkPen);
    }
    if (lightPen) {
        GdipDrawEllipse(gfx, lightPen, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);
        GdipDeletePen(lightPen);
    }
}

static void DrawShortcutHintBar(GpGraphics *gfx, BOOL hasActive, const RECT *activeRect) {
    /* Hide while actively adjusting/drawing to keep the viewport distraction-free */
    if (g_snip.state == SNIP_DRAG_CREATE || g_snip.state == SNIP_DRAG_MOVE ||
        g_snip.state == SNIP_DRAG_RESIZE || g_snip.state == SNIP_DRAWING ||
        g_snip.state == SNIP_DRAG_TOOLBAR) {
        return;
    }

    float scale = GetSnipDpiScale(g_snip.curPt);
    POINT scrPt = {g_snip.screen.vx + g_snip.curPt.x, g_snip.screen.vy + g_snip.curPt.y};
    HMONITOR hMon = MonitorFromPoint(scrPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT monRect = {0, 0, g_snip.screen.width, g_snip.screen.height};
    if (GetMonitorInfoW(hMon, &mi)) {
        monRect.left   = ClampI(mi.rcMonitor.left   - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.top    = ClampI(mi.rcMonitor.top    - g_snip.screen.vy, 0, g_snip.screen.height);
        monRect.right  = ClampI(mi.rcMonitor.right  - g_snip.screen.vx, 0, g_snip.screen.width);
        monRect.bottom = ClampI(mi.rcMonitor.bottom - g_snip.screen.vy, 0, g_snip.screen.height);
    }

    KeycapHintItem items[5];
    int count = 0;
    if (g_snip.state == SNIP_IDLE || g_snip.state == SNIP_MAYBE_SELECT) {
        items[0] = (KeycapHintItem){L"拖拽", L"框选"};
        items[1] = (KeycapHintItem){L"点击", L"选窗口"};
        items[2] = (KeycapHintItem){L"Tab", L"探测"};
        items[3] = (KeycapHintItem){L"C", L"取色"};
        items[4] = (KeycapHintItem){L"Esc", L"退出"};
        count = 5;
    } else if (g_snip.activeTool != TOOL_NONE) {
        items[0] = (KeycapHintItem){L"Enter", L"完成"};
        items[1] = (KeycapHintItem){L"Shift", L"约束"};
        items[2] = (KeycapHintItem){L"Ctrl+Z", L"撤销"};
        items[3] = (KeycapHintItem){L"右键", L"退工具"};
        items[4] = (KeycapHintItem){L"Esc", L"退出"};
        count = 5;
    } else {
        items[0] = (KeycapHintItem){L"Enter/双击", L"完成"};
        items[1] = (KeycapHintItem){L"拖边框", L"调范围"};
        items[2] = (KeycapHintItem){L"Ctrl+Z", L"撤销"};
        items[3] = (KeycapHintItem){L"右键", L"重选"};
        items[4] = (KeycapHintItem){L"Esc", L"退出"};
        count = 5;
    }

    GpFontFamily *ff = NULL;
    GpFont *fontKey = NULL, *fontLabel = NULL;
    GpStringFormat *sfNear = NULL, *sfCenter = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    if (ff) {
        GdipCreateFont(ff, 10.0f * scale, FontStyleBold, UnitPixel, &fontKey);
        GdipCreateFont(ff, 10.5f * scale, FontStyleRegular, UnitPixel, &fontLabel);
    }
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sfNear);
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sfCenter);
    if (sfNear)   GdipSetStringFormatLineAlign(sfNear, StringAlignmentCenter);
    if (sfCenter) {
        GdipSetStringFormatAlign(sfCenter, StringAlignmentCenter);
        GdipSetStringFormatLineAlign(sfCenter, StringAlignmentCenter);
    }

    if (fontKey && fontLabel && sfNear && sfCenter) {
        float padX = 11.0f * scale;
        float capPadX = 5.5f * scale;
        float gapX = 11.0f * scale;
        float rowH = 19.0f * scale;
        float contentW = MeasureKeycapItemsWidth(gfx, fontKey, fontLabel, sfNear,
                                                 items, count, capPadX, gapX, scale);
        float barW = contentW + padX * 2.0f;
        float barH = 29.0f * scale;
        int monW = monRect.right - monRect.left;
        int monH = monRect.bottom - monRect.top;
        if (barW + 24.0f * scale <= (float)monW) {
            float margin = 16.0f * scale;
            RECT cursorAvoid = {
                g_snip.curPt.x - (int)(36.0f * scale),
                g_snip.curPt.y - (int)(36.0f * scale),
                g_snip.curPt.x + (int)(36.0f * scale),
                g_snip.curPt.y + (int)(36.0f * scale)
            };
            BOOL avoidActive = FALSE;
            if (hasActive && activeRect) {
                int aw = activeRect->right - activeRect->left;
                int ah = activeRect->bottom - activeRect->top;
                if (aw < (int)(monW * 0.72f) || ah < (int)(monH * 0.72f)) {
                    avoidActive = TRUE;
                }
            }

            float candX[4] = {
                (float)monRect.left + margin,
                (float)monRect.left + margin,
                (float)monRect.right - margin - barW,
                (float)monRect.right - margin - barW
            };
            float candY[4] = {
                (float)monRect.bottom - margin - barH,
                (float)monRect.top + margin,
                (float)monRect.bottom - margin - barH,
                (float)monRect.top + margin
            };

            int chosen = -1;
            for (int c = 0; c < 4; c++) {
                float cx = candX[c];
                float cy = candY[c];
                if (RectsIntersectF(cx, cy, barW, barH, cursorAvoid)) continue;
                if (RectsIntersectF(cx, cy, barW, barH, g_snip.toolbarRect)) continue;
                if (RectsIntersectF(cx, cy, barW, barH, g_snip.styleBarRect)) continue;
                if (avoidActive && activeRect && RectsIntersectF(cx, cy, barW, barH, *activeRect)) continue;
                chosen = c;
                break;
            }

            if (chosen >= 0) {
                float bx = candX[chosen];
                float by = candY[chosen];
                FillRoundRect(gfx, 0x220F172Au, 0, 0, bx - 1.0f, by + 1.5f * scale,
                              barW + 2.0f, barH + 2.0f, 8.5f * scale);
                FillRoundRect(gfx, 0xE60B0D11u, 0x28FFFFFFu, 1.0f * scale,
                              bx, by, barW, barH, 7.5f * scale);
                DrawKeycapItems(gfx, fontKey, fontLabel, sfCenter, sfNear, items, count,
                                bx + padX, by + (barH - rowH) * 0.5f, rowH,
                                capPadX, gapX,
                                0xFF1E222Au, 0x33FFFFFFu, 0xFFF8FAFCu, 0xFFCBD5E1u, scale);
            }
        }
    }

    if (sfCenter)  GdipDeleteStringFormat(sfCenter);
    if (sfNear)    GdipDeleteStringFormat(sfNear);
    if (fontLabel) GdipDeleteFont(fontLabel);
    if (fontKey)   GdipDeleteFont(fontKey);
    if (ff)        GdipDeleteFontFamily(ff);
}

static void DrawResizeAnchorCircle(GpGraphics *gfx, float cx, float cy, float r, BOOL accent, float scale) {
    GpSolidFill *fill = NULL;
    GpPen *pen = NULL;
    GdipCreateSolidFill(accent ? 0xFF2563EBu : 0xFFFFFFFFu, &fill);
    GdipCreatePen1(accent ? 0xFFFFFFFFu : 0xD8334155u, (accent ? 1.5f : 1.3f) * scale, UnitPixel, &pen);
    if (fill) {
        GdipFillEllipse(gfx, (GpBrush *)fill, cx - r, cy - r, r * 2.0f, r * 2.0f);
        GdipDeleteBrush((GpBrush *)fill);
    }
    if (pen) {
        GdipDrawEllipse(gfx, pen, cx - r, cy - r, r * 2.0f, r * 2.0f);
        GdipDeletePen(pen);
    }
}

static void DrawSelectionRimAndHandles(GpGraphics *gfx, RECT activeRect, int bufW, int bufH) {
    POINT p0 = {activeRect.left, activeRect.top};
    float scale = GetSnipDpiScale(p0);

    float bx0 = (float)activeRect.left;
    float by0 = (float)activeRect.top;
    float bx1 = (activeRect.right >= bufW) ? (float)(bufW - 1) : (float)activeRect.right;
    float by1 = (activeRect.bottom >= bufH) ? (float)(bufH - 1) : (float)activeRect.bottom;
    if (bx0 < 1.0f) bx0 = 1.0f;
    if (by0 < 1.0f) by0 = 1.0f;
    float boxW = bx1 - bx0;
    float boxH = by1 - by0;

    /* Dual-layer crisp selection rim (dark slate or cobalt outer halo + pure white specular core) */
    GpPen *haloPen = NULL, *rimPen = NULL;
    ARGB haloCol = (g_snip.state == SNIP_IDLE) ? 0x883B82F6u : 0x480F172Au;
    float haloW  = (g_snip.state == SNIP_IDLE) ? (3.2f * scale) : (3.0f * scale);
    ARGB rimCol  = 0xF8FFFFFFu;
    float rimW   = (g_snip.state == SNIP_IDLE) ? (1.6f * scale) : (1.35f * scale);
    GdipCreatePen1(haloCol, haloW, UnitPixel, &haloPen);
    GdipCreatePen1(rimCol, rimW, UnitPixel, &rimPen);
    if (haloPen) {
        GdipDrawRectangle(gfx, haloPen, bx0, by0, boxW, boxH);
        GdipDeletePen(haloPen);
    }
    if (rimPen) {
        GdipDrawRectangle(gfx, rimPen, bx0, by0, boxW, boxH);
        GdipDeletePen(rimPen);
    }

    if (g_snip.state == SNIP_SELECTED || g_snip.state == SNIP_DRAG_MOVE ||
        g_snip.state == SNIP_DRAG_RESIZE || g_snip.state == SNIP_DRAWING ||
        g_snip.state == SNIP_TEXT_EDITING) {
        HitHandle activeOrHover = HR_NONE;
        if (g_snip.state == SNIP_DRAG_RESIZE) {
            activeOrHover = g_snip.activeHandle;
        } else if (g_snip.state == SNIP_SELECTED &&
                   !g_snip.hoverGrip && g_snip.hoverBtn == TB_NONE &&
                   g_snip.hoverSize < 0 && g_snip.hoverSwatch < 0 && g_snip.hoverMosaicMode < 0 &&
                   !PtInRect(&g_snip.toolbarRect, g_snip.curPt) &&
                   !PtInRect(&g_snip.styleBarRect, g_snip.curPt)) {
            activeOrHover = HitTestResizeHandle(g_snip.curPt);
        }

        float dotR = 4.0f * scale;
        float hotR = 4.8f * scale;
        int margin = (int)hotR + 2;
        int hx0 = ClampI((int)bx0, margin, bufW - margin - 1);
        int hy0 = ClampI((int)by0, margin, bufH - margin - 1);
        int hx1 = ClampI((int)bx1, margin, bufW - margin - 1);
        int hy1 = ClampI((int)by1, margin, bufH - margin - 1);
        float midX = (hx0 + hx1) * 0.5f;
        float midY = (hy0 + hy1) * 0.5f;

        /* Top & Bottom Tools3000 rounded grip pills */
        if (boxW >= 54.0f * scale) {
            float pillW = 24.0f * scale;
            if (pillW > boxW * 0.28f) pillW = boxW * 0.28f;
            float pillH = 5.4f * scale;
            BOOL topAccent = (activeOrHover == HR_T);
            BOOL botAccent = (activeOrHover == HR_B);
            FillRoundRect(gfx, topAccent ? 0xFF2563EBu : 0xFAFFFFFFu,
                          topAccent ? 0xFFFFFFFFu : 0xC8334155u, 1.2f * scale,
                          midX - pillW * 0.5f, (float)hy0 - pillH * 0.5f,
                          pillW, pillH, pillH * 0.5f);
            FillRoundRect(gfx, botAccent ? 0xFF2563EBu : 0xFAFFFFFFu,
                          botAccent ? 0xFFFFFFFFu : 0xC8334155u, 1.2f * scale,
                          midX - pillW * 0.5f, (float)hy1 - pillH * 0.5f,
                          pillW, pillH, pillH * 0.5f);
        }

        /* Left & Right circular anchors */
        if (boxH >= 48.0f * scale) {
            DrawResizeAnchorCircle(gfx, (float)hx0, midY,
                                   (activeOrHover == HR_L) ? hotR : dotR, activeOrHover == HR_L, scale);
            DrawResizeAnchorCircle(gfx, (float)hx1, midY,
                                   (activeOrHover == HR_R) ? hotR : dotR, activeOrHover == HR_R, scale);
        }

        /* 4 circular corner anchors */
        DrawResizeAnchorCircle(gfx, (float)hx0, (float)hy0,
                               (activeOrHover == HR_TL) ? hotR : dotR, activeOrHover == HR_TL, scale);
        DrawResizeAnchorCircle(gfx, (float)hx1, (float)hy0,
                               (activeOrHover == HR_TR) ? hotR : dotR, activeOrHover == HR_TR, scale);
        DrawResizeAnchorCircle(gfx, (float)hx1, (float)hy1,
                               (activeOrHover == HR_BR) ? hotR : dotR, activeOrHover == HR_BR, scale);
        DrawResizeAnchorCircle(gfx, (float)hx0, (float)hy1,
                               (activeOrHover == HR_BL) ? hotR : dotR, activeOrHover == HR_BL, scale);
    }

    /* Dual-contrast dashed preview box while dragging rect mosaic */
    if (g_snip.state == SNIP_DRAWING && g_snip.hasDraft &&
        g_snip.draftItem.tool == TOOL_MOSAIC && g_snip.draftItem.pointCount == 0) {
        float mx0 = (g_snip.draftItem.x0 < g_snip.draftItem.x1) ? g_snip.draftItem.x0 : g_snip.draftItem.x1;
        float my0 = (g_snip.draftItem.y0 < g_snip.draftItem.y1) ? g_snip.draftItem.y0 : g_snip.draftItem.y1;
        float mw  = fabsf(g_snip.draftItem.x1 - g_snip.draftItem.x0);
        float mh  = fabsf(g_snip.draftItem.y1 - g_snip.draftItem.y0);
        GpPen *dashDarkPen = NULL, *dashPen = NULL;
        if (GdipCreatePen1(0x880F172Au, 2.4f * scale, UnitPixel, &dashDarkPen) == Ok && dashDarkPen) {
            GdipDrawRectangle(gfx, dashDarkPen, mx0, my0, mw, mh);
            GdipDeletePen(dashDarkPen);
        }
        if (GdipCreatePen1(0xFFFFFFFFu, 1.3f * scale, UnitPixel, &dashPen) == Ok && dashPen) {
            GdipSetPenDashStyle(dashPen, DashStyleDash);
            GdipDrawRectangle(gfx, dashPen, mx0, my0, mw, mh);
            GdipDeletePen(dashPen);
        }
    }
}

/** @brief 合成暗化背景、高亮选区原图与矢量 HUD，最终单次 BitBlt 上屏。 */
static void RenderSnipFrame(HDC hdcWnd) {
    int w = g_snip.screen.width;
    int h = g_snip.screen.height;
    if (!g_snip.backDC || !g_snip.dimDC || !g_snip.screenDC) return;

    /* 1. Fast dimmed background blit */
    BitBlt(g_snip.backDC, 0, 0, w, h, g_snip.dimDC, 0, 0, SRCCOPY);

    RECT activeRect = {0, 0, 0, 0};
    BOOL hasActive = FALSE;
    if (g_snip.state == SNIP_IDLE || g_snip.state == SNIP_MAYBE_SELECT) {
        activeRect = g_snip.hoverRect;
        hasActive = (activeRect.right > activeRect.left && activeRect.bottom > activeRect.top);
    } else {
        activeRect = g_snip.selRect;
        hasActive = (activeRect.right > activeRect.left && activeRect.bottom > activeRect.top);
    }

    /* 2. Crisp bright pixels inside active region (with live annotations/mosaic if any) */
    if (hasActive) {
        int aw = activeRect.right - activeRect.left;
        int ah = activeRect.bottom - activeRect.top;
        BOOL useCache = (g_snip.state != SNIP_IDLE && g_snip.state != SNIP_MAYBE_SELECT &&
                         (g_snip.annots.count > 0 || g_snip.hasDraft));
        if (useCache) {
            EnsureSelectionCache(activeRect);
            if (g_snip.selCacheDC && g_snip.selCacheW == aw && g_snip.selCacheH == ah) {
                BitBlt(g_snip.backDC, activeRect.left, activeRect.top, aw, ah,
                       g_snip.selCacheDC, 0, 0, SRCCOPY);
            } else {
                BitBlt(g_snip.backDC, activeRect.left, activeRect.top, aw, ah,
                       g_snip.screenDC, activeRect.left, activeRect.top, SRCCOPY);
            }
        } else {
            BitBlt(g_snip.backDC, activeRect.left, activeRect.top, aw, ah,
                   g_snip.screenDC, activeRect.left, activeRect.top, SRCCOPY);
        }
    }

    /* 3. GDI+ crisp overlays (selection rim, pills, size HUD, toolbar, shortcuts, magnifier, toast) */
    GpBitmap *wrapBack = NULL;
    GpGraphics *gfx = NULL;
    if (GdipCreateBitmapFromScan0(w, h, w * 4, PixelFormat32bppARGB,
                                  (BYTE *)g_snip.backPixels, &wrapBack) == Ok && wrapBack) {
        if (GdipGetImageGraphicsContext((GpImage *)wrapBack, &gfx) == Ok && gfx) {
            GdipSetSmoothingMode(gfx, SmoothingModeAntiAlias);
            GdipSetTextRenderingHint(gfx, TextRenderingHintAntiAliasGridFit);

            if (hasActive) {
                DrawSelectionRimAndHandles(gfx, activeRect, w, h);
                DrawSizeBadge(gfx, activeRect);
            }

            /* Update toolbar layout first so hint bar & cursor hit-testing see exact bounds */
            LayoutToolbar();
            DrawShortcutHintBar(gfx, hasActive, hasActive ? &activeRect : NULL);
            DrawToolbarUI(gfx);
            DrawBrushRadiusRing(gfx);

            /* Magnifier during hover / drag create / resize / Alt key */
            BOOL showMag = (g_snip.state == SNIP_IDLE ||
                            g_snip.state == SNIP_MAYBE_SELECT ||
                            g_snip.state == SNIP_DRAG_CREATE ||
                            g_snip.state == SNIP_DRAG_RESIZE ||
                            (GetKeyState(VK_MENU) < 0));
            if (showMag) {
                DrawMagnifier(gfx, g_snip.curPt, hasActive ? &activeRect : NULL);
            }

            DrawToastOverlay(gfx);

            GdipFlush(gfx, FlushIntentionSync);
            GdipDeleteGraphics(gfx);
        }
        GdipDisposeImage((GpImage *)wrapBack);
    }

    /* 4. Present backbuffer in one single atomic BitBlt */
    BitBlt(hdcWnd, 0, 0, w, h, g_snip.backDC, 0, 0, SRCCOPY);
}

static void HandleToolbarClick(ToolbarBtnId id) {
    switch (id) {
        case TB_RECT:
        case TB_ELLIPSE:
        case TB_ARROW:
        case TB_BRUSH:
        case TB_HIGHLIGHTER:
        case TB_MOSAIC:
        case TB_TEXT:
        case TB_STEP: {
            CommitOrCancelTextEdit(TRUE);
            AnnotTool t = ToolbarBtnToAnnotTool(id);
            g_snip.activeTool = (g_snip.activeTool == t) ? TOOL_NONE : t;
            break;
        }
        case TB_UNDO:
            CommitOrCancelTextEdit(FALSE);
            if (Annot_Undo(&g_snip.annots)) g_snip.selCacheDirty = TRUE;
            break;
        case TB_REDO:
            CommitOrCancelTextEdit(FALSE);
            if (Annot_Redo(&g_snip.annots)) g_snip.selCacheDirty = TRUE;
            break;
        case TB_OCR:
            ActionOcrAndExit();
            return;
        case TB_PIN:
            ActionPinAndExit();
            return;
        case TB_SAVE:
            ActionSaveAndExit();
            return;
        case TB_CANCEL:
            Snip_Cancel();
            return;
        case TB_DONE:
            ActionCopyAndExit();
            return;
        default:
            break;
    }
    InvalidateRect(g_snip.hwnd, NULL, FALSE);
}

static void UpdateHoverState(POINT pt) {
    g_snip.hoverGrip = (!IsRectEmpty(&g_snip.toolbarGripRect) && PtInRect(&g_snip.toolbarGripRect, pt));
    g_snip.hoverBtn = g_snip.hoverGrip ? TB_NONE : HitTestToolbar(pt);
    g_snip.hoverSize = -1;
    g_snip.hoverSwatch = -1;
    g_snip.hoverMosaicMode = -1;
    HitTestStyleBar(pt, &g_snip.hoverSize, &g_snip.hoverSwatch, &g_snip.hoverMosaicMode);

    if (g_snip.state == SNIP_IDLE) {
        if (App_GetConfig()->autoDetectWindows) {
            POINT screenPt = {g_snip.screen.vx + pt.x, g_snip.screen.vy + pt.y};
            RECT vBounds = {g_snip.screen.vx, g_snip.screen.vy,
                            g_snip.screen.vx + g_snip.screen.width,
                            g_snip.screen.vy + g_snip.screen.height};
            RECT detected = {0};
            if (Capture_HitTest(&g_snip.windows, screenPt, g_snip.detectDepth, &vBounds, &detected)) {
                OffsetRect(&detected, -g_snip.screen.vx, -g_snip.screen.vy);
                g_snip.hoverRect = detected;
            }
        } else {
            SetRectEmpty(&g_snip.hoverRect);
        }
    }
}

static void ApplyShiftConstraint(AnnotTool tool, float x0, float y0, float *x1, float *y1) {
    if (!(GetKeyState(VK_SHIFT) & 0x8000)) return;
    float dx = *x1 - x0;
    float dy = *y1 - y0;
    if (tool == TOOL_RECT || tool == TOOL_ELLIPSE || tool == TOOL_MOSAIC) {
        float side = (fabsf(dx) > fabsf(dy)) ? fabsf(dx) : fabsf(dy);
        *x1 = x0 + ((dx >= 0.0f) ? side : -side);
        *y1 = y0 + ((dy >= 0.0f) ? side : -side);
    } else if (tool == TOOL_ARROW) {
        float angle = atan2f(dy, dx);
        float len = hypotf(dx, dy);
        float snapped = roundf(angle / (3.14159265f / 4.0f)) * (3.14159265f / 4.0f);
        *x1 = x0 + cosf(snapped) * len;
        *y1 = y0 + sinf(snapped) * len;
    }
}

static void SelectHoverOrMonitorFallback(POINT pt) {
    if (g_snip.hoverRect.right > g_snip.hoverRect.left &&
        g_snip.hoverRect.bottom > g_snip.hoverRect.top) {
        g_snip.selRect = g_snip.hoverRect;
        g_snip.state = SNIP_SELECTED;
        g_snip.selCacheDirty = TRUE;
        return;
    }

    /* Fallback to active monitor rect so single-click always enters adjustable selection mode */
    POINT screenPt = {g_snip.screen.vx + pt.x, g_snip.screen.vy + pt.y};
    HMONITOR hMon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hMon, &mi)) {
        g_snip.selRect.left   = ClampI(mi.rcMonitor.left   - g_snip.screen.vx, 0, g_snip.screen.width);
        g_snip.selRect.top    = ClampI(mi.rcMonitor.top    - g_snip.screen.vy, 0, g_snip.screen.height);
        g_snip.selRect.right  = ClampI(mi.rcMonitor.right  - g_snip.screen.vx, 0, g_snip.screen.width);
        g_snip.selRect.bottom = ClampI(mi.rcMonitor.bottom - g_snip.screen.vy, 0, g_snip.screen.height);
    }
    if (g_snip.selRect.right <= g_snip.selRect.left || g_snip.selRect.bottom <= g_snip.selRect.top) {
        SetRect(&g_snip.selRect, 0, 0, g_snip.screen.width, g_snip.screen.height);
    }
    if (g_snip.selRect.right > g_snip.selRect.left && g_snip.selRect.bottom > g_snip.selRect.top) {
        g_snip.state = SNIP_SELECTED;
        g_snip.selCacheDirty = TRUE;
    } else {
        g_snip.state = SNIP_IDLE;
    }
}

/** @brief 截屏窗口过程：驱动框选、四边缩放、工具栏拖拽与矢量标注绘制。 */
static LRESULT CALLBACK SnipWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RenderSnipFrame(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                POINT scrPt;
                GetCursorPos(&scrPt);
                POINT pt = {
                    ClampI(scrPt.x - g_snip.screen.vx, 0, g_snip.screen.width - 1),
                    ClampI(scrPt.y - g_snip.screen.vy, 0, g_snip.screen.height - 1)
                };
                if (g_snip.state == SNIP_DRAG_TOOLBAR || g_snip.hoverGrip ||
                    (!IsRectEmpty(&g_snip.toolbarGripRect) && PtInRect(&g_snip.toolbarGripRect, pt))) {
                    SetCursor(LoadCursorW(NULL, IDC_SIZEALL));
                    return TRUE;
                }
                if (g_snip.hoverBtn != TB_NONE || g_snip.hoverSize >= 0 || g_snip.hoverSwatch >= 0 ||
                    g_snip.hoverMosaicMode >= 0 ||
                    PtInRect(&g_snip.toolbarRect, pt) || PtInRect(&g_snip.styleBarRect, pt)) {
                    SetCursor(LoadCursorW(NULL, IDC_ARROW));
                    return TRUE;
                }
                HitHandle hr = HitTestResizeHandle(pt);
                if (hr == HR_TL || hr == HR_BR) { SetCursor(LoadCursorW(NULL, IDC_SIZENWSE)); return TRUE; }
                if (hr == HR_TR || hr == HR_BL) { SetCursor(LoadCursorW(NULL, IDC_SIZENESW)); return TRUE; }
                if (hr == HR_T  || hr == HR_B)  { SetCursor(LoadCursorW(NULL, IDC_SIZENS));   return TRUE; }
                if (hr == HR_L  || hr == HR_R)  { SetCursor(LoadCursorW(NULL, IDC_SIZEWE));   return TRUE; }

                if (g_snip.state == SNIP_SELECTED && PtInRect(&g_snip.selRect, pt)) {
                    if (g_snip.activeTool == TOOL_NONE) {
                        SetCursor(LoadCursorW(NULL, IDC_SIZEALL));
                    } else if (g_snip.activeTool == TOOL_TEXT) {
                        SetCursor(LoadCursorW(NULL, IDC_IBEAM));
                    } else {
                        SetCursor(LoadCursorW(NULL, IDC_CROSS));
                    }
                    return TRUE;
                }
                SetCursor(LoadCursorW(NULL, IDC_CROSS));
                return TRUE;
            }
            break;
        }

        case WM_MOUSEMOVE: {
            POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
            pt.x = ClampI(pt.x, 0, g_snip.screen.width - 1);
            pt.y = ClampI(pt.y, 0, g_snip.screen.height - 1);
            g_snip.curPt = pt;

            if (g_snip.state == SNIP_MAYBE_SELECT) {
                float scale = GetSnipDpiScale(pt);
                int thresh = (int)(6.0f * scale);
                if (thresh < 5) thresh = 5;
                int dx = pt.x - g_snip.dragStartPt.x;
                int dy = pt.y - g_snip.dragStartPt.y;
                if (dx * dx + dy * dy >= thresh * thresh) {
                    g_snip.state = SNIP_DRAG_CREATE;
                    g_snip.selRect = NormalizeRect(g_snip.dragStartPt.x, g_snip.dragStartPt.y,
                                                   pt.x, pt.y, g_snip.screen.width, g_snip.screen.height);
                }
            } else if (g_snip.state == SNIP_DRAG_CREATE) {
                g_snip.selRect = NormalizeRect(g_snip.dragStartPt.x, g_snip.dragStartPt.y,
                                               pt.x, pt.y, g_snip.screen.width, g_snip.screen.height);
                g_snip.selCacheDirty = TRUE;
            } else if (g_snip.state == SNIP_DRAG_MOVE) {
                int dx = pt.x - g_snip.dragStartPt.x;
                int dy = pt.y - g_snip.dragStartPt.y;
                int sw = g_snip.dragOrigRect.right - g_snip.dragOrigRect.left;
                int sh = g_snip.dragOrigRect.bottom - g_snip.dragOrigRect.top;
                int nx = ClampI(g_snip.dragOrigRect.left + dx, 0, g_snip.screen.width - sw);
                int ny = ClampI(g_snip.dragOrigRect.top + dy, 0, g_snip.screen.height - sh);
                SetRect(&g_snip.selRect, nx, ny, nx + sw, ny + sh);
                g_snip.selCacheDirty = TRUE;
            } else if (g_snip.state == SNIP_DRAG_RESIZE) {
                RECT r = g_snip.dragOrigRect;
                int dx = pt.x - g_snip.dragStartPt.x;
                int dy = pt.y - g_snip.dragStartPt.y;
                if (g_snip.activeHandle == HR_TL || g_snip.activeHandle == HR_L || g_snip.activeHandle == HR_BL) {
                    r.left = ClampI(r.left + dx, 0, g_snip.screen.width);
                }
                if (g_snip.activeHandle == HR_TR || g_snip.activeHandle == HR_R || g_snip.activeHandle == HR_BR) {
                    r.right = ClampI(r.right + dx, 0, g_snip.screen.width);
                }
                if (g_snip.activeHandle == HR_TL || g_snip.activeHandle == HR_T || g_snip.activeHandle == HR_TR) {
                    r.top = ClampI(r.top + dy, 0, g_snip.screen.height);
                }
                if (g_snip.activeHandle == HR_BL || g_snip.activeHandle == HR_B || g_snip.activeHandle == HR_BR) {
                    r.bottom = ClampI(r.bottom + dy, 0, g_snip.screen.height);
                }
                g_snip.selRect = NormalizeRect(r.left, r.top, r.right, r.bottom,
                                               g_snip.screen.width, g_snip.screen.height);
                if (g_snip.selRect.right - g_snip.selRect.left < 4) {
                    if (g_snip.selRect.right + 4 <= g_snip.screen.width) g_snip.selRect.right = g_snip.selRect.left + 4;
                    else g_snip.selRect.left = ClampI(g_snip.selRect.right - 4, 0, g_snip.screen.width);
                }
                if (g_snip.selRect.bottom - g_snip.selRect.top < 4) {
                    if (g_snip.selRect.bottom + 4 <= g_snip.screen.height) g_snip.selRect.bottom = g_snip.selRect.top + 4;
                    else g_snip.selRect.top = ClampI(g_snip.selRect.bottom - 4, 0, g_snip.screen.height);
                }
                g_snip.selCacheDirty = TRUE;
            } else if (g_snip.state == SNIP_DRAG_TOOLBAR) {
                int tbW = g_snip.toolbarRect.right - g_snip.toolbarRect.left;
                int tbH = g_snip.toolbarRect.bottom - g_snip.toolbarRect.top;
                g_snip.toolbarDragged = TRUE;
                g_snip.toolbarCustomPos.x = ClampI(pt.x - g_snip.toolbarDragOffset.x, 4, g_snip.screen.width - tbW - 4);
                g_snip.toolbarCustomPos.y = ClampI(pt.y - g_snip.toolbarDragOffset.y, 4, g_snip.screen.height - tbH - 4);
            } else if (g_snip.state == SNIP_DRAWING && g_snip.hasDraft) {
                int cx = ClampI(pt.x, g_snip.selRect.left, g_snip.selRect.right);
                int cy = ClampI(pt.y, g_snip.selRect.top, g_snip.selRect.bottom);
                if (g_snip.draftItem.tool == TOOL_BRUSH || g_snip.draftItem.tool == TOOL_HIGHLIGHTER ||
                    (g_snip.draftItem.tool == TOOL_MOSAIC && g_snip.draftItem.pointCount > 0)) {
                    Annot_AppendPoint(&g_snip.draftItem, (float)cx, (float)cy);
                } else {
                    float fx = (float)cx;
                    float fy = (float)cy;
                    ApplyShiftConstraint(g_snip.draftItem.tool, g_snip.draftItem.x0, g_snip.draftItem.y0, &fx, &fy);
                    g_snip.draftItem.x1 = (float)ClampI((int)fx, g_snip.selRect.left, g_snip.selRect.right);
                    g_snip.draftItem.y1 = (float)ClampI((int)fy, g_snip.selRect.top, g_snip.selRect.bottom);
                }
                g_snip.selCacheDirty = TRUE;
            } else {
                UpdateHoverState(pt);
            }

            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
            pt.x = ClampI(pt.x, 0, g_snip.screen.width - 1);
            pt.y = ClampI(pt.y, 0, g_snip.screen.height - 1);
            g_snip.curPt = pt;

            if (g_snip.state == SNIP_TEXT_EDITING) {
                CommitOrCancelTextEdit(TRUE);
            }

            if (g_snip.state == SNIP_IDLE) {
                g_snip.dragStartPt = pt;
                g_snip.state = SNIP_MAYBE_SELECT;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            /* Toolbar 6-dot drag grip */
            if (!IsRectEmpty(&g_snip.toolbarGripRect) && PtInRect(&g_snip.toolbarGripRect, pt)) {
                g_snip.state = SNIP_DRAG_TOOLBAR;
                g_snip.hoverGrip = TRUE;
                g_snip.toolbarDragOffset.x = pt.x - g_snip.toolbarRect.left;
                g_snip.toolbarDragOffset.y = pt.y - g_snip.toolbarRect.top;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            /* Check toolbar & style sub-bar first */
            ToolbarBtnId btn = HitTestToolbar(pt);
            if (btn != TB_NONE) {
                HandleToolbarClick(btn);
                return 0;
            }
            int sIdx = -1, cIdx = -1, mIdx = -1;
            if (HitTestStyleBar(pt, &sIdx, &cIdx, &mIdx)) {
                if (sIdx >= 0) g_snip.sizeIdx = sIdx;
                if (cIdx >= 0) g_snip.colorIdx = cIdx;
                if (mIdx >= 0) g_snip.mosaicBrushMode = (mIdx == 0);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (PtInRect(&g_snip.toolbarRect, pt)) return 0;

            /* Resize handles */
            HitHandle hr = HitTestResizeHandle(pt);
            if (hr != HR_NONE) {
                g_snip.activeHandle = hr;
                g_snip.dragStartPt = pt;
                g_snip.dragOrigRect = g_snip.selRect;
                g_snip.state = SNIP_DRAG_RESIZE;
                SetCapture(hwnd);
                return 0;
            }

            if (PtInRect(&g_snip.selRect, pt)) {
                if (g_snip.activeTool == TOOL_NONE) {
                    int curW = g_snip.selRect.right - g_snip.selRect.left;
                    int curH = g_snip.selRect.bottom - g_snip.selRect.top;
                    if (g_snip.annots.count == 0 &&
                        curW >= g_snip.screen.width - 8 && curH >= g_snip.screen.height - 8) {
                        g_snip.hoverRect = g_snip.selRect;
                        g_snip.dragStartPt = pt;
                        g_snip.state = SNIP_MAYBE_SELECT;
                        SetCapture(hwnd);
                        InvalidateRect(hwnd, NULL, FALSE);
                        return 0;
                    }
                    g_snip.dragStartPt = pt;
                    g_snip.dragOrigRect = g_snip.selRect;
                    g_snip.state = SNIP_DRAG_MOVE;
                    SetCapture(hwnd);
                    return 0;
                }
                if (g_snip.activeTool == TOOL_TEXT) {
                    BeginTextEditAt(pt);
                    return 0;
                }
                if (g_snip.activeTool == TOOL_STEP) {
                    float scale = GetSnipDpiScale(pt);
                    AnnotationItem stepItem;
                    ZeroMemory(&stepItem, sizeof(stepItem));
                    stepItem.tool = TOOL_STEP;
                    stepItem.color = kPaletteColors[g_snip.colorIdx];
                    stepItem.fontSize = GetActiveStepRadius(scale);
                    stepItem.x0 = (float)pt.x;
                    stepItem.y0 = (float)pt.y;
                    stepItem.stepNumber = g_snip.annots.nextStepNumber;
                    Annot_PushItem(&g_snip.annots, &stepItem);
                    g_snip.selCacheDirty = TRUE;
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }

                /* Begin drawing geometric / freehand / mosaic annotation */
                float scale = GetSnipDpiScale(pt);
                Annot_FreeItem(&g_snip.draftItem);
                ZeroMemory(&g_snip.draftItem, sizeof(g_snip.draftItem));
                g_snip.draftItem.tool = g_snip.activeTool;
                g_snip.draftItem.color = kPaletteColors[g_snip.colorIdx];
                g_snip.draftItem.strokeWidth = GetActiveStrokeWidth(scale);
                g_snip.draftItem.x0 = (float)pt.x;
                g_snip.draftItem.y0 = (float)pt.y;
                g_snip.draftItem.x1 = (float)pt.x;
                g_snip.draftItem.y1 = (float)pt.y;
                if (g_snip.activeTool == TOOL_BRUSH || g_snip.activeTool == TOOL_HIGHLIGHTER ||
                    (g_snip.activeTool == TOOL_MOSAIC && g_snip.mosaicBrushMode)) {
                    Annot_AppendPoint(&g_snip.draftItem, (float)pt.x, (float)pt.y);
                }
                g_snip.hasDraft = TRUE;
                g_snip.state = SNIP_DRAWING;
                g_snip.selCacheDirty = TRUE;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            /* Allow clicking/dragging outside selRect to immediately redraw a new range when unannotated */
            if (g_snip.state == SNIP_SELECTED && g_snip.activeTool == TOOL_NONE && g_snip.annots.count == 0) {
                g_snip.dragStartPt = pt;
                g_snip.state = SNIP_MAYBE_SELECT;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
            pt.x = ClampI(pt.x, 0, g_snip.screen.width - 1);
            pt.y = ClampI(pt.y, 0, g_snip.screen.height - 1);
            g_snip.curPt = pt;

            /* IMPORTANT: Commit state transitions BEFORE calling ReleaseCapture(),
               because ReleaseCapture() synchronously dispatches WM_CAPTURECHANGED! */
            if (g_snip.state == SNIP_MAYBE_SELECT) {
                SelectHoverOrMonitorFallback(pt);
            } else if (g_snip.state == SNIP_DRAG_CREATE) {
                if ((g_snip.selRect.right - g_snip.selRect.left) >= 6 &&
                    (g_snip.selRect.bottom - g_snip.selRect.top) >= 6) {
                    g_snip.state = SNIP_SELECTED;
                    g_snip.selCacheDirty = TRUE;
                } else {
                    /* Accidental micro-drag during a click: fall back to hovered window / monitor */
                    SelectHoverOrMonitorFallback(pt);
                }
            } else if (g_snip.state == SNIP_DRAG_MOVE || g_snip.state == SNIP_DRAG_RESIZE) {
                g_snip.state = SNIP_SELECTED;
                g_snip.activeHandle = HR_NONE;
            } else if (g_snip.state == SNIP_DRAG_TOOLBAR) {
                g_snip.state = SNIP_SELECTED;
            } else if (g_snip.state == SNIP_DRAWING) {
                if (g_snip.hasDraft) {
                    BOOL valid = TRUE;
                    if (g_snip.draftItem.pointCount == 0) {
                        float dx = fabsf(g_snip.draftItem.x1 - g_snip.draftItem.x0);
                        float dy = fabsf(g_snip.draftItem.y1 - g_snip.draftItem.y0);
                        if (dx < 3.0f && dy < 3.0f) valid = FALSE;
                    }
                    if (valid) {
                        Annot_PushItem(&g_snip.annots, &g_snip.draftItem);
                    }
                    Annot_FreeItem(&g_snip.draftItem);
                    g_snip.hasDraft = FALSE;
                }
                g_snip.state = SNIP_SELECTED;
                g_snip.selCacheDirty = TRUE;
            }

            if (GetCapture() == hwnd) ReleaseCapture();

            LayoutToolbar();
            UpdateHoverState(pt);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            POINT pt = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
            if (!IsRectEmpty(&g_snip.toolbarGripRect) && PtInRect(&g_snip.toolbarGripRect, pt)) {
                g_snip.toolbarDragged = FALSE;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_snip.state == SNIP_SELECTED && g_snip.activeTool == TOOL_NONE &&
                HitTestResizeHandle(pt) == HR_NONE &&
                PtInRect(&g_snip.selRect, pt) &&
                !PtInRect(&g_snip.toolbarRect, pt) &&
                !PtInRect(&g_snip.styleBarRect, pt)) {
                ActionCopyAndExit();
                return 0;
            }
            break;
        }

        case WM_RBUTTONUP: {
            if (g_snip.state == SNIP_TEXT_EDITING) {
                g_snip.cancellingText = TRUE;
                CommitOrCancelTextEdit(FALSE);
                g_snip.cancellingText = FALSE;
                return 0;
            }
            if (g_snip.state == SNIP_SELECTED) {
                if (g_snip.activeTool != TOOL_NONE) {
                    g_snip.activeTool = TOOL_NONE;
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (g_snip.annots.count == 0) {
                    SetRectEmpty(&g_snip.selRect);
                    SetRectEmpty(&g_snip.toolbarGripRect);
                    g_snip.toolbarDragged = FALSE;
                    g_snip.hoverGrip = FALSE;
                    g_snip.state = SNIP_IDLE;
                    UpdateHoverState(g_snip.curPt);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            Snip_Cancel();
            return 0;
        }

        case WM_SYSKEYDOWN:
        case WM_KEYDOWN: {
            BOOL ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            BOOL alt   = (GetKeyState(VK_MENU) & 0x8000) != 0;

            if (wParam == VK_ESCAPE) {
                if (g_snip.state == SNIP_TEXT_EDITING) {
                    g_snip.cancellingText = TRUE;
                    CommitOrCancelTextEdit(FALSE);
                    g_snip.cancellingText = FALSE;
                } else {
                    Snip_Cancel();
                }
                return 0;
            }

            if (wParam == VK_TAB && g_snip.state == SNIP_IDLE) {
                g_snip.detectDepth = (g_snip.detectDepth + 1) % 3;
                UpdateHoverState(g_snip.curPt);
                const wchar_t *labels[3] = {L"探测模式: 控件级", L"探测模式: 窗口级", L"探测模式: 显示器"};
                ShowToast(labels[g_snip.detectDepth]);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            if (wParam == VK_SHIFT) {
                AppConfig *cfg = App_GetConfig();
                cfg->colorFormatRgb = !cfg->colorFormatRgb;
                App_SaveConfig();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            if (wParam == 'C' && !ctrl) {
                CopyCursorColor();
                return 0;
            }

            if (ctrl && wParam == 'A') {
                SetRect(&g_snip.selRect, 0, 0, g_snip.screen.width, g_snip.screen.height);
                g_snip.state = SNIP_SELECTED;
                g_snip.selCacheDirty = TRUE;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            if (g_snip.state == SNIP_SELECTED) {
                if (wParam == VK_RETURN || (ctrl && wParam == 'C')) {
                    ActionCopyAndExit();
                    return 0;
                }
                if ((ctrl && wParam == 'T') || wParam == VK_F3) {
                    ActionPinAndExit();
                    return 0;
                }
                if (wParam == 'O' && !ctrl) {
                    ActionOcrAndExit();
                    return 0;
                }
                if (ctrl && wParam == 'S') {
                    ActionSaveAndExit();
                    return 0;
                }
                if (ctrl && wParam == 'Z') {
                    if (Annot_Undo(&g_snip.annots)) {
                        g_snip.selCacheDirty = TRUE;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                    return 0;
                }
                if (ctrl && wParam == 'Y') {
                    if (Annot_Redo(&g_snip.annots)) {
                        g_snip.selCacheDirty = TRUE;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                    return 0;
                }

                /* Arrow keys / WASD fine-tune selection:
                   Arrow/WASD: move 1px (Ctrl: 10px), Shift+Arrow: adjust right/bottom edge, Alt+Arrow: adjust left/top edge */
                int step = ctrl ? 10 : 1;
                int dx = 0, dy = 0;
                if (wParam == VK_LEFT  || (g_snip.activeTool == TOOL_NONE && wParam == 'A' && !ctrl)) dx = -step;
                if (wParam == VK_RIGHT || (g_snip.activeTool == TOOL_NONE && wParam == 'D' && !ctrl)) dx = step;
                if (wParam == VK_UP    || (g_snip.activeTool == TOOL_NONE && wParam == 'W' && !ctrl)) dy = -step;
                if (wParam == VK_DOWN  || (g_snip.activeTool == TOOL_NONE && wParam == 'S' && !ctrl)) dy = step;
                if (dx != 0 || dy != 0) {
                    if (shift) {
                        g_snip.selRect.right = ClampI(g_snip.selRect.right + dx,
                                                      g_snip.selRect.left + 4, g_snip.screen.width);
                        g_snip.selRect.bottom = ClampI(g_snip.selRect.bottom + dy,
                                                       g_snip.selRect.top + 4, g_snip.screen.height);
                    } else if (alt) {
                        g_snip.selRect.left = ClampI(g_snip.selRect.left + dx,
                                                     0, g_snip.selRect.right - 4);
                        g_snip.selRect.top = ClampI(g_snip.selRect.top + dy,
                                                    0, g_snip.selRect.bottom - 4);
                    } else {
                        int sw = g_snip.selRect.right - g_snip.selRect.left;
                        int sh = g_snip.selRect.bottom - g_snip.selRect.top;
                        int nx = ClampI(g_snip.selRect.left + dx, 0, g_snip.screen.width - sw);
                        int ny = ClampI(g_snip.selRect.top + dy, 0, g_snip.screen.height - sh);
                        SetRect(&g_snip.selRect, nx, ny, nx + sw, ny + sh);
                    }
                    g_snip.selCacheDirty = TRUE;
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }

            if (wParam == VK_MENU) {
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;
        }

        case WM_SYSKEYUP:
        case WM_KEYUP:
            if (wParam == VK_MENU) {
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;

        case WM_COMMAND:
            if (HIWORD(wParam) == EN_KILLFOCUS && (HWND)lParam == g_snip.hTextEdit) {
                if (!g_snip.cancellingText) {
                    CommitOrCancelTextEdit(TRUE);
                }
                return 0;
            }
            break;

        case WM_CTLCOLOREDIT:
            if ((HWND)lParam == g_snip.hTextEdit) {
                HDC hdcEdit = (HDC)wParam;
                ARGB col = kPaletteColors[g_snip.colorIdx];
                SetTextColor(hdcEdit, RGB((col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF));
                SetBkColor(hdcEdit, RGB(26, 30, 38));
                return (LRESULT)g_snip.hEditBgBrush;
            }
            break;

        case WM_TIMER:
            if (wParam == TIMER_TOAST) {
                KillTimer(hwnd, TIMER_TOAST);
                g_snip.toastVisible = FALSE;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;

        case WM_CAPTURECHANGED:
            if (g_snip.state == SNIP_MAYBE_SELECT || g_snip.state == SNIP_DRAG_CREATE ||
                g_snip.state == SNIP_DRAG_MOVE || g_snip.state == SNIP_DRAG_RESIZE ||
                g_snip.state == SNIP_DRAG_TOOLBAR || g_snip.state == SNIP_DRAWING) {
                if (g_snip.state == SNIP_MAYBE_SELECT || g_snip.state == SNIP_DRAG_CREATE) {
                    g_snip.state = SNIP_IDLE;
                } else {
                    g_snip.state = SNIP_SELECTED;
                    g_snip.activeHandle = HR_NONE;
                }
                Annot_FreeItem(&g_snip.draftItem);
                g_snip.hasDraft = FALSE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            break;

        case WM_DESTROY:
            if (GetCapture() == hwnd) ReleaseCapture();
            CommitOrCancelTextEdit(FALSE);
            Annot_FreeItem(&g_snip.draftItem);
            Annot_FreeList(&g_snip.annots);
            Capture_FreeWindowTree(&g_snip.windows);
            if (g_snip.selCacheDC) DeleteDC(g_snip.selCacheDC);
            if (g_snip.selCacheBmp) DeleteObject(g_snip.selCacheBmp);
            if (g_snip.backDC) DeleteDC(g_snip.backDC);
            if (g_snip.backBmp) DeleteObject(g_snip.backBmp);
            if (g_snip.dimDC) DeleteDC(g_snip.dimDC);
            if (g_snip.dimBmp) DeleteObject(g_snip.dimBmp);
            if (g_snip.screenDC) DeleteDC(g_snip.screenDC);
            Capture_FreeScreen(&g_snip.screen);
            Ocr_TrimProcessMemory();
            g_snip.hwnd = NULL;
            g_snip.active = FALSE;
            ZeroMemory(&g_snip, sizeof(g_snip));
            g_snip.classRegistered = TRUE;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static BOOL EnsureSnipWindowClass(void) {
    if (g_snip.classRegistered) return TRUE;
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = SnipWndProc;
    wc.hInstance     = App_GetInstance();
    wc.hCursor       = LoadCursorW(NULL, IDC_CROSS);
    wc.lpszClassName = SNIP_WND_CLASS;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return FALSE;
    }
    g_snip.classRegistered = TRUE;
    return TRUE;
}

static BOOL Snip_InitOverlayBuffersAndWindow(void) {
    int w = g_snip.screen.width;
    int h = g_snip.screen.height;

    g_snip.dimBmp  = Img_CreateDIB32(w, h, &g_snip.dimPixels);
    g_snip.backBmp = Img_CreateDIB32(w, h, &g_snip.backPixels);
    if (!g_snip.dimBmp || !g_snip.backBmp) {
        if (g_snip.dimBmp) DeleteObject(g_snip.dimBmp);
        if (g_snip.backBmp) DeleteObject(g_snip.backBmp);
        Capture_FreeWindowTree(&g_snip.windows);
        Capture_FreeScreen(&g_snip.screen);
        return FALSE;
    }

    /* Precompute darkened overlay pixels (48% brightness, opaque alpha) */
    size_t count = (size_t)w * (size_t)h;
    const uint32_t *src = g_snip.screen.pixels;
    uint32_t *dim = g_snip.dimPixels;
    for (size_t i = 0; i < count; i++) {
        uint32_t p = src[i];
        uint32_t b = ((p & 0xFFu) * 122u) >> 8;
        uint32_t g = (((p >> 8) & 0xFFu) * 122u) >> 8;
        uint32_t r = (((p >> 16) & 0xFFu) * 122u) >> 8;
        dim[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
    }

    HDC hdcScreen = GetDC(NULL);
    g_snip.screenDC = CreateCompatibleDC(hdcScreen);
    g_snip.dimDC    = CreateCompatibleDC(hdcScreen);
    g_snip.backDC   = CreateCompatibleDC(hdcScreen);
    if (hdcScreen) ReleaseDC(NULL, hdcScreen);

    SelectObject(g_snip.screenDC, g_snip.screen.hBitmap);
    SelectObject(g_snip.dimDC, g_snip.dimBmp);
    SelectObject(g_snip.backDC, g_snip.backBmp);

    Annot_InitList(&g_snip.annots);
    g_snip.activeTool = TOOL_NONE;
    g_snip.colorIdx = 0; /* Red */
    g_snip.sizeIdx = 1;  /* Medium */
    g_snip.mosaicBrushMode = TRUE;
    g_snip.hoverBtn = TB_NONE;
    g_snip.hoverSize = -1;
    g_snip.hoverSwatch = -1;
    g_snip.hoverMosaicMode = -1;
    g_snip.hoverGrip = FALSE;
    g_snip.toolbarDragged = FALSE;
    SetRectEmpty(&g_snip.toolbarGripRect);

    POINT pt = {0, 0};
    GetCursorPos(&pt);
    g_snip.curPt.x = ClampI(pt.x - g_snip.screen.vx, 0, w - 1);
    g_snip.curPt.y = ClampI(pt.y - g_snip.screen.vy, 0, h - 1);
    UpdateHoverState(g_snip.curPt);

    g_snip.active = TRUE;
    g_snip.hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        SNIP_WND_CLASS,
        L"EZscreenshot Snip",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        g_snip.screen.vx, g_snip.screen.vy, w, h,
        NULL, NULL, App_GetInstance(), NULL);

    if (!g_snip.hwnd) {
        Snip_Cancel();
        return FALSE;
    }

    SetWindowPos(g_snip.hwnd, HWND_TOPMOST, g_snip.screen.vx, g_snip.screen.vy, w, h, SWP_SHOWWINDOW);
    SetForegroundWindow(g_snip.hwnd);
    SetFocus(g_snip.hwnd);
    return TRUE;
}

BOOL Snip_Start(void) {
    if (g_snip.active) {
        if (g_snip.hwnd) {
            SetForegroundWindow(g_snip.hwnd);
            SetFocus(g_snip.hwnd);
        }
        return TRUE;
    }

    BOOL clsReg = g_snip.classRegistered;
    ZeroMemory(&g_snip, sizeof(g_snip));
    g_snip.classRegistered = clsReg;

    if (!EnsureSnipWindowClass()) return FALSE;

    if (!Capture_VirtualScreen(&g_snip.screen)) {
        App_ShowTrayBalloon(L"EZscreenshot", L"无法捕获屏幕画面，请确认处于正常交互桌面环境。");
        return FALSE;
    }

    RECT vBounds = {
        g_snip.screen.vx, g_snip.screen.vy,
        g_snip.screen.vx + g_snip.screen.width,
        g_snip.screen.vy + g_snip.screen.height
    };
    Capture_EnumWindows(&g_snip.windows, &vBounds);

    return Snip_InitOverlayBuffersAndWindow();
}

#ifdef EZP_TEST
BOOL Snip_TestStartSynthetic(int w, int h) {
    if (g_snip.active) Snip_Cancel();
    BOOL clsReg = g_snip.classRegistered;
    ZeroMemory(&g_snip, sizeof(g_snip));
    g_snip.classRegistered = clsReg;
    if (!EnsureSnipWindowClass()) return FALSE;

    uint32_t *px = NULL;
    HBITMAP hBmp = Img_CreateDIB32(w, h, &px);
    if (!hBmp || !px) return FALSE;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            px[(size_t)y * (size_t)w + x] = 0xFF203040u | (((uint32_t)(x & 0xFF)) << 16);
        }
    }
    g_snip.screen.vx = 0;
    g_snip.screen.vy = 0;
    g_snip.screen.width = w;
    g_snip.screen.height = h;
    g_snip.screen.hBitmap = hBmp;
    g_snip.screen.pixels = px;

    g_snip.windows.topWindows = (DetectedRect *)calloc(1, sizeof(DetectedRect));
    if (g_snip.windows.topWindows) {
        SetRect(&g_snip.windows.topWindows[0].rect, 80, 60, w - 120, h - 100);
        g_snip.windows.topWindows[0].parentIndex = -1;
        g_snip.windows.topCount = 1;
        g_snip.windows.topCapacity = 1;
    }
    return Snip_InitOverlayBuffersAndWindow();
}

HWND Snip_TestGetHwnd(void) {
    return g_snip.hwnd;
}

BOOL Snip_TestGetSelection(RECT *outSel, BOOL *outIsSelected, RECT *outToolbar, int *outAnnotCount) {
    if (outSel) *outSel = g_snip.selRect;
    if (outIsSelected) *outIsSelected = (g_snip.state == SNIP_SELECTED);
    if (outToolbar) *outToolbar = g_snip.toolbarRect;
    if (outAnnotCount) *outAnnotCount = (int)g_snip.annots.count;
    return g_snip.active;
}

void Snip_TestClickToolbarBtn(int index) {
    if (index >= 0 && index < g_snip.buttonCount) {
        HandleToolbarClick(g_snip.buttons[index].id);
    }
}
#endif

BOOL Snip_IsActive(void) {
    return g_snip.active && g_snip.hwnd != NULL;
}

void Snip_Cancel(void) {
    if (g_snip.hwnd) {
        HWND hwnd = g_snip.hwnd;
        DestroyWindow(hwnd);
    }
}
