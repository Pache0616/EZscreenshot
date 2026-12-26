/**
 * @file capture.c
 * @brief 虚拟桌面 BitBlt 抓屏与经 DWM 过滤的窗口/子控件命中探测。
 */

#include "capture.h"

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

BOOL Capture_VirtualScreen(CapturedScreen *out) {
    if (!out) return FALSE;
    ZeroMemory(out, sizeof(*out));

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w  = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h  = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (w <= 0 || h <= 0) return FALSE;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = -h; /* Top-down DIB */
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC hdcScreen = GetDC(NULL);
    if (!hdcScreen) return FALSE;

    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HBITMAP hBmp = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hdcMem || !hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        if (hdcMem) DeleteDC(hdcMem);
        ReleaseDC(NULL, hdcScreen);
        return FALSE;
    }

    HGDIOBJ oldObj = SelectObject(hdcMem, hBmp);
    BOOL ok = BitBlt(hdcMem, 0, 0, w, h, hdcScreen, vx, vy, SRCCOPY | CAPTUREBLT);
    if (!ok) {
        ok = BitBlt(hdcMem, 0, 0, w, h, hdcScreen, vx, vy, SRCCOPY);
    }
    SelectObject(hdcMem, oldObj);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);

    if (!ok) {
        DeleteObject(hBmp);
        return FALSE;
    }

    /* GDI BitBlt leaves alpha bytes zeroed; force opaque 0xFF for GDI+ compatibility. */
    uint32_t *px = (uint32_t *)bits;
    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; i++) {
        px[i] |= 0xFF000000u;
    }

    out->vx      = vx;
    out->vy      = vy;
    out->width   = w;
    out->height  = h;
    out->hBitmap = hBmp;
    out->pixels  = px;
    return TRUE;
}

void Capture_FreeScreen(CapturedScreen *screen) {
    if (!screen) return;
    if (screen->hBitmap) {
        DeleteObject(screen->hBitmap);
    }
    ZeroMemory(screen, sizeof(*screen));
}

static BOOL PushDetectedRect(DetectedRect **arr, size_t *count, size_t *cap, RECT rc, int parentIdx) {
    if (*count >= *cap) {
        size_t newCap = (*cap == 0) ? 64 : (*cap * 2);
        DetectedRect *next = (DetectedRect *)realloc(*arr, newCap * sizeof(DetectedRect));
        if (!next) return FALSE;
        *arr = next;
        *cap = newCap;
    }
    (*arr)[*count].rect = rc;
    (*arr)[*count].parentIndex = parentIdx;
    (*count)++;
    return TRUE;
}

typedef struct EnumCtx {
    WindowTree *tree;
    RECT bounds;
    DWORD selfPid;
} EnumCtx;

typedef struct ChildEnumCtx {
    WindowTree *tree;
    RECT parentRect;
    int parentIndex;
} ChildEnumCtx;

static BOOL CALLBACK EnumChildProc(HWND hwnd, LPARAM lParam) {
    ChildEnumCtx *ctx = (ChildEnumCtx *)lParam;
    if (!IsWindowVisible(hwnd)) return TRUE;

    RECT rc;
    if (!GetWindowRect(hwnd, &rc)) return TRUE;

    RECT clipped;
    if (!IntersectRect(&clipped, &rc, &ctx->parentRect)) return TRUE;
    int w = clipped.right - clipped.left;
    int h = clipped.bottom - clipped.top;
    if (w < 8 || h < 8) return TRUE;

    /* Skip children identical in size to the parent window */
    if (EqualRect(&clipped, &ctx->parentRect)) return TRUE;

    PushDetectedRect(&ctx->tree->childRects, &ctx->tree->childCount, &ctx->tree->childCapacity,
                     clipped, ctx->parentIndex);
    return TRUE;
}

static BOOL IsWindowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

/** @brief 过滤不可见、Cloaked 隐藏、鼠标穿透及系统/显卡全屏覆盖层窗口。 */
static BOOL ShouldSkipTopWindow(HWND hwnd, DWORD selfPid) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == selfPid) {
        /* Skip our own hidden/message/snip windows; allow inspecting our own visible windows only if needed,
           but skipping self avoids detecting a stale window during startup. */
        wchar_t cls[64] = {0};
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"EZscreenshotMainWnd") == 0 || wcscmp(cls, L"EZscreenshotSnipWnd") == 0) {
            return TRUE;
        }
    }

    if (IsWindowCloaked(hwnd)) return TRUE;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_TRANSPARENT) return TRUE;
    if (exStyle & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, NULL, &alpha, &flags)) {
            if ((flags & LWA_ALPHA) && alpha == 0) return TRUE;
        }
    }

    wchar_t className[64] = {0};
    GetClassNameW(hwnd, className, 64);
    if (wcscmp(className, L"Progman") == 0 ||
        wcscmp(className, L"WorkerW") == 0 ||
        wcscmp(className, L"Shell_InputSwitchTopLevelWindow") == 0 ||
        wcscmp(className, L"CEF-OSC-WIDGET") == 0 ||
        wcscmp(className, L"NVIDIA GeForce Overlay") == 0 ||
        wcscmp(className, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
        wcscmp(className, L"XamlExplorerHostIslandWindow") == 0 ||
        wcscmp(className, L"Windows.UI.Core.CoreWindow") == 0) {
        return TRUE;
    }

    return FALSE;
}

