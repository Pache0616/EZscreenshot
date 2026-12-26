/**
 * @file pin_ui.c
 * @brief 支持 Per-Pixel Alpha、滚轮缩放、旋转翻转与鼠标穿透的置顶悬浮贴图窗口。
 */

#include "pin_ui.h"
#include "image_io.h"
#include "ocr.h"
#include <math.h>
#include <string.h>

#define PIN_WND_CLASS L"EZscreenshotPinWnd"
#define PIN_PAD       2
#define TIMER_PIN_HUD 1

enum {
    IDM_PIN_COPY = 3001,
    IDM_PIN_SAVE,
    IDM_PIN_OCR,
    IDM_PIN_THUMBNAIL,
    IDM_PIN_ROTATE90,
    IDM_PIN_FLIP_H,
    IDM_PIN_FLIP_V,
    IDM_PIN_RESET,
    IDM_PIN_ALPHA_100,
    IDM_PIN_ALPHA_80,
    IDM_PIN_ALPHA_60,
    IDM_PIN_ALPHA_40,
    IDM_PIN_ALPHA_20,
    IDM_PIN_TOPMOST,
    IDM_PIN_CLICKTHROUGH,
    IDM_PIN_CLOSE,
    IDM_PIN_CLOSE_ALL
};

/** @brief 单个悬浮贴图窗口的运行时实例数据。 */
typedef struct PinWindowData {
    HWND hwnd;
    GpBitmap *origBmp;
    int origW;
    int origH;

    float scale;       /* 0.10 .. 5.00 */
    int rotation;      /* 0, 1, 2, 3 (x 90 deg CW) */
    BOOL flipH;
    BOOL flipV;
    int opacity;       /* 38 .. 255 */
    BOOL isThumbnail;
    BOOL isTopmost;
    BOOL isClickThrough;
    BOOL hovered;
    BOOL dragging;
    POINT dragStartScreen;
    POINT winStartPos;

    wchar_t hudText[64];
    BOOL hudVisible;

    struct PinWindowData *next;
} PinWindowData;

static PinWindowData *g_pins = NULL;
static BOOL g_pinClassReg = FALSE;
static BOOL g_allHidden = FALSE;

