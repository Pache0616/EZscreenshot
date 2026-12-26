/**
 * @file image_io.c
 * @brief 32 位 DIB 转换、马赛克像素滤波、图像文件编解码及剪贴板卡片渲染。
 */

#include "image_io.h"
#include <ctype.h>
#include <math.h>
#include <string.h>

static int ClampInt(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

HBITMAP Img_CreateDIB32(int w, int h, uint32_t **outPixels) {
    if (w <= 0 || h <= 0) return NULL;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = -h; /* Top-down */
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hBmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (hdc) ReleaseDC(NULL, hdc);

    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        return NULL;
    }
    if (outPixels) *outPixels = (uint32_t *)bits;
    return hBmp;
}

GpBitmap *Img_CreateGpBitmapFromDIB32(int w, int h, const uint32_t *bgraPixels) {
    if (w <= 0 || h <= 0 || !bgraPixels) return NULL;

    GpBitmap *bmp = NULL;
    if (GdipCreateBitmapFromScan0(w, h, 0, PixelFormat32bppARGB, NULL, &bmp) != Ok || !bmp) {
        return NULL;
    }

    GpRect lockRect = {0, 0, w, h};
    BitmapData bd;
    ZeroMemory(&bd, sizeof(bd));
    if (GdipBitmapLockBits(bmp, &lockRect, ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Ok) {
        GdipDisposeImage((GpImage *)bmp);
        return NULL;
    }

    const uint8_t *src = (const uint8_t *)bgraPixels;
    uint8_t *dst = (uint8_t *)bd.Scan0;
    size_t rowBytes = (size_t)w * 4;
    for (int y = 0; y < h; y++) {
        memcpy(dst + (size_t)y * (size_t)bd.Stride, src + (size_t)y * rowBytes, rowBytes);
    }

    GdipBitmapUnlockBits(bmp, &bd);
    return bmp;
}

GpBitmap *Img_CloneCropDIB32(int srcW, int srcH, const uint32_t *srcPixels, RECT cropRect) {
    if (!srcPixels || srcW <= 0 || srcH <= 0) return NULL;

    int x0 = ClampInt(cropRect.left, 0, srcW);
    int y0 = ClampInt(cropRect.top, 0, srcH);
    int x1 = ClampInt(cropRect.right, 0, srcW);
    int y1 = ClampInt(cropRect.bottom, 0, srcH);
    int w = x1 - x0;
    int h = y1 - y0;
    if (w <= 0 || h <= 0) return NULL;

    GpBitmap *bmp = NULL;
    if (GdipCreateBitmapFromScan0(w, h, 0, PixelFormat32bppARGB, NULL, &bmp) != Ok || !bmp) {
        return NULL;
    }

    GpRect lockRect = {0, 0, w, h};
    BitmapData bd;
    ZeroMemory(&bd, sizeof(bd));
    if (GdipBitmapLockBits(bmp, &lockRect, ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Ok) {
        GdipDisposeImage((GpImage *)bmp);
        return NULL;
    }

    size_t rowBytes = (size_t)w * 4;
    for (int y = 0; y < h; y++) {
        const uint32_t *srcRow = srcPixels + (size_t)(y0 + y) * (size_t)srcW + x0;
        uint8_t *dstRow = (uint8_t *)bd.Scan0 + (size_t)y * (size_t)bd.Stride;
        memcpy(dstRow, srcRow, rowBytes);
    }

    GdipBitmapUnlockBits(bmp, &bd);
    return bmp;
}

void Img_ApplyMosaicToBuffer(uint32_t *pixels, int stridePixels, int imgW, int imgH,
                             RECT rect, int blockSize) {
    if (!pixels || imgW <= 0 || imgH <= 0 || stridePixels < imgW) return;
    if (blockSize < 2) blockSize = 2;

    int x0 = ClampInt(rect.left, 0, imgW);
    int y0 = ClampInt(rect.top, 0, imgH);
    int x1 = ClampInt(rect.right, 0, imgW);
    int y1 = ClampInt(rect.bottom, 0, imgH);
    if (x1 <= x0 || y1 <= y0) return;

    /* Align grid to image coordinates so overlapping mosaic strokes don't shimmer */
    int gx0 = (x0 / blockSize) * blockSize;
    int gy0 = (y0 / blockSize) * blockSize;

    for (int by = gy0; by < y1; by += blockSize) {
        int cy0 = (by < y0) ? y0 : by;
        int cy1 = (by + blockSize > y1) ? y1 : (by + blockSize);
        for (int bx = gx0; bx < x1; bx += blockSize) {
            int cx0 = (bx < x0) ? x0 : bx;
            int cx1 = (bx + blockSize > x1) ? x1 : (bx + blockSize);

            uint64_t sumB = 0, sumG = 0, sumR = 0, sumA = 0, cnt = 0;
            for (int y = cy0; y < cy1; y++) {
                const uint32_t *row = pixels + (size_t)y * (size_t)stridePixels;
                for (int x = cx0; x < cx1; x++) {
                    uint32_t px = row[x];
                    sumB += (px) & 0xFFu;
                    sumG += (px >> 8) & 0xFFu;
                    sumR += (px >> 16) & 0xFFu;
                    sumA += (px >> 24) & 0xFFu;
                    cnt++;
                }
            }
            if (cnt == 0) continue;

            uint32_t avg = ((uint32_t)(sumB / cnt)) |
                           ((uint32_t)(sumG / cnt) << 8) |
                           ((uint32_t)(sumR / cnt) << 16) |
                           ((uint32_t)(sumA / cnt) << 24);

            for (int y = cy0; y < cy1; y++) {
                uint32_t *row = pixels + (size_t)y * (size_t)stridePixels;
                for (int x = cx0; x < cx1; x++) {
                    row[x] = avg;
                }
            }
        }
    }
}

/** @brief 按 MIME 类型（如 "image/png"）查找 GDI+ 图像编码器 CLSID。 */
static BOOL GetEncoderClsid(const wchar_t *mimeType, CLSID *outClsid) {
    UINT num = 0, size = 0;
    if (GetImageEncodersSize(&num, &size) != Ok || size == 0) return FALSE;

    ImageCodecInfo *codecs = (ImageCodecInfo *)malloc(size);
    if (!codecs) return FALSE;

    BOOL found = FALSE;
    if (GetImageEncoders(num, size, codecs) == Ok) {
        for (UINT i = 0; i < num; i++) {
            if (codecs[i].MimeType && wcscmp(codecs[i].MimeType, mimeType) == 0) {
                *outClsid = codecs[i].Clsid;
                found = TRUE;
                break;
            }
        }
    }
    free(codecs);
    return found;
}

BOOL Img_CopyGpBitmapToClipboard(HWND owner, GpBitmap *bmp) {
    if (!bmp) return FALSE;

    UINT w = 0, h = 0;
    if (GdipGetImageWidth((GpImage *)bmp, &w) != Ok ||
        GdipGetImageHeight((GpImage *)bmp, &h) != Ok || w == 0 || h == 0) {
        return FALSE;
    }

    /* Lock pixels once to build CF_DIB (bottom-up 32bpp BI_RGB) */
    GpRect lockRect = {0, 0, (INT)w, (INT)h};
    BitmapData bd;
    ZeroMemory(&bd, sizeof(bd));
    if (GdipBitmapLockBits(bmp, &lockRect, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok) {
        return FALSE;
    }

    size_t rowBytes = (size_t)w * 4;
    size_t dibSize = sizeof(BITMAPINFOHEADER) + rowBytes * (size_t)h;
    HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibSize);
    if (hDib) {
        uint8_t *dst = (uint8_t *)GlobalLock(hDib);
        if (dst) {
            BITMAPINFOHEADER *bih = (BITMAPINFOHEADER *)dst;
            ZeroMemory(bih, sizeof(*bih));
            bih->biSize        = sizeof(BITMAPINFOHEADER);
            bih->biWidth       = (LONG)w;
            bih->biHeight      = (LONG)h; /* Bottom-up for universal clipboard compatibility */
            bih->biPlanes      = 1;
            bih->biBitCount    = 32;
            bih->biCompression = BI_RGB;
            bih->biSizeImage   = (DWORD)(rowBytes * (size_t)h);

            uint8_t *pxDst = dst + sizeof(BITMAPINFOHEADER);
            for (UINT y = 0; y < h; y++) {
                const uint8_t *srcRow = (const uint8_t *)bd.Scan0 + (size_t)(h - 1 - y) * (size_t)bd.Stride;
                memcpy(pxDst + (size_t)y * rowBytes, srcRow, rowBytes);
            }
            GlobalUnlock(hDib);
        } else {
            GlobalFree(hDib);
            hDib = NULL;
        }
    }
    GdipBitmapUnlockBits(bmp, &bd);

    /* Also encode PNG stream so alpha-aware applications receive lossless PNG */
    HGLOBAL hPng = NULL;
    CLSID pngClsid;
    if (GetEncoderClsid(L"image/png", &pngClsid)) {
        IStream *stream = NULL;
        if (SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &stream)) && stream) {
            if (GdipSaveImageToStream((GpImage *)bmp, stream, &pngClsid, NULL) == Ok) {
                HGLOBAL hMem = NULL;
                if (SUCCEEDED(GetHGlobalFromStream(stream, &hMem)) && hMem) {
                    STATSTG st;
                    ZeroMemory(&st, sizeof(st));
                    if (SUCCEEDED(IStream_Stat(stream, &st, STATFLAG_NONAME))) {
                        SIZE_T sz = (SIZE_T)st.cbSize.QuadPart;
                        void *srcPtr = GlobalLock(hMem);
                        if (srcPtr && sz > 0) {
                            hPng = GlobalAlloc(GMEM_MOVEABLE, sz);
                            if (hPng) {
                                void *dstPtr = GlobalLock(hPng);
                                if (dstPtr) {
                                    memcpy(dstPtr, srcPtr, sz);
                                    GlobalUnlock(hPng);
                                } else {
                                    GlobalFree(hPng);
                                    hPng = NULL;
                                }
                            }
                            GlobalUnlock(hMem);
                        }
                    }
                }
            }
            IStream_Release(stream);
        }
    }

    if (!hDib && !hPng) return FALSE;

    if (!OpenClipboard(owner)) {
        if (hDib) GlobalFree(hDib);
        if (hPng) GlobalFree(hPng);
        return FALSE;
    }

    EmptyClipboard();
    BOOL ok = FALSE;
    if (hPng) {
        UINT fmtPng = RegisterClipboardFormatW(L"PNG");
        if (fmtPng && SetClipboardData(fmtPng, hPng)) {
            hPng = NULL;
            ok = TRUE;
        }
    }
    if (hDib) {
        if (SetClipboardData(CF_DIB, hDib)) {
            hDib = NULL;
            ok = TRUE;
        }
    }
    CloseClipboard();

    if (hDib) GlobalFree(hDib);
    if (hPng) GlobalFree(hPng);
    return ok;
}