/** @brief EnumWindows 回调：采集可见顶层窗口及其可见子控件矩形。 */
static BOOL CALLBACK EnumTopProc(HWND hwnd, LPARAM lParam) {
    EnumCtx *ctx = (EnumCtx *)lParam;
    if (ShouldSkipTopWindow(hwnd, ctx->selfPid)) return TRUE;

    RECT rc;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if (!GetWindowRect(hwnd, &rc)) return TRUE;
    }

    RECT clipped;
    if (!IntersectRect(&clipped, &rc, &ctx->bounds)) return TRUE;
    int cw = clipped.right - clipped.left;
    int ch = clipped.bottom - clipped.top;
    if (cw < 4 || ch < 4) return TRUE;

    /* Skip fullscreen HUD/OSD overlay surfaces (e.g. GPU/IME/widget UpdateLayeredWindow overlays) */
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & (WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) {
        POINT midPt = {(clipped.left + clipped.right) / 2, (clipped.top + clipped.bottom) / 2};
        HMONITOR hMon = MonitorFromPoint(midPt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            int monW = mi.rcMonitor.right - mi.rcMonitor.left;
            int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
            if (cw >= monW - 4 && ch >= monH - 4) {
                if ((exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) ||
                    ((exStyle & WS_EX_LAYERED) && GetWindowTextLengthW(hwnd) == 0)) {
                    return TRUE;
                }
            }
        }
    }

    int parentIdx = (int)ctx->tree->topCount;
    if (!PushDetectedRect(&ctx->tree->topWindows, &ctx->tree->topCount, &ctx->tree->topCapacity,
                          clipped, -1)) {
        return FALSE;
    }

    ChildEnumCtx cctx;
    cctx.tree = ctx->tree;
    cctx.parentRect = clipped;
    cctx.parentIndex = parentIdx;
    EnumChildWindows(hwnd, EnumChildProc, (LPARAM)&cctx);

    return TRUE;
}

void Capture_EnumWindows(WindowTree *tree, const RECT *virtualBounds) {
    if (!tree || !virtualBounds) return;
    ZeroMemory(tree, sizeof(*tree));

    EnumCtx ctx;
    ctx.tree = tree;
    ctx.bounds = *virtualBounds;
    ctx.selfPid = GetCurrentProcessId();
    EnumWindows(EnumTopProc, (LPARAM)&ctx);
}

void Capture_FreeWindowTree(WindowTree *tree) {
    if (!tree) return;
    free(tree->topWindows);
    free(tree->childRects);
    ZeroMemory(tree, sizeof(*tree));
}

BOOL Capture_HitTest(const WindowTree *tree, POINT pt, int depthLevel, const RECT *virtualBounds, RECT *outRect) {
    if (!outRect || !virtualBounds) return FALSE;

    if (depthLevel >= 2 || !tree) {
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            *outRect = mi.rcMonitor;
            return TRUE;
        }
        *outRect = *virtualBounds;
        return TRUE;
    }

    /* Find topmost top-level window containing pt */
    int hitTop = -1;
    for (size_t i = 0; i < tree->topCount; i++) {
        if (PtInRect(&tree->topWindows[i].rect, pt)) {
            hitTop = (int)i;
            break;
        }
    }

    if (hitTop < 0) {
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            *outRect = mi.rcMonitor;
            return TRUE;
        }
        *outRect = *virtualBounds;
        return TRUE;
    }

    if (depthLevel == 0) {
        /* Pick smallest visible child control inside that top-most window containing pt */
        RECT best = tree->topWindows[hitTop].rect;
        int64_t bestArea = (int64_t)(best.right - best.left) * (int64_t)(best.bottom - best.top);
        for (size_t i = 0; i < tree->childCount; i++) {
            if (tree->childRects[i].parentIndex != hitTop) continue;
            const RECT *cr = &tree->childRects[i].rect;
            if (PtInRect(cr, pt)) {
                int64_t area = (int64_t)(cr->right - cr->left) * (int64_t)(cr->bottom - cr->top);
                if (area > 0 && area < bestArea) {
                    bestArea = area;
                    best = *cr;
                }
            }
        }
        *outRect = best;
        return TRUE;
    }

    *outRect = tree->topWindows[hitTop].rect;
    return TRUE;
}