static int ClampPinInt(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float ClampPinFloat(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void RegisterPinNode(PinWindowData *node) {
    node->next = g_pins;
    g_pins = node;
}

static void UnregisterPinNode(PinWindowData *node) {
    PinWindowData **pp = &g_pins;
    while (*pp) {
        if (*pp == node) {
            *pp = node->next;
            return;
        }
        pp = &((*pp)->next);
    }
}

static void GetDisplayImageSize(const PinWindowData *p, float dpiScale, int *outW, int *outH) {
    if (p->isThumbnail) {
        int s = (int)(62.0f * dpiScale);
        if (s < 48) s = 48;
        *outW = s;
        *outH = s;
        return;
    }
    int baseW = (p->rotation % 2 == 0) ? p->origW : p->origH;
    int baseH = (p->rotation % 2 == 0) ? p->origH : p->origW;
    int w = (int)roundf((float)baseW * p->scale);
    int h = (int)roundf((float)baseH * p->scale);
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    *outW = w;
    *outH = h;
}

static void AddRoundPath(GpPath *path, float x, float y, float w, float h, float r) {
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

/** @brief 通过 UpdateLayeredWindow 重绘贴图表面（图像/缩略图、边框与 HUD 提示）。 */
static void UpdatePinSurface(PinWindowData *p, BOOL moveToAnchor, POINT anchorPos) {
    if (!p || !p->hwnd || !p->origBmp) return;

    float dpiScale = App_GetDpiScaleForWindow(p->hwnd);
    int dispW = 0, dispH = 0;
    GetDisplayImageSize(p, dpiScale, &dispW, &dispH);

    int totalW = dispW + PIN_PAD * 2;
    int totalH = dispH + PIN_PAD * 2;

    uint32_t *bits = NULL;
    HBITMAP hDib = Img_CreateDIB32(totalW, totalH, &bits);
    if (!hDib || !bits) return;
    ZeroMemory(bits, (size_t)totalW * (size_t)totalH * 4);

    GpBitmap *layerBmp = NULL;
    GpGraphics *gfx = NULL;
    if (GdipCreateBitmapFromScan0(totalW, totalH, totalW * 4, PixelFormat32bppPARGB,
                                  (BYTE *)bits, &layerBmp) == Ok && layerBmp) {
        if (GdipGetImageGraphicsContext((GpImage *)layerBmp, &gfx) == Ok && gfx) {
            GdipSetSmoothingMode(gfx, SmoothingModeAntiAlias);
            GdipSetTextRenderingHint(gfx, TextRenderingHintAntiAliasGridFit);
            GdipSetPixelOffsetMode(gfx, PixelOffsetModeHalf);

            if (p->isThumbnail) {
                GdipSetInterpolationMode(gfx, InterpolationModeHighQualityBicubic);
                GpPath *clipPath = NULL;
                if (GdipCreatePath(FillModeAlternate, &clipPath) == Ok && clipPath) {
                    AddRoundPath(clipPath, (REAL)PIN_PAD, (REAL)PIN_PAD, (REAL)dispW, (REAL)dispH, 8.0f * dpiScale);
                    GdipSetClipPath(gfx, clipPath, CombineModeReplace);

                    GpSolidFill *bg = NULL;
                    GdipCreateSolidFill(0xFF1E222Au, &bg);
                    if (bg) {
                        GdipFillRectangle(gfx, (GpBrush *)bg, (REAL)PIN_PAD, (REAL)PIN_PAD, (REAL)dispW, (REAL)dispH);
                        GdipDeleteBrush((GpBrush *)bg);
                    }

                    /* Aspect-fill square center */
                    float srcAspect = (float)p->origW / (float)p->origH;
                    float drawW = (float)dispW;
                    float drawH = (float)dispH;
                    if (srcAspect > 1.0f) {
                        drawW = drawH * srcAspect;
                    } else {
                        drawH = drawW / srcAspect;
                    }
                    float dx = (float)PIN_PAD + ((float)dispW - drawW) * 0.5f;
                    float dy = (float)PIN_PAD + ((float)dispH - drawH) * 0.5f;
                    GdipDrawImageRectI(gfx, (GpImage *)p->origBmp,
                                       (INT)roundf(dx), (INT)roundf(dy),
                                       (INT)roundf(drawW), (INT)roundf(drawH));
                    GdipResetClip(gfx);

                    /* Thumbnail corner pin badge */
                    GpSolidFill *badge = NULL;
                    GdipCreateSolidFill(0xCC00A8FFu, &badge);
                    if (badge) {
                        float bs = 10.0f * dpiScale;
                        GdipFillEllipse(gfx, (GpBrush *)badge,
                                        (REAL)(PIN_PAD + dispW) - bs - 4.0f * dpiScale,
                                        (REAL)PIN_PAD + 4.0f * dpiScale, bs, bs);
                        GdipDeleteBrush((GpBrush *)badge);
                    }

                    GpPen *pen = NULL;
                    GdipCreatePen1(p->hovered ? 0xFF00A8FFu : 0xAA6A768Au, 1.5f, UnitPixel, &pen);
                    if (pen) {
                        GdipDrawPath(gfx, pen, clipPath);
                        GdipDeletePen(pen);
                    }
                    GdipDeletePath(clipPath);
                }
            } else {
                if (p->scale >= 2.5f) {
                    GdipSetInterpolationMode(gfx, InterpolationModeNearestNeighbor);
                } else {
                    GdipSetInterpolationMode(gfx, InterpolationModeHighQualityBicubic);
                }

                float cx = (float)PIN_PAD + (float)dispW * 0.5f;
                float cy = (float)PIN_PAD + (float)dispH * 0.5f;
                GdipTranslateWorldTransform(gfx, cx, cy, MatrixOrderPrepend);
                if (p->rotation != 0) {
                    GdipRotateWorldTransform(gfx, (REAL)(p->rotation * 90), MatrixOrderPrepend);
                }
                if (p->flipH || p->flipV) {
                    GdipScaleWorldTransform(gfx, p->flipH ? -1.0f : 1.0f,
                                            p->flipV ? -1.0f : 1.0f, MatrixOrderPrepend);
                }

                float unrotW = (p->rotation % 2 == 0) ? (float)dispW : (float)dispH;
                float unrotH = (p->rotation % 2 == 0) ? (float)dispH : (float)dispW;
                GdipDrawImageRect(gfx, (GpImage *)p->origBmp,
                                  -unrotW * 0.5f, -unrotH * 0.5f, unrotW, unrotH);
                GdipResetWorldTransform(gfx);

                /* Crisp outer frame outside image pixels */
                BOOL showBorder = p->hovered || App_GetConfig()->showPinBorder;
                if (showBorder) {
                    ARGB bcol = p->hovered ? 0xFF00A8FFu : (p->isClickThrough ? 0x99F59E0Bu : 0x776C788Cu);
                    GpPen *pen = NULL;
                    GdipCreatePen1(bcol, p->hovered ? 1.6f : 1.0f, UnitPixel, &pen);
                    if (pen) {
                        GdipDrawRectangle(gfx, pen, (REAL)(PIN_PAD - 1), (REAL)(PIN_PAD - 1),
                                          (REAL)(dispW + 1), (REAL)(dispH + 1));
                        GdipDeletePen(pen);
                    }
                }
            }

            /* HUD pill */
            if (p->hudVisible && p->hudText[0] && dispW >= 56 && dispH >= 32) {
                GpFontFamily *ff = NULL;
                GpFont *font = NULL;
                GpStringFormat *sf = NULL;
                if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
                    GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
                }
                if (ff) GdipCreateFont(ff, 11.5f * dpiScale, FontStyleBold, UnitPixel, &font);
                GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
                if (font && sf) {
                    RectF layout = {0, 0, (REAL)dispW - 8.0f, 36.0f * dpiScale};
                    RectF bound = {0};
                    GdipMeasureString(gfx, p->hudText, -1, font, &layout, sf, &bound, NULL, NULL);
                    float pw = bound.Width + 16.0f * dpiScale;
                    if (pw > (float)dispW - 6.0f) pw = (float)dispW - 6.0f;
                    float ph = 22.0f * dpiScale;
                    float px = (float)PIN_PAD + ((float)dispW - pw) * 0.5f;
                    float py = (float)PIN_PAD + (float)dispH - ph - 6.0f * dpiScale;
                    if (py < (float)PIN_PAD + 2.0f) py = (float)PIN_PAD + 2.0f;

                    GpPath *pill = NULL;
                    if (GdipCreatePath(FillModeAlternate, &pill) == Ok && pill) {
                        AddRoundPath(pill, px, py, pw, ph, 5.0f * dpiScale);
                        GpSolidFill *bg = NULL;
                        GdipCreateSolidFill(0xDD141820u, &bg);
                        if (bg) {
                            GdipFillPath(gfx, (GpBrush *)bg, pill);
                            GdipDeleteBrush((GpBrush *)bg);
                        }
                        GdipDeletePath(pill);
                    }

                    GpSolidFill *tb = NULL;
                    GdipCreateSolidFill(0xFFF3F6FCu, &tb);
                    if (tb) {
                        GdipSetStringFormatAlign(sf, StringAlignmentCenter);
                        GdipSetStringFormatLineAlign(sf, StringAlignmentCenter);
                        RectF tr = {px, py, pw, ph};
                        GdipDrawString(gfx, p->hudText, -1, font, &tr, sf, (GpBrush *)tb);
                        GdipDeleteBrush((GpBrush *)tb);
                    }
                }
                if (sf) GdipDeleteStringFormat(sf);
                if (font) GdipDeleteFont(font);
                if (ff) GdipDeleteFontFamily(ff);
            }

            GdipFlush(gfx, FlushIntentionSync);
            GdipDeleteGraphics(gfx);
        }
        GdipDisposeImage((GpImage *)layerBmp);
    }

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HGDIOBJ oldBmp = SelectObject(hdcMem, hDib);

    POINT srcPt = {0, 0};
    SIZE winSz = {totalW, totalH};
    POINT dstPos;
    if (moveToAnchor) {
        dstPos = anchorPos;
    } else {
        RECT wr;
        GetWindowRect(p->hwnd, &wr);
        dstPos.x = wr.left;
        dstPos.y = wr.top;
    }

    BLENDFUNCTION bf;
    bf.BlendOp             = AC_SRC_OVER;
    bf.BlendFlags          = 0;
    bf.SourceConstantAlpha = (BYTE)ClampPinInt(p->opacity, 38, 255);
    bf.AlphaFormat         = AC_SRC_ALPHA;

    UpdateLayeredWindow(p->hwnd, hdcScreen, &dstPos, &winSz, hdcMem, &srcPt, 0, &bf, ULW_ALPHA);

    SelectObject(hdcMem, oldBmp);
    DeleteDC(hdcMem);
    if (hdcScreen) ReleaseDC(NULL, hdcScreen);
    DeleteObject(hDib);
}

static void ShowPinHud(PinWindowData *p, const wchar_t *text) {
    if (!p || !text) return;
    wcsncpy(p->hudText, text, 63);
    p->hudText[63] = L'\0';
    p->hudVisible = TRUE;
    SetTimer(p->hwnd, TIMER_PIN_HUD, 1100, NULL);
    POINT unused = {0, 0};
    UpdatePinSurface(p, FALSE, unused);
}

static GpBitmap *CreateTransformedExportBitmap(const PinWindowData *p) {
    if (!p || !p->origBmp) return NULL;
    int w = (p->rotation % 2 == 0) ? p->origW : p->origH;
    int h = (p->rotation % 2 == 0) ? p->origH : p->origW;
    if (w <= 0 || h <= 0) return NULL;

    GpBitmap *out = NULL;
    if (GdipCreateBitmapFromScan0(w, h, 0, PixelFormat32bppARGB, NULL, &out) != Ok || !out) {
        return NULL;
    }
    GpGraphics *gfx = NULL;
    if (GdipGetImageGraphicsContext((GpImage *)out, &gfx) == Ok && gfx) {
        GdipSetPixelOffsetMode(gfx, PixelOffsetModeHalf);
        GdipSetInterpolationMode(gfx, InterpolationModeNearestNeighbor);
        GdipTranslateWorldTransform(gfx, (REAL)w * 0.5f, (REAL)h * 0.5f, MatrixOrderPrepend);
        if (p->rotation != 0) {
            GdipRotateWorldTransform(gfx, (REAL)(p->rotation * 90), MatrixOrderPrepend);
        }
        if (p->flipH || p->flipV) {
            GdipScaleWorldTransform(gfx, p->flipH ? -1.0f : 1.0f,
                                    p->flipV ? -1.0f : 1.0f, MatrixOrderPrepend);
        }
        GdipDrawImageRect(gfx, (GpImage *)p->origBmp,
                          -(REAL)p->origW * 0.5f, -(REAL)p->origH * 0.5f,
                          (REAL)p->origW, (REAL)p->origH);
        GdipFlush(gfx, FlushIntentionSync);
        GdipDeleteGraphics(gfx);
    }
    return out;
}

static void SetPinTopmost(PinWindowData *p, BOOL topmost) {
    p->isTopmost = topmost;
    SetWindowPos(p->hwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void SetPinClickThrough(PinWindowData *p, BOOL enable) {
    p->isClickThrough = enable;
    LONG_PTR ex = GetWindowLongPtrW(p->hwnd, GWL_EXSTYLE);
    if (enable) ex |= WS_EX_TRANSPARENT;
    else ex &= ~WS_EX_TRANSPARENT;
    SetWindowLongPtrW(p->hwnd, GWL_EXSTYLE, ex);
    if (enable) p->hovered = FALSE;
    ShowPinHud(p, enable ? L"已开启鼠标穿透" : L"已关闭鼠标穿透");
}

static void CopyPinPixelColorAtCursor(PinWindowData *p) {
    if (!p || !p->origBmp || p->isThumbnail) return;
    POINT pt;
    GetCursorPos(&pt);
    ScreenToClient(p->hwnd, &pt);

    float dpiScale = App_GetDpiScaleForWindow(p->hwnd);
    int dispW = 0, dispH = 0;
    GetDisplayImageSize(p, dpiScale, &dispW, &dispH);

    float nx = (float)(pt.x - PIN_PAD) / (float)dispW - 0.5f;
    float ny = (float)(pt.y - PIN_PAD) / (float)dispH - 0.5f;
    if (nx < -0.5f || nx > 0.5f || ny < -0.5f || ny > 0.5f) return;

    /* Inverse rotation & flips */
    float rx = nx, ry = ny;
    switch (p->rotation % 4) {
        case 1: rx = ny;  ry = -nx; break;
        case 2: rx = -nx; ry = -ny; break;
        case 3: rx = -ny; ry = nx;  break;
        default: break;
    }
    if (p->flipH) rx = -rx;
    if (p->flipV) ry = -ry;

    int ox = ClampPinInt((int)floorf((rx + 0.5f) * (float)p->origW), 0, p->origW - 1);
    int oy = ClampPinInt((int)floorf((ry + 0.5f) * (float)p->origH), 0, p->origH - 1);

    ARGB argb = 0;
    if (GdipBitmapGetPixel(p->origBmp, ox, oy, &argb) == Ok) {
        uint8_t r = (uint8_t)((argb >> 16) & 0xFFu);
        uint8_t g = (uint8_t)((argb >> 8) & 0xFFu);
        uint8_t b = (uint8_t)(argb & 0xFFu);
        wchar_t buf[48], hud[64];
        if (App_GetConfig()->colorFormatRgb) {
            swprintf(buf, 48, L"rgb(%d, %d, %d)", r, g, b);
        } else {
            swprintf(buf, 48, L"#%02X%02X%02X", r, g, b);
        }
        Img_CopyTextToClipboard(p->hwnd, buf);
        swprintf(hud, 64, L"已复制 %s", buf);
        ShowPinHud(p, hud);
    }
}

static void TriggerPinOcr(const PinWindowData *p) {
    if (!p) return;
    GpBitmap *exp = CreateTransformedExportBitmap(p);
    if (!exp) return;
    RECT wr = {0};
    GetWindowRect(p->hwnd, &wr);
    POINT anchor = {wr.left, wr.bottom + 8};
    Ocr_RecognizeAndShowAsync(App_GetMainHwnd(), exp, anchor, TRUE);
}

static void ShowPinContextMenu(PinWindowData *p, POINT screenPt) {
    HMENU hMenu = CreatePopupMenu();
    HMENU hAlphaMenu = CreatePopupMenu();
    if (!hMenu || !hAlphaMenu) {
        if (hMenu) DestroyMenu(hMenu);
        if (hAlphaMenu) DestroyMenu(hAlphaMenu);
        return;
    }

    AppendMenuW(hMenu, MF_STRING, IDM_PIN_COPY, L"复制图像\tCtrl+C");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_SAVE, L"另存为...\tCtrl+S");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_OCR, L"OCR 识别文字\tO");
    AppendMenuW(hMenu, MF_STRING | (p->isThumbnail ? MF_CHECKED : 0),
                IDM_PIN_THUMBNAIL, L"缩略图模式\t双击");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_ROTATE90, L"顺时针旋转 90°\t1 / R");
    AppendMenuW(hMenu, MF_STRING | (p->flipH ? MF_CHECKED : 0), IDM_PIN_FLIP_H, L"水平翻转\tH");
    AppendMenuW(hMenu, MF_STRING | (p->flipV ? MF_CHECKED : 0), IDM_PIN_FLIP_V, L"垂直翻转\tV");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_RESET, L"重置大小与方向\tSpace");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    int pct = (p->opacity * 100 + 127) / 255;
    AppendMenuW(hAlphaMenu, MF_STRING | (pct >= 95 ? MF_CHECKED : 0), IDM_PIN_ALPHA_100, L"100% (不透明)");
    AppendMenuW(hAlphaMenu, MF_STRING | (pct >= 75 && pct < 95 ? MF_CHECKED : 0), IDM_PIN_ALPHA_80, L"80%");
    AppendMenuW(hAlphaMenu, MF_STRING | (pct >= 55 && pct < 75 ? MF_CHECKED : 0), IDM_PIN_ALPHA_60, L"60%");
    AppendMenuW(hAlphaMenu, MF_STRING | (pct >= 35 && pct < 55 ? MF_CHECKED : 0), IDM_PIN_ALPHA_40, L"40%");
    AppendMenuW(hAlphaMenu, MF_STRING | (pct < 35 ? MF_CHECKED : 0), IDM_PIN_ALPHA_20, L"20%");
    AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hAlphaMenu, L"透明度\tCtrl+滚轮");

    AppendMenuW(hMenu, MF_STRING | (p->isTopmost ? MF_CHECKED : 0), IDM_PIN_TOPMOST, L"置顶显示");
    AppendMenuW(hMenu, MF_STRING | (p->isClickThrough ? MF_CHECKED : 0),
                IDM_PIN_CLICKTHROUGH, L"鼠标穿透 (托盘可取消)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_CLOSE, L"关闭贴图\tEsc / 中键");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_CLOSE_ALL, L"关闭所有贴图");

    SetForegroundWindow(p->hwnd);
    UINT cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, p->hwnd, NULL);
    DestroyMenu(hMenu); /* Also destroys submenu hAlphaMenu */

    POINT unused = {0, 0};
    switch (cmd) {
        case IDM_PIN_COPY: {
            GpBitmap *exp = CreateTransformedExportBitmap(p);
            if (exp) {
                Img_CopyGpBitmapToClipboard(p->hwnd, exp);
                GdipDisposeImage((GpImage *)exp);
                ShowPinHud(p, L"已复制到剪贴板");
            }
            break;
        }
        case IDM_PIN_SAVE: {
            GpBitmap *exp = CreateTransformedExportBitmap(p);
            if (exp) {
                AppConfig *cfg = App_GetConfig();
                if (p->isTopmost) SetWindowPos(p->hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                BOOL ok = Img_SaveDialogAndExport(p->hwnd, exp, cfg->lastSaveDir, MAX_PATH);
                GdipDisposeImage((GpImage *)exp);
                if (p->isTopmost) SetWindowPos(p->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                if (ok) {
                    App_SaveConfig();
                    ShowPinHud(p, L"保存成功");
                }
            }
            break;
        }
        case IDM_PIN_OCR:
            TriggerPinOcr(p);
            break;
        case IDM_PIN_THUMBNAIL:
            p->isThumbnail = !p->isThumbnail;
            ShowPinHud(p, p->isThumbnail ? L"缩略图" : L"已还原");
            break;
        case IDM_PIN_ROTATE90:
            p->rotation = (p->rotation + 1) % 4;
            UpdatePinSurface(p, FALSE, unused);
            break;
        case IDM_PIN_FLIP_H:
            p->flipH = !p->flipH;
            UpdatePinSurface(p, FALSE, unused);
            break;
        case IDM_PIN_FLIP_V:
            p->flipV = !p->flipV;
            UpdatePinSurface(p, FALSE, unused);
            break;
        case IDM_PIN_RESET:
            p->scale = 1.0f;
            p->rotation = 0;
            p->flipH = FALSE;
            p->flipV = FALSE;
            p->isThumbnail = FALSE;
            ShowPinHud(p, L"100%");
            break;
        case IDM_PIN_ALPHA_100: p->opacity = 255; ShowPinHud(p, L"透明度 100%"); break;
        case IDM_PIN_ALPHA_80:  p->opacity = 204; ShowPinHud(p, L"透明度 80%");  break;
        case IDM_PIN_ALPHA_60:  p->opacity = 153; ShowPinHud(p, L"透明度 60%");  break;
        case IDM_PIN_ALPHA_40:  p->opacity = 102; ShowPinHud(p, L"透明度 40%");  break;
        case IDM_PIN_ALPHA_20:  p->opacity = 51;  ShowPinHud(p, L"透明度 20%");  break;
        case IDM_PIN_TOPMOST:
            SetPinTopmost(p, !p->isTopmost);
            ShowPinHud(p, p->isTopmost ? L"已置顶" : L"取消置顶");
            break;
        case IDM_PIN_CLICKTHROUGH:
            SetPinClickThrough(p, !p->isClickThrough);
            break;
        case IDM_PIN_CLOSE:
            DestroyWindow(p->hwnd);
            break;
        case IDM_PIN_CLOSE_ALL:
            Pin_CloseAll();
            break;
        default:
            break;
    }
}

/** @brief 贴图窗口过程：处理拖拽移动、光标锚点滚轮缩放、快捷键与右键菜单。 */
static LRESULT CALLBACK PinWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PinWindowData *p = (PinWindowData *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_NCCREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return TRUE;
        }

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(NULL, IDC_SIZEALL));
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN: {
            if (!p) break;
            SetFocus(hwnd);
            p->dragging = TRUE;
            GetCursorPos(&p->dragStartScreen);
            RECT wr;
            GetWindowRect(hwnd, &wr);
            p->winStartPos.x = wr.left;
            p->winStartPos.y = wr.top;
            SetCapture(hwnd);
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!p) break;
            if (!p->hovered) {
                p->hovered = TRUE;
                TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                POINT unused = {0, 0};
                UpdatePinSurface(p, FALSE, unused);
            }
            if (p->dragging) {
                POINT cur;
                GetCursorPos(&cur);
                int nx = p->winStartPos.x + (cur.x - p->dragStartScreen.x);
                int ny = p->winStartPos.y + (cur.y - p->dragStartScreen.y);
                SetWindowPos(hwnd, NULL, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (p && p->hovered) {
                p->hovered = FALSE;
                POINT unused = {0, 0};
                UpdatePinSurface(p, FALSE, unused);
            }
            return 0;

        case WM_LBUTTONUP:
            if (p && p->dragging) {
                p->dragging = FALSE;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            return 0;

        case WM_CAPTURECHANGED:
            if (p) p->dragging = FALSE;
            break;

        case WM_LBUTTONDBLCLK:
            if (p) {
                p->isThumbnail = !p->isThumbnail;
                ShowPinHud(p, p->isThumbnail ? L"缩略图模式" : L"已恢复");
            }
            return 0;

        case WM_MBUTTONUP:
            DestroyWindow(hwnd);
            return 0;

        case WM_RBUTTONUP:
            if (p) {
                POINT pt;
                GetCursorPos(&pt);
                ShowPinContextMenu(p, pt);
            }
            return 0;

        case WM_MOUSEWHEEL: {
            if (!p) break;
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            BOOL ctrl = (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0;

            if (ctrl) {
                int step = (delta > 0) ? 15 : -15;
                p->opacity = ClampPinInt(p->opacity + step, 38, 255);
                wchar_t buf[48];
                int pct = (p->opacity * 100 + 127) / 255;
                swprintf(buf, 48, L"透明度 %d%%", pct);
                ShowPinHud(p, buf);
                return 0;
            }

            if (p->isThumbnail) return 0;

            float oldScale = p->scale;
            float factor = (delta > 0) ? 1.10f : (1.0f / 1.10f);
            float newScale = ClampPinFloat(oldScale * factor, 0.10f, 5.00f);
            if (fabsf(newScale - 1.0f) < 0.03f) newScale = 1.0f;

            /* Anchor zoom around cursor position */
            POINT curScreen;
            GetCursorPos(&curScreen);
            RECT wr;
            GetWindowRect(hwnd, &wr);
            float relX = (float)(curScreen.x - wr.left - PIN_PAD);
            float relY = (float)(curScreen.y - wr.top - PIN_PAD);
            float ratio = newScale / oldScale;

            p->scale = newScale;
            POINT newPos = {
                curScreen.x - (LONG)roundf(relX * ratio) - PIN_PAD,
                curScreen.y - (LONG)roundf(relY * ratio) - PIN_PAD
            };

            wchar_t buf[48];
            swprintf(buf, 48, L"%d%%", (int)roundf(p->scale * 100.0f));
            wcsncpy(p->hudText, buf, 63);
            p->hudText[63] = L'\0';
            p->hudVisible = TRUE;
            SetTimer(hwnd, TIMER_PIN_HUD, 1100, NULL);
            UpdatePinSurface(p, TRUE, newPos);
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hDrop = (HDROP)wParam;
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
            POINT pt;
            GetCursorPos(&pt);
            for (UINT i = 0; i < count; i++) {
                wchar_t path[MAX_PATH] = {0};
                if (DragQueryFileW(hDrop, i, path, MAX_PATH) > 0) {
                    GpBitmap *bmp = Img_LoadFromFile(path);
                    if (bmp) {
                        Pin_CreateFromGpBitmap(bmp, pt.x + (int)i * 20, pt.y + (int)i * 20, TRUE);
                    }
                }
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_KEYDOWN: {
            if (!p) break;
            BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

            if (wParam == VK_ESCAPE || (ctrl && wParam == 'W')) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (ctrl && wParam == 'C') {
                GpBitmap *exp = CreateTransformedExportBitmap(p);
                if (exp) {
                    Img_CopyGpBitmapToClipboard(hwnd, exp);
                    GdipDisposeImage((GpImage *)exp);
                    ShowPinHud(p, L"已复制");
                }
                return 0;
            }
            if (ctrl && wParam == 'S') {
                GpBitmap *exp = CreateTransformedExportBitmap(p);
                if (exp) {
                    AppConfig *cfg = App_GetConfig();
                    if (p->isTopmost) SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                    BOOL ok = Img_SaveDialogAndExport(hwnd, exp, cfg->lastSaveDir, MAX_PATH);
                    GdipDisposeImage((GpImage *)exp);
                    if (p->isTopmost) SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                    if (ok) {
                        App_SaveConfig();
                        ShowPinHud(p, L"保存成功");
                    }
                }
                return 0;
            }
            if (wParam == 'C' && !ctrl) {
                CopyPinPixelColorAtCursor(p);
                return 0;
            }
            if (wParam == 'O' && !ctrl) {
                TriggerPinOcr(p);
                return 0;
            }
            if (wParam == '1' || wParam == 'R') {
                p->rotation = (p->rotation + 1) % 4;
                POINT unused = {0, 0};
                UpdatePinSurface(p, FALSE, unused);
                return 0;
            }
            if (wParam == 'H') {
                p->flipH = !p->flipH;
                POINT unused = {0, 0};
                UpdatePinSurface(p, FALSE, unused);
                return 0;
            }
            if (wParam == 'V') {
                p->flipV = !p->flipV;
                POINT unused = {0, 0};
                UpdatePinSurface(p, FALSE, unused);
                return 0;
            }
            if (wParam == VK_SPACE || wParam == '0') {
                p->scale = 1.0f;
                p->rotation = 0;
                p->flipH = FALSE;
                p->flipV = FALSE;
                p->isThumbnail = FALSE;
                ShowPinHud(p, L"100%");
                return 0;
            }

            int step = shift ? 10 : 1;
            int dx = 0, dy = 0;
            if (wParam == VK_LEFT)  dx = -step;
            if (wParam == VK_RIGHT) dx = step;
            if (wParam == VK_UP)    dy = -step;
            if (wParam == VK_DOWN)  dy = step;
            if (dx != 0 || dy != 0) {
                RECT wr;
                GetWindowRect(hwnd, &wr);
                SetWindowPos(hwnd, NULL, wr.left + dx, wr.top + dy, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            break;
        }

        case WM_TIMER:
            if (wParam == TIMER_PIN_HUD && p) {
                KillTimer(hwnd, TIMER_PIN_HUD);
                p->hudVisible = FALSE;
                POINT unused = {0, 0};
                UpdatePinSurface(p, FALSE, unused);
                return 0;
            }
            break;

        case WM_DESTROY:
            if (p) {
                if (GetCapture() == hwnd) ReleaseCapture();
                UnregisterPinNode(p);
                if (p->origBmp) GdipDisposeImage((GpImage *)p->origBmp);
                free(p);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void Pin_InitSystem(void) {
    if (g_pinClassReg) return;
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = PinWndProc;
    wc.hInstance     = App_GetInstance();
    wc.hCursor       = LoadCursorW(NULL, IDC_SIZEALL);
    wc.lpszClassName = PIN_WND_CLASS;
    if (RegisterClassExW(&wc)) {
        g_pinClassReg = TRUE;
    }
}

void Pin_ShutdownSystem(void) {
    Pin_CloseAll();
}

HWND Pin_CreateFromGpBitmap(GpBitmap *bmp, int screenX, int screenY, BOOL takeOwnership) {
    if (!bmp) return NULL;
    Pin_InitSystem();

    GpBitmap *owned = bmp;
    if (!takeOwnership) {
        UINT w = 0, h = 0;
        GdipGetImageWidth((GpImage *)bmp, &w);
        GdipGetImageHeight((GpImage *)bmp, &h);
        if (w == 0 || h == 0) return NULL;
        GpBitmap *cloned = NULL;
        if (GdipCloneBitmapAreaI(0, 0, (INT)w, (INT)h, PixelFormat32bppARGB, bmp, &cloned) != Ok || !cloned) {
            return NULL;
        }
        owned = cloned;
    }

    UINT uw = 0, uh = 0;
    GdipGetImageWidth((GpImage *)owned, &uw);
    GdipGetImageHeight((GpImage *)owned, &uh);
    if (uw == 0 || uh == 0) {
        GdipDisposeImage((GpImage *)owned);
        return NULL;
    }

    PinWindowData *p = (PinWindowData *)calloc(1, sizeof(PinWindowData));
    if (!p) {
        GdipDisposeImage((GpImage *)owned);
        return NULL;
    }
    p->origBmp = owned;
    p->origW = (int)uw;
    p->origH = (int)uh;
    p->scale = 1.0f;
    p->opacity = ClampPinInt(App_GetConfig()->defaultPinOpacity, 38, 255);
    p->isTopmost = TRUE;

    POINT pos = {screenX, screenY};
    if (screenX == CW_USEDEFAULT || screenY == CW_USEDEFAULT) {
        POINT cur = {0, 0};
        GetCursorPos(&cur);
        HMONITOR hMon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            int maxX = mi.rcWork.right - (int)uw - PIN_PAD * 2;
            int maxY = mi.rcWork.bottom - (int)uh - PIN_PAD * 2;
            pos.x = ClampPinInt(cur.x - (int)uw / 2, mi.rcWork.left, (maxX > mi.rcWork.left) ? maxX : mi.rcWork.left);
            pos.y = ClampPinInt(cur.y - (int)uh / 2, mi.rcWork.top, (maxY > mi.rcWork.top) ? maxY : mi.rcWork.top);
        } else {
            pos.x = cur.x;
            pos.y = cur.y;
        }
    } else {
        pos.x -= PIN_PAD;
        pos.y -= PIN_PAD;
    }

    DWORD exStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_ACCEPTFILES;
    HWND hwnd = CreateWindowExW(
        exStyle, PIN_WND_CLASS, L"EZscreenshot Pin",
        WS_POPUP,
        pos.x, pos.y, (int)uw + PIN_PAD * 2, (int)uh + PIN_PAD * 2,
        NULL, NULL, App_GetInstance(), p);

    if (!hwnd) {
        GdipDisposeImage((GpImage *)owned);
        free(p);
        return NULL;
    }

    p->hwnd = hwnd;
    RegisterPinNode(p);
    g_allHidden = FALSE;

    UpdatePinSurface(p, TRUE, pos);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return hwnd;
}

BOOL Pin_CreateFromClipboard(HWND owner) {
    BOOL isCard = FALSE;
    GpBitmap *bmp = Img_LoadFromClipboard(owner, &isCard, NULL, 0);
    if (!bmp) return FALSE;
    HWND hwnd = Pin_CreateFromGpBitmap(bmp, CW_USEDEFAULT, CW_USEDEFAULT, TRUE);
    return hwnd != NULL;
}

BOOL Pin_CreateFromFileDialog(HWND owner) {
    wchar_t path[MAX_PATH] = {0};
    if (!Img_OpenFileDialog(owner, path, MAX_PATH)) return FALSE;
    GpBitmap *bmp = Img_LoadFromFile(path);
    if (!bmp) return FALSE;
    HWND hwnd = Pin_CreateFromGpBitmap(bmp, CW_USEDEFAULT, CW_USEDEFAULT, TRUE);
    return hwnd != NULL;
}

void Pin_CloseAll(void) {
    while (g_pins) {
        HWND h = g_pins->hwnd;
        DestroyWindow(h);
    }
    g_allHidden = FALSE;
}

BOOL Pin_ToggleHideAll(void) {
    g_allHidden = !g_allHidden;
    for (PinWindowData *p = g_pins; p; p = p->next) {
        ShowWindow(p->hwnd, g_allHidden ? SW_HIDE : SW_SHOWNOACTIVATE);
    }
    return g_allHidden;
}

BOOL Pin_AreAllHidden(void) {
    return g_allHidden;
}

int Pin_DisableAllClickThrough(void) {
    int count = 0;
    for (PinWindowData *p = g_pins; p; p = p->next) {
        if (p->isClickThrough) {
            SetPinClickThrough(p, FALSE);
            count++;
        }
    }
    return count;
}

void Pin_ToggleClickThroughGlobal(void) {
    if (Pin_GetClickThroughCount() > 0) {
        Pin_DisableAllClickThrough();
        return;
    }
    /* Enable click-through on pin under cursor, or most recently created pin */
    POINT cur = {0, 0};
    GetCursorPos(&cur);
    PinWindowData *target = NULL;
    for (PinWindowData *p = g_pins; p; p = p->next) {
        RECT wr;
        if (IsWindowVisible(p->hwnd) && GetWindowRect(p->hwnd, &wr) && PtInRect(&wr, cur)) {
            target = p;
            break;
        }
    }
    if (!target) target = g_pins;
    if (target) {
        SetPinClickThrough(target, TRUE);
    }
}

int Pin_GetCount(void) {
    int cnt = 0;
    for (PinWindowData *p = g_pins; p; p = p->next) cnt++;
    return cnt;
}

int Pin_GetClickThroughCount(void) {
    int cnt = 0;
    for (PinWindowData *p = g_pins; p; p = p->next) {
        if (p->isClickThrough) cnt++;
    }
    return cnt;
}