BOOL Img_CopyTextToClipboard(HWND owner, const wchar_t *text) {
    if (!text) return FALSE;
    size_t len = wcslen(text) + 1;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, len * sizeof(wchar_t));
    if (!hMem) return FALSE;

    wchar_t *dst = (wchar_t *)GlobalLock(hMem);
    if (!dst) {
        GlobalFree(hMem);
        return FALSE;
    }
    memcpy(dst, text, len * sizeof(wchar_t));
    GlobalUnlock(hMem);

    if (!OpenClipboard(owner)) {
        GlobalFree(hMem);
        return FALSE;
    }
    EmptyClipboard();
    BOOL ok = (SetClipboardData(CF_UNICODETEXT, hMem) != NULL);
    CloseClipboard();
    if (!ok) GlobalFree(hMem);
    return ok;
}

static int HexDigit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return 10 + (c - L'a');
    if (c >= L'A' && c <= L'F') return 10 + (c - L'A');
    return -1;
}

BOOL Img_ParseColorString(const wchar_t *text, uint8_t *outA, uint8_t *outR, uint8_t *outG, uint8_t *outB) {
    if (!text) return FALSE;

    /* Trim leading/trailing whitespace */
    while (*text && iswspace(*text)) text++;
    size_t len = wcslen(text);
    while (len > 0 && iswspace(text[len - 1])) len--;
    if (len == 0 || len > 64) return FALSE;

    wchar_t buf[68];
    wmemcpy(buf, text, len);
    buf[len] = L'\0';

    if (buf[0] == L'#') {
        const wchar_t *hex = buf + 1;
        size_t hlen = len - 1;
        for (size_t i = 0; i < hlen; i++) {
            if (HexDigit(hex[i]) < 0) return FALSE;
        }
        if (hlen == 3) {
            int r = HexDigit(hex[0]) * 17;
            int g = HexDigit(hex[1]) * 17;
            int b = HexDigit(hex[2]) * 17;
            if (outA) *outA = 255;
            if (outR) *outR = (uint8_t)r;
            if (outG) *outG = (uint8_t)g;
            if (outB) *outB = (uint8_t)b;
            return TRUE;
        } else if (hlen == 6) {
            int r = HexDigit(hex[0]) * 16 + HexDigit(hex[1]);
            int g = HexDigit(hex[2]) * 16 + HexDigit(hex[3]);
            int b = HexDigit(hex[4]) * 16 + HexDigit(hex[5]);
            if (outA) *outA = 255;
            if (outR) *outR = (uint8_t)r;
            if (outG) *outG = (uint8_t)g;
            if (outB) *outB = (uint8_t)b;
            return TRUE;
        } else if (hlen == 8) {
            int a = HexDigit(hex[0]) * 16 + HexDigit(hex[1]);
            int r = HexDigit(hex[2]) * 16 + HexDigit(hex[3]);
            int g = HexDigit(hex[4]) * 16 + HexDigit(hex[5]);
            int b = HexDigit(hex[6]) * 16 + HexDigit(hex[7]);
            if (outA) *outA = (uint8_t)a;
            if (outR) *outR = (uint8_t)r;
            if (outG) *outG = (uint8_t)g;
            if (outB) *outB = (uint8_t)b;
            return TRUE;
        }
        return FALSE;
    }

    int r = 0, g = 0, b = 0;
    double af = 1.0;
    wchar_t tail = 0;
    if (swscanf(buf, L" rgb ( %d , %d , %d ) %lc", &r, &g, &b, &tail) == 3 ||
        swscanf(buf, L" RGB ( %d , %d , %d ) %lc", &r, &g, &b, &tail) == 3 ||
        swscanf(buf, L" %d , %d , %d %lc", &r, &g, &b, &tail) == 3) {
        if (r >= 0 && r <= 255 && g >= 0 && g <= 255 && b >= 0 && b <= 255) {
            if (outA) *outA = 255;
            if (outR) *outR = (uint8_t)r;
            if (outG) *outG = (uint8_t)g;
            if (outB) *outB = (uint8_t)b;
            return TRUE;
        }
    }
    if (swscanf(buf, L" rgba ( %d , %d , %d , %lf ) %lc", &r, &g, &b, &af, &tail) == 4 ||
        swscanf(buf, L" RGBA ( %d , %d , %d , %lf ) %lc", &r, &g, &b, &af, &tail) == 4) {
        if (r >= 0 && r <= 255 && g >= 0 && g <= 255 && b >= 0 && b <= 255 && af >= 0.0 && af <= 255.0) {
            int a = (af <= 1.0) ? (int)(af * 255.0 + 0.5) : (int)(af + 0.5);
            if (outA) *outA = (uint8_t)ClampInt(a, 0, 255);
            if (outR) *outR = (uint8_t)r;
            if (outG) *outG = (uint8_t)g;
            if (outB) *outB = (uint8_t)b;
            return TRUE;
        }
    }

    return FALSE;
}

static void AddRoundedRectPath(GpPath *path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    GdipAddPathArc(path, x, y, d, d, 180.0f, 90.0f);
    GdipAddPathArc(path, x + w - d, y, d, d, 270.0f, 90.0f);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    GdipAddPathArc(path, x, y + h - d, d, d, 90.0f, 90.0f);
    GdipClosePathFigure(path);
}

GpBitmap *Img_CreateColorCardBitmap(uint8_t a, uint8_t r, uint8_t g, uint8_t b, float dpiScale) {
    if (dpiScale < 1.0f) dpiScale = 1.0f;
    int w = (int)(220.0f * dpiScale);
    int h = (int)(110.0f * dpiScale);

    GpBitmap *bmp = NULL;
    if (GdipCreateBitmapFromScan0(w, h, 0, PixelFormat32bppARGB, NULL, &bmp) != Ok || !bmp) {
        return NULL;
    }

    GpGraphics *gfx = NULL;
    if (GdipGetImageGraphicsContext((GpImage *)bmp, &gfx) != Ok || !gfx) {
        GdipDisposeImage((GpImage *)bmp);
        return NULL;
    }

    GdipSetSmoothingMode(gfx, SmoothingModeAntiAlias);
    GdipSetTextRenderingHint(gfx, TextRenderingHintAntiAliasGridFit);
    GdipGraphicsClear(gfx, 0xFF1F232B);

    /* Left color swatch box */
    float pad = 12.0f * dpiScale;
    float swSize = (float)h - pad * 2.0f;
    GpPath *swPath = NULL;
    GdipCreatePath(FillModeAlternate, &swPath);
    AddRoundedRectPath(swPath, pad, pad, swSize, swSize, 8.0f * dpiScale);

    /* Checkerboard hint behind translucent swatch */
    GpSolidFill *chkDark = NULL, *chkLight = NULL;
    GdipCreateSolidFill(0xFF3A3F4B, &chkDark);
    GdipCreateSolidFill(0xFF545B6A, &chkLight);
    if (a < 255) {
        GdipSetClipPath(gfx, swPath, CombineModeReplace);
        int cell = (int)(8.0f * dpiScale);
        if (cell < 4) cell = 4;
        for (int cy = (int)pad; cy < (int)(pad + swSize); cy += cell) {
            for (int cx = (int)pad; cx < (int)(pad + swSize); cx += cell) {
                BOOL alt = (((cx - (int)pad) / cell) + ((cy - (int)pad) / cell)) & 1;
                GdipFillRectangle(gfx, (GpBrush *)(alt ? chkDark : chkLight),
                                  (REAL)cx, (REAL)cy, (REAL)cell, (REAL)cell);
            }
        }
        GdipResetClip(gfx);
    }

    ARGB swatchColor = ((ARGB)a << 24) | ((ARGB)r << 16) | ((ARGB)g << 8) | (ARGB)b;
    GpSolidFill *swBrush = NULL;
    GpPen *borderPen = NULL;
    GdipCreateSolidFill(swatchColor, &swBrush);
    GdipCreatePen1(0x55FFFFFF, 1.5f * dpiScale, UnitPixel, &borderPen);
    GdipFillPath(gfx, (GpBrush *)swBrush, swPath);
    GdipDrawPath(gfx, borderPen, swPath);

    /* Color labels */
    GpFontFamily *ff = NULL;
    GpFont *fontTitle = NULL, *fontSub = NULL;
    GpStringFormat *sf = NULL;
    GpSolidFill *txtPrimary = NULL, *txtMuted = NULL;

    if (GdipCreateFontFamilyFromName(L"Consolas", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    if (ff) {
        GdipCreateFont(ff, 15.0f * dpiScale, FontStyleBold, UnitPixel, &fontTitle);
        GdipCreateFont(ff, 12.0f * dpiScale, FontStyleRegular, UnitPixel, &fontSub);
    }
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
    GdipCreateSolidFill(0xFFF3F6FC, &txtPrimary);
    GdipCreateSolidFill(0xFFA7B1C2, &txtMuted);

    wchar_t hexBuf[32];
    wchar_t rgbBuf[48];
    if (a == 255) {
        swprintf(hexBuf, 32, L"#%02X%02X%02X", r, g, b);
        swprintf(rgbBuf, 48, L"RGB(%d, %d, %d)", r, g, b);
    } else {
        swprintf(hexBuf, 32, L"#%02X%02X%02X%02X", a, r, g, b);
        swprintf(rgbBuf, 48, L"RGBA(%d,%d,%d,%.2f)", r, g, b, a / 255.0);
    }

    float tx = pad * 2.0f + swSize;
    float tw = (float)w - tx - pad;
    if (fontTitle && fontSub && sf) {
        RectF r1 = {tx, pad + 12.0f * dpiScale, tw, 28.0f * dpiScale};
        RectF r2 = {tx, pad + 44.0f * dpiScale, tw, 24.0f * dpiScale};
        GdipDrawString(gfx, hexBuf, -1, fontTitle, &r1, sf, (GpBrush *)txtPrimary);
        GdipDrawString(gfx, rgbBuf, -1, fontSub, &r2, sf, (GpBrush *)txtMuted);
    }

    if (txtPrimary) GdipDeleteBrush((GpBrush *)txtPrimary);
    if (txtMuted) GdipDeleteBrush((GpBrush *)txtMuted);
    if (sf) GdipDeleteStringFormat(sf);
    if (fontTitle) GdipDeleteFont(fontTitle);
    if (fontSub) GdipDeleteFont(fontSub);
    if (ff) GdipDeleteFontFamily(ff);
    if (borderPen) GdipDeletePen(borderPen);
    if (swBrush) GdipDeleteBrush((GpBrush *)swBrush);
    if (chkDark) GdipDeleteBrush((GpBrush *)chkDark);
    if (chkLight) GdipDeleteBrush((GpBrush *)chkLight);
    if (swPath) GdipDeletePath(swPath);
    GdipDeleteGraphics(gfx);
    return bmp;
}

GpBitmap *Img_CreateTextCardBitmap(const wchar_t *text, float dpiScale) {
    if (!text || !text[0]) return NULL;
    if (dpiScale < 1.0f) dpiScale = 1.0f;

    /* Normalize tabs to spaces for predictable layout */
    size_t srcLen = wcslen(text);
    if (srcLen > 4096) srcLen = 4096;
    wchar_t *clean = (wchar_t *)malloc((srcLen * 4 + 2) * sizeof(wchar_t));
    if (!clean) return NULL;
    size_t outLen = 0;
    for (size_t i = 0; i < srcLen; i++) {
        if (text[i] == L'\t') {
            clean[outLen++] = L' ';
            clean[outLen++] = L' ';
            clean[outLen++] = L' ';
            clean[outLen++] = L' ';
        } else {
            clean[outLen++] = text[i];
        }
    }
    clean[outLen] = L'\0';

    /* Measure using a scratch 1x1 graphics context */
    GpBitmap *tmpBmp = NULL;
    GpGraphics *tmpGfx = NULL;
    GdipCreateBitmapFromScan0(1, 1, 0, PixelFormat32bppARGB, NULL, &tmpBmp);
    GdipGetImageGraphicsContext((GpImage *)tmpBmp, &tmpGfx);
    GdipSetTextRenderingHint(tmpGfx, TextRenderingHintAntiAliasGridFit);

    GpFontFamily *ff = NULL;
    GpFont *font = NULL;
    GpStringFormat *sf = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    GdipCreateFont(ff, 14.0f * dpiScale, FontStyleRegular, UnitPixel, &font);
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);

    float maxTextW = 540.0f * dpiScale;
    RectF layoutRect = {0.0f, 0.0f, maxTextW, 900.0f * dpiScale};
    RectF boundRect = {0};
    INT charsFitted = 0, linesFilled = 0;
    GdipMeasureString(tmpGfx, clean, (INT)outLen, font, &layoutRect, sf,
                      &boundRect, &charsFitted, &linesFilled);

    GdipDeleteGraphics(tmpGfx);
    GdipDisposeImage((GpImage *)tmpBmp);

    float padX = 16.0f * dpiScale;
    float padY = 12.0f * dpiScale;
    int cardW = ClampInt((int)ceilf(boundRect.Width + padX * 2.0f) + 4, (int)(80 * dpiScale), (int)(620 * dpiScale));
    int cardH = ClampInt((int)ceilf(boundRect.Height + padY * 2.0f) + 4, (int)(44 * dpiScale), (int)(940 * dpiScale));

    GpBitmap *bmp = NULL;
    if (GdipCreateBitmapFromScan0(cardW, cardH, 0, PixelFormat32bppARGB, NULL, &bmp) != Ok || !bmp) {
        if (sf) GdipDeleteStringFormat(sf);
        if (font) GdipDeleteFont(font);
        if (ff) GdipDeleteFontFamily(ff);
        free(clean);
        return NULL;
    }

    GpGraphics *gfx = NULL;
    GdipGetImageGraphicsContext((GpImage *)bmp, &gfx);
    GdipSetSmoothingMode(gfx, SmoothingModeAntiAlias);
    GdipSetTextRenderingHint(gfx, TextRenderingHintAntiAliasGridFit);
    GdipGraphicsClear(gfx, 0xFF1F232B);

    /* Subtle accent left stripe */
    GpSolidFill *accent = NULL, *txtBrush = NULL;
    GdipCreateSolidFill(0xFF00A8FF, &accent);
    GdipCreateSolidFill(0xFFF0F4FA, &txtBrush);
    GdipFillRectangle(gfx, (GpBrush *)accent, 0.0f, 0.0f, 4.0f * dpiScale, (REAL)cardH);

    RectF drawRect = {padX + 2.0f * dpiScale, padY,
                      (REAL)cardW - padX * 2.0f - 2.0f * dpiScale,
                      (REAL)cardH - padY * 2.0f};
    GdipDrawString(gfx, clean, (INT)outLen, font, &drawRect, sf, (GpBrush *)txtBrush);

    if (accent) GdipDeleteBrush((GpBrush *)accent);
    if (txtBrush) GdipDeleteBrush((GpBrush *)txtBrush);
    if (sf) GdipDeleteStringFormat(sf);
    if (font) GdipDeleteFont(font);
    if (ff) GdipDeleteFontFamily(ff);
    GdipDeleteGraphics(gfx);
    free(clean);
    return bmp;
}

/** @brief 将剪贴板 CF_DIB / CF_DIBV5 全局内存块解码为 32bpp ARGB GpBitmap。 */
static GpBitmap *LoadFromDIBHandle(HGLOBAL hMem) {
    const BYTE *raw = (const BYTE *)GlobalLock(hMem);
    if (!raw) return NULL;

    const BITMAPINFOHEADER *bih = (const BITMAPINFOHEADER *)raw;
    int w = bih->biWidth;
    int h = abs(bih->biHeight);
    if (w <= 0 || h <= 0 || bih->biSize < sizeof(BITMAPINFOHEADER)) {
        GlobalUnlock(hMem);
        return NULL;
    }

    /* Use GDI CreateDIBitmap + GetDIBits to convert any DIB format (1/4/8/16/24/32/bitfields) into 32bpp top-down */
    GpBitmap *result = NULL;
    BOOL direct32 = (bih->biBitCount == 32 && (bih->biCompression == BI_RGB || bih->biCompression == BI_BITFIELDS));
    if (direct32 && bih->biCompression == BI_RGB) {
        DWORD paletteBytes = bih->biClrUsed * sizeof(RGBQUAD);
        const uint32_t *srcPx = (const uint32_t *)(raw + bih->biSize + paletteBytes);
        SIZE_T memSize = GlobalSize(hMem);
        SIZE_T needed = bih->biSize + paletteBytes + (SIZE_T)w * (SIZE_T)h * 4;
        if (memSize >= needed) {
            uint32_t *buf = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
            if (buf) {
                BOOL bottomUp = (bih->biHeight > 0);
                BOOL anyNonZeroAlpha = FALSE;
                for (int y = 0; y < h; y++) {
                    int sy = bottomUp ? (h - 1 - y) : y;
                    const uint32_t *srow = srcPx + (size_t)sy * (size_t)w;
                    uint32_t *drow = buf + (size_t)y * (size_t)w;
                    for (int x = 0; x < w; x++) {
                        uint32_t p = srow[x];
                        if ((p & 0xFF000000u) != 0) anyNonZeroAlpha = TRUE;
                        drow[x] = p;
                    }
                }
                if (!anyNonZeroAlpha) {
                    size_t total = (size_t)w * (size_t)h;
                    for (size_t i = 0; i < total; i++) buf[i] |= 0xFF000000u;
                }
                result = Img_CreateGpBitmapFromDIB32(w, h, buf);
                free(buf);
            }
        }
    }

    if (!result) {
        const BITMAPINFO *bmi = (const BITMAPINFO *)raw;
        DWORD colorTableBytes = 0;
        if (bih->biSize == sizeof(BITMAPINFOHEADER)) {
            if (bih->biCompression == BI_BITFIELDS) colorTableBytes = 12;
            else if (bih->biBitCount <= 8) {
                DWORD colors = bih->biClrUsed ? bih->biClrUsed : (1u << bih->biBitCount);
                colorTableBytes = colors * sizeof(RGBQUAD);
            }
        } else if (bih->biBitCount <= 8 && bih->biClrUsed > 0) {
            colorTableBytes = bih->biClrUsed * sizeof(RGBQUAD);
        }
        const void *bits = raw + bih->biSize + colorTableBytes;

        HDC hdc = GetDC(NULL);
        HBITMAP hBmp = CreateDIBitmap(hdc, bih, CBM_INIT, bits, bmi, DIB_RGB_COLORS);
        if (hBmp) {
            BITMAPINFO dstBmi;
            ZeroMemory(&dstBmi, sizeof(dstBmi));
            dstBmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            dstBmi.bmiHeader.biWidth       = w;
            dstBmi.bmiHeader.biHeight      = -h;
            dstBmi.bmiHeader.biPlanes      = 1;
            dstBmi.bmiHeader.biBitCount    = 32;
            dstBmi.bmiHeader.biCompression = BI_RGB;

            uint32_t *buf = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
            if (buf) {
                if (GetDIBits(hdc, hBmp, 0, (UINT)h, buf, &dstBmi, DIB_RGB_COLORS)) {
                    size_t total = (size_t)w * (size_t)h;
                    for (size_t i = 0; i < total; i++) buf[i] |= 0xFF000000u;
                    result = Img_CreateGpBitmapFromDIB32(w, h, buf);
                }
                free(buf);
            }
            DeleteObject(hBmp);
        }
        if (hdc) ReleaseDC(NULL, hdc);
    }

    GlobalUnlock(hMem);
    return result;
}

static GpBitmap *CloneStreamBitmap(IStream *stream) {
    GpBitmap *tmp = NULL;
    if (GdipCreateBitmapFromStream(stream, &tmp) != Ok || !tmp) return NULL;

    UINT w = 0, h = 0;
    GdipGetImageWidth((GpImage *)tmp, &w);
    GdipGetImageHeight((GpImage *)tmp, &h);
    GpBitmap *cloned = NULL;
    if (w > 0 && h > 0) {
        GdipCloneBitmapAreaI(0, 0, (INT)w, (INT)h, PixelFormat32bppARGB, tmp, &cloned);
    }
    GdipDisposeImage((GpImage *)tmp);
    return cloned;
}

GpBitmap *Img_LoadFromClipboard(HWND owner, BOOL *outIsCard, wchar_t *outSourceInfo, size_t infoCch) {
    if (outIsCard) *outIsCard = FALSE;
    if (outSourceInfo && infoCch > 0) outSourceInfo[0] = L'\0';

    if (!OpenClipboard(owner)) return NULL;

    GpBitmap *result = NULL;
    UINT fmtPng = RegisterClipboardFormatW(L"PNG");

    /* 1. Lossless PNG format */
    if (!result && fmtPng && IsClipboardFormatAvailable(fmtPng)) {
        HGLOBAL hMem = (HGLOBAL)GetClipboardData(fmtPng);
        if (hMem) {
            SIZE_T sz = GlobalSize(hMem);
            const void *src = GlobalLock(hMem);
            if (src && sz > 0) {
                HGLOBAL hCopy = GlobalAlloc(GMEM_MOVEABLE, sz);
                if (hCopy) {
                    void *dst = GlobalLock(hCopy);
                    if (dst) {
                        memcpy(dst, src, sz);
                        GlobalUnlock(hCopy);
                        IStream *stream = NULL;
                        if (SUCCEEDED(CreateStreamOnHGlobal(hCopy, TRUE, &stream)) && stream) {
                            result = CloneStreamBitmap(stream);
                            IStream_Release(stream);
                        } else {
                            GlobalFree(hCopy);
                        }
                    } else {
                        GlobalFree(hCopy);
                    }
                }
                GlobalUnlock(hMem);
            }
        }
    }

    /* 2. CF_DIB / CF_DIBV5 */
    if (!result && IsClipboardFormatAvailable(CF_DIB)) {
        HGLOBAL hMem = (HGLOBAL)GetClipboardData(CF_DIB);
        if (hMem) result = LoadFromDIBHandle(hMem);
    }
    if (!result && IsClipboardFormatAvailable(CF_DIBV5)) {
        HGLOBAL hMem = (HGLOBAL)GetClipboardData(CF_DIBV5);
        if (hMem) result = LoadFromDIBHandle(hMem);
    }

    /* 3. CF_BITMAP */
    if (!result && IsClipboardFormatAvailable(CF_BITMAP)) {
        HBITMAP hBmp = (HBITMAP)GetClipboardData(CF_BITMAP);
        if (hBmp) {
            BITMAP bm;
            if (GetObjectW(hBmp, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                BITMAPINFO bmi;
                ZeroMemory(&bmi, sizeof(bmi));
                bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth       = bm.bmWidth;
                bmi.bmiHeader.biHeight      = -bm.bmHeight;
                bmi.bmiHeader.biPlanes      = 1;
                bmi.bmiHeader.biBitCount    = 32;
                bmi.bmiHeader.biCompression = BI_RGB;
                uint32_t *buf = (uint32_t *)malloc((size_t)bm.bmWidth * (size_t)bm.bmHeight * 4);
                if (buf) {
                    HDC hdc = GetDC(NULL);
                    if (GetDIBits(hdc, hBmp, 0, (UINT)bm.bmHeight, buf, &bmi, DIB_RGB_COLORS)) {
                        size_t total = (size_t)bm.bmWidth * (size_t)bm.bmHeight;
                        for (size_t i = 0; i < total; i++) buf[i] |= 0xFF000000u;
                        result = Img_CreateGpBitmapFromDIB32(bm.bmWidth, bm.bmHeight, buf);
                    }
                    if (hdc) ReleaseDC(NULL, hdc);
                    free(buf);
                }
            }
        }
    }

    /* 4. CF_HDROP (copied image file from Explorer) */
    if (!result && IsClipboardFormatAvailable(CF_HDROP)) {
        HDROP hDrop = (HDROP)GetClipboardData(CF_HDROP);
        if (hDrop) {
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
            if (count > 0) {
                wchar_t filePath[MAX_PATH] = {0};
                if (DragQueryFileW(hDrop, 0, filePath, MAX_PATH) > 0) {
                    result = Img_LoadFromFile(filePath);
                    if (result && outSourceInfo && infoCch > 0) {
                        wcsncpy(outSourceInfo, filePath, infoCch - 1);
                        outSourceInfo[infoCch - 1] = L'\0';
                    }
                }
            }
        }
    }

    /* 5. CF_UNICODETEXT (color swatch or text note card) */
    if (!result && IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HGLOBAL hMem = (HGLOBAL)GetClipboardData(CF_UNICODETEXT);
        if (hMem) {
            const wchar_t *txt = (const wchar_t *)GlobalLock(hMem);
            if (txt && txt[0]) {
                POINT pt = {0, 0};
                GetCursorPos(&pt);
                float dpiScale = App_GetDpiScaleForPoint(pt);
                uint8_t a, r, g, b;
                if (Img_ParseColorString(txt, &a, &r, &g, &b)) {
                    result = Img_CreateColorCardBitmap(a, r, g, b, dpiScale);
                    if (result && outIsCard) *outIsCard = TRUE;
                } else {
                    result = Img_CreateTextCardBitmap(txt, dpiScale);
                    if (result && outIsCard) *outIsCard = TRUE;
                }
            }
            if (txt) GlobalUnlock(hMem);
        }
    }

    CloseClipboard();
    return result;
}

GpBitmap *Img_LoadFromFile(const wchar_t *path) {
    if (!path || !path[0]) return NULL;
    GpBitmap *tmp = NULL;
    if (GdipCreateBitmapFromFile(path, &tmp) != Ok || !tmp) return NULL;

    UINT w = 0, h = 0;
    GdipGetImageWidth((GpImage *)tmp, &w);
    GdipGetImageHeight((GpImage *)tmp, &h);
    GpBitmap *cloned = NULL;
    if (w > 0 && h > 0) {
        GdipCloneBitmapAreaI(0, 0, (INT)w, (INT)h, PixelFormat32bppARGB, tmp, &cloned);
    }
    GdipDisposeImage((GpImage *)tmp);
    return cloned;
}

BOOL Img_SaveToFile(GpBitmap *bmp, const wchar_t *path) {
    if (!bmp || !path || !path[0]) return FALSE;

    const wchar_t *ext = PathFindExtensionW(path);
    const wchar_t *mime = L"image/png";
    BOOL isJpeg = FALSE;
    if (ext) {
        if (_wcsicmp(ext, L".jpg") == 0 || _wcsicmp(ext, L".jpeg") == 0) {
            mime = L"image/jpeg";
            isJpeg = TRUE;
        } else if (_wcsicmp(ext, L".bmp") == 0) {
            mime = L"image/bmp";
        }
    }

    CLSID clsid;
    if (!GetEncoderClsid(mime, &clsid)) return FALSE;

    if (isJpeg) {
        /* GUID for EncoderQuality = {1D5BE4B5-FA4A-452D-9CDD-5DB35105E7EB} */
        static const GUID CLSID_EncoderQuality =
            {0x1D5BE4B5, 0xFA4A, 0x452D, {0x9C, 0xDD, 0x5D, 0xB3, 0x51, 0x05, 0xE7, 0xEB}};
        ULONG quality = 95;
        EncoderParameters params;
        params.Count = 1;
        params.Parameter[0].Guid           = CLSID_EncoderQuality;
        params.Parameter[0].Type           = EncoderParameterValueTypeLong;
        params.Parameter[0].NumberOfValues = 1;
        params.Parameter[0].Value          = &quality;
        return GdipSaveImageToFile((GpImage *)bmp, path, &clsid, &params) == Ok;
    }

    return GdipSaveImageToFile((GpImage *)bmp, path, &clsid, NULL) == Ok;
}

BOOL Img_SaveDialogAndExport(HWND owner, GpBitmap *bmp, wchar_t *inOutDir, size_t dirCch) {
    if (!bmp) return FALSE;

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t fileBuf[MAX_PATH];
    swprintf(fileBuf, MAX_PATH, L"EZscreenshot_%04d%02d%02d_%02d%02d%02d.png",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize     = sizeof(ofn);
    ofn.hwndOwner       = owner;
    ofn.lpstrFilter     = L"PNG 图像 (*.png)\0*.png\0JPEG 图像 (*.jpg;*.jpeg)\0*.jpg;*.jpeg\0BMP 位图 (*.bmp)\0*.bmp\0\0";
    ofn.lpstrFile       = fileBuf;
    ofn.nMaxFile        = MAX_PATH;
    ofn.lpstrDefExt     = L"png";
    ofn.lpstrInitialDir = (inOutDir && inOutDir[0]) ? inOutDir : NULL;
    ofn.Flags           = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&ofn)) return FALSE;

    BOOL ok = Img_SaveToFile(bmp, fileBuf);
    if (ok && inOutDir && dirCch > 0) {
        wcsncpy(inOutDir, fileBuf, dirCch - 1);
        inOutDir[dirCch - 1] = L'\0';
        PathRemoveFileSpecW(inOutDir);
    }
    return ok;
}

BOOL Img_OpenFileDialog(HWND owner, wchar_t *outPath, size_t pathCch) {
    if (!outPath || pathCch == 0) return FALSE;
    outPath[0] = L'\0';

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = L"图像文件 (*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.ico)\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.ico\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile   = outPath;
    ofn.nMaxFile    = (DWORD)pathCch;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    return GetOpenFileNameW(&ofn);
}
