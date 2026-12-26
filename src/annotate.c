/**
 * @file annotate.c
 * @brief 矢量图形标注绘制、网格去重涂抹/框选马赛克与撤销重做历史管理。
 */

#include "annotate.h"
#include "image_io.h"
#include <math.h>
#include <string.h>

void Annot_InitList(AnnotationList *list) {
    if (!list) return;
    ZeroMemory(list, sizeof(*list));
    list->nextStepNumber = 1;
}

void Annot_FreeItem(AnnotationItem *item) {
    if (!item) return;
    free(item->points);
    free(item->text);
    item->points = NULL;
    item->text = NULL;
    item->pointCount = 0;
    item->pointCap = 0;
}

void Annot_ClearList(AnnotationList *list) {
    if (!list) return;
    for (size_t i = 0; i < list->maxCount; i++) {
        Annot_FreeItem(&list->items[i]);
    }
    list->count = 0;
    list->maxCount = 0;
    list->nextStepNumber = 1;
}

void Annot_FreeList(AnnotationList *list) {
    if (!list) return;
    Annot_ClearList(list);
    free(list->items);
    ZeroMemory(list, sizeof(*list));
}

int Annot_GetNextStepNumber(const AnnotationList *list) {
    if (!list) return 1;
    int maxStep = 0;
    for (size_t i = 0; i < list->count; i++) {
        if (list->items[i].tool == TOOL_STEP && list->items[i].stepNumber > maxStep) {
            maxStep = list->items[i].stepNumber;
        }
    }
    return maxStep + 1;
}

BOOL Annot_PushItem(AnnotationList *list, const AnnotationItem *item) {
    if (!list || !item) return FALSE;

    /* Discard redo tail */
    for (size_t i = list->count; i < list->maxCount; i++) {
        Annot_FreeItem(&list->items[i]);
    }
    list->maxCount = list->count;

    if (list->count >= list->capacity) {
        size_t newCap = (list->capacity == 0) ? 16 : (list->capacity * 2);
        AnnotationItem *next = (AnnotationItem *)realloc(list->items, newCap * sizeof(AnnotationItem));
        if (!next) return FALSE;
        list->items = next;
        list->capacity = newCap;
    }

    AnnotationItem copy = *item;
    copy.points = NULL;
    copy.pointCount = 0;
    copy.pointCap = 0;
    copy.text = NULL;

    if (item->points && item->pointCount > 0) {
        copy.points = (AnnotPoint *)malloc(item->pointCount * sizeof(AnnotPoint));
        if (!copy.points) return FALSE;
        memcpy(copy.points, item->points, item->pointCount * sizeof(AnnotPoint));
        copy.pointCount = item->pointCount;
        copy.pointCap = item->pointCount;
    }

    if (item->text) {
        size_t len = wcslen(item->text) + 1;
        copy.text = (wchar_t *)malloc(len * sizeof(wchar_t));
        if (!copy.text) {
            free(copy.points);
            return FALSE;
        }
        memcpy(copy.text, item->text, len * sizeof(wchar_t));
    }

    list->items[list->count++] = copy;
    list->maxCount = list->count;
    list->nextStepNumber = Annot_GetNextStepNumber(list);
    return TRUE;
}

BOOL Annot_AppendPoint(AnnotationItem *item, float x, float y) {
    if (!item) return FALSE;
    if (item->pointCount > 0) {
        AnnotPoint prev = item->points[item->pointCount - 1];
        float dx = x - prev.x;
        float dy = y - prev.y;
        if (dx * dx + dy * dy < 2.25f) {
            return TRUE; /* Skip redundant sub-1.5px point */
        }
    }
    if (item->pointCount >= item->pointCap) {
        size_t newCap = (item->pointCap == 0) ? 64 : (item->pointCap * 2);
        AnnotPoint *next = (AnnotPoint *)realloc(item->points, newCap * sizeof(AnnotPoint));
        if (!next) return FALSE;
        item->points = next;
        item->pointCap = newCap;
    }
    item->points[item->pointCount].x = x;
    item->points[item->pointCount].y = y;
    item->pointCount++;
    return TRUE;
}

BOOL Annot_CanUndo(const AnnotationList *list) {
    return list && list->count > 0;
}

BOOL Annot_CanRedo(const AnnotationList *list) {
    return list && list->count < list->maxCount;
}

BOOL Annot_Undo(AnnotationList *list) {
    if (!Annot_CanUndo(list)) return FALSE;
    list->count--;
    list->nextStepNumber = Annot_GetNextStepNumber(list);
    return TRUE;
}

BOOL Annot_Redo(AnnotationList *list) {
    if (!Annot_CanRedo(list)) return FALSE;
    list->count++;
    list->nextStepNumber = Annot_GetNextStepNumber(list);
    return TRUE;
}

/** @brief 从 (x0, y0) 到 (x1, y1) 绘制实心渐变收窄箭头多边形。 */
static void DrawTaperedArrow(GpGraphics *gfx, ARGB color, float strokeW,
                             float x0, float y0, float x1, float y1) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = hypotf(dx, dy);
    if (len < 2.0f) return;

    float ux = dx / len;
    float uy = dy / len;
    float nx = -uy;
    float ny = ux;

    float headLen = len * 0.35f;
    float minHead = strokeW * 3.2f;
    float maxHead = strokeW * 5.5f;
    if (headLen < minHead) headLen = minHead;
    if (headLen > maxHead) headLen = maxHead;
    if (headLen > len * 0.85f) headLen = len * 0.85f;

    float headHalfW = headLen * 0.46f;
    float neckHalfW = strokeW * 0.65f;
    float tailHalfW = strokeW * 0.22f;

    float bx = x1 - ux * headLen;
    float by = y1 - uy * headLen;
    float ix = x1 - ux * (headLen * 0.78f);
    float iy = y1 - uy * (headLen * 0.78f);

    PointF pts[7] = {
        {x0 + nx * tailHalfW, y0 + ny * tailHalfW},
        {ix + nx * neckHalfW, iy + ny * neckHalfW},
        {bx + nx * headHalfW, by + ny * headHalfW},
        {x1, y1},
        {bx - nx * headHalfW, by - ny * headHalfW},
        {ix - nx * neckHalfW, iy - ny * neckHalfW},
        {x0 - nx * tailHalfW, y0 - ny * tailHalfW}
    };

    GpSolidFill *brush = NULL;
    if (GdipCreateSolidFill(color, &brush) == Ok && brush) {
        GdipFillPolygon(gfx, (GpBrush *)brush, pts, 7, FillModeAlternate);
        GdipDeleteBrush((GpBrush *)brush);
    }
}

void Annot_RenderItem(GpGraphics *gfx, uint32_t *targetPixels, int stridePixels, int imgW, int imgH,
                      const AnnotationItem *item, int offsetX, int offsetY) {
    if (!gfx || !item) return;

    float ox = (float)offsetX;
    float oy = (float)offsetY;
    float x0 = item->x0 - ox;
    float y0 = item->y0 - oy;
    float x1 = item->x1 - ox;
    float y1 = item->y1 - oy;

    float rx = (x0 < x1) ? x0 : x1;
    float ry = (y0 < y1) ? y0 : y1;
    float rw = fabsf(x1 - x0);
    float rh = fabsf(y1 - y0);

    switch (item->tool) {
        case TOOL_RECT: {
            if (rw < 1.0f && rh < 1.0f) break;
            GpPen *pen = NULL;
            if (GdipCreatePen1(item->color, item->strokeWidth, UnitPixel, &pen) == Ok && pen) {
                GdipSetPenLineJoin(pen, LineJoinRound);
                GdipDrawRectangle(gfx, pen, rx, ry, rw, rh);
                GdipDeletePen(pen);
            }
            break;
        }
        case TOOL_ELLIPSE: {
            if (rw < 1.0f && rh < 1.0f) break;
            GpPen *pen = NULL;
            if (GdipCreatePen1(item->color, item->strokeWidth, UnitPixel, &pen) == Ok && pen) {
                GdipDrawEllipse(gfx, pen, rx, ry, rw, rh);
                GdipDeletePen(pen);
            }
            break;
        }
        case TOOL_ARROW: {
            DrawTaperedArrow(gfx, item->color, item->strokeWidth, x0, y0, x1, y1);
            break;
        }
        case TOOL_BRUSH:
        case TOOL_HIGHLIGHTER: {
            if (!item->points || item->pointCount == 0) break;
            ARGB strokeColor = item->color;
            float w = item->strokeWidth;
            if (item->tool == TOOL_HIGHLIGHTER) {
                strokeColor = (item->color & 0x00FFFFFFu) | 0x66000000u;
                w = item->strokeWidth * 3.4f;
            }
            if (item->pointCount == 1) {
                GpSolidFill *dot = NULL;
                if (GdipCreateSolidFill(strokeColor, &dot) == Ok && dot) {
                    GdipFillEllipse(gfx, (GpBrush *)dot,
                                    item->points[0].x - ox - w * 0.5f,
                                    item->points[0].y - oy - w * 0.5f, w, w);
                    GdipDeleteBrush((GpBrush *)dot);
                }
                break;
            }

            PointF *pts = (PointF *)malloc(item->pointCount * sizeof(PointF));
            if (!pts) break;
            for (size_t i = 0; i < item->pointCount; i++) {
                pts[i].X = item->points[i].x - ox;
                pts[i].Y = item->points[i].y - oy;
            }

            GpPen *pen = NULL;
            if (GdipCreatePen1(strokeColor, w, UnitPixel, &pen) == Ok && pen) {
                GdipSetPenStartCap(pen, LineCapRound);
                GdipSetPenEndCap(pen, LineCapRound);
                GdipSetPenLineJoin(pen, LineJoinRound);
                if (item->pointCount >= 3) {
                    GdipDrawCurve2(gfx, pen, pts, (INT)item->pointCount, 0.35f);
                } else {
                    GdipDrawLines(gfx, pen, pts, (INT)item->pointCount);
                }
                GdipDeletePen(pen);
            }
            free(pts);
            break;
        }
        case TOOL_MOSAIC: {
            if (!targetPixels || imgW <= 0 || imgH <= 0) break;
            int blockSize = (int)(item->strokeWidth * 2.2f + 4.0f);
            if (blockSize < 6) blockSize = 6;
            GdipFlush(gfx, FlushIntentionSync);

            if (item->points && item->pointCount > 0) {
                /* Brush mosaic: track visited grid cells so overlapping strokes don't double-average */
                int gridW = (imgW + blockSize - 1) / blockSize;
                int gridH = (imgH + blockSize - 1) / blockSize;
                uint8_t *done = (uint8_t *)calloc((size_t)gridW * (size_t)gridH, 1);
                if (!done) break;

                float radius = item->strokeWidth * 2.2f + 8.0f;
                int radCells = (int)ceilf(radius / (float)blockSize);

                for (size_t i = 0; i < item->pointCount; i++) {
                    float ax = item->points[i].x - ox;
                    float ay = item->points[i].y - oy;
                    float bx = ax, by = ay;
                    if (i > 0) {
                        ax = item->points[i - 1].x - ox;
                        ay = item->points[i - 1].y - oy;
                    }
                    float dist = hypotf(bx - ax, by - ay);
                    int steps = (int)ceilf(dist / ((float)blockSize * 0.5f));
                    if (steps < 1) steps = 1;

                    for (int s = 0; s <= steps; s++) {
                        float t = (steps == 0) ? 0.0f : ((float)s / (float)steps);
                        float px = ax + (bx - ax) * t;
                        float py = ay + (by - ay) * t;
                        int cxCell = (int)floorf(px / (float)blockSize);
                        int cyCell = (int)floorf(py / (float)blockSize);

                        for (int gy = cyCell - radCells; gy <= cyCell + radCells; gy++) {
                            if (gy < 0 || gy >= gridH) continue;
                            for (int gx = cxCell - radCells; gx <= cxCell + radCells; gx++) {
                                if (gx < 0 || gx >= gridW) continue;
                                float cellCx = ((float)gx + 0.5f) * (float)blockSize;
                                float cellCy = ((float)gy + 0.5f) * (float)blockSize;
                                float ddx = cellCx - px;
                                float ddy = cellCy - py;
                                if (ddx * ddx + ddy * ddy > radius * radius) continue;
                                size_t cellIdx = (size_t)gy * (size_t)gridW + (size_t)gx;
                                if (done[cellIdx]) continue;
                                done[cellIdx] = 1;

                                RECT cellRect = {
                                    gx * blockSize, gy * blockSize,
                                    (gx + 1) * blockSize, (gy + 1) * blockSize
                                };
                                Img_ApplyMosaicToBuffer(targetPixels, stridePixels, imgW, imgH,
                                                        cellRect, blockSize);
                            }
                        }
                    }
                }
                free(done);
            } else {
                RECT r;
                r.left   = (LONG)floorf(rx);
                r.top    = (LONG)floorf(ry);
                r.right  = (LONG)ceilf(rx + rw);
                r.bottom = (LONG)ceilf(ry + rh);
                if (r.right <= r.left || r.bottom <= r.top) break;
                Img_ApplyMosaicToBuffer(targetPixels, stridePixels, imgW, imgH, r, blockSize);
            }
            break;
        }
        case TOOL_TEXT: {
            if (!item->text || !item->text[0]) break;
            float fs = (item->fontSize > 8.0f) ? item->fontSize : 18.0f;
            GpFontFamily *ff = NULL;
            GpFont *font = NULL;
            GpStringFormat *sf = NULL;
            if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
                GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
            }
            if (ff) {
                GdipCreateFont(ff, fs, FontStyleBold, UnitPixel, &font);
            }
            GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
            if (font && sf) {
                GpSolidFill *shadowBrush = NULL;
                GpSolidFill *textBrush = NULL;
                ARGB shadowCol = ((item->color & 0x00FFFFFFu) == 0x00000000u) ? 0xAAFFFFFFu : 0x88000000u;
                GdipCreateSolidFill(shadowCol, &shadowBrush);
                GdipCreateSolidFill(item->color, &textBrush);

                RectF rShadow = {x0 + 1.2f, y0 + 1.2f, 2400.0f, 1200.0f};
                RectF rMain   = {x0, y0, 2400.0f, 1200.0f};
                if (shadowBrush) {
                    GdipDrawString(gfx, item->text, -1, font, &rShadow, sf, (GpBrush *)shadowBrush);
                    GdipDeleteBrush((GpBrush *)shadowBrush);
                }
                if (textBrush) {
                    GdipDrawString(gfx, item->text, -1, font, &rMain, sf, (GpBrush *)textBrush);
                    GdipDeleteBrush((GpBrush *)textBrush);
                }
            }
            if (sf) GdipDeleteStringFormat(sf);
            if (font) GdipDeleteFont(font);
            if (ff) GdipDeleteFontFamily(ff);
            break;
        }
        case TOOL_STEP: {
            float radius = (item->fontSize > 8.0f) ? item->fontSize : 14.0f;
            GpSolidFill *bgBrush = NULL;
            GpPen *ringPen = NULL;
            GdipCreateSolidFill(item->color, &bgBrush);
            GdipCreatePen1(0xFFFFFFFFu, 1.8f, UnitPixel, &ringPen);
            if (bgBrush) {
                GdipFillEllipse(gfx, (GpBrush *)bgBrush, x0 - radius, y0 - radius, radius * 2.0f, radius * 2.0f);
                GdipDeleteBrush((GpBrush *)bgBrush);
            }
            if (ringPen) {
                GdipDrawEllipse(gfx, ringPen, x0 - radius, y0 - radius, radius * 2.0f, radius * 2.0f);
                GdipDeletePen(ringPen);
            }

            wchar_t numBuf[16];
            swprintf(numBuf, 16, L"%d", item->stepNumber);

            GpFontFamily *ff = NULL;
            GpFont *font = NULL;
            GpStringFormat *sf = NULL;
            if (GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff) != Ok) {
                GdipCreateFontFamilyFromName(L"Arial", NULL, &ff);
            }
            if (ff) {
                GdipCreateFont(ff, radius * 1.15f, FontStyleBold, UnitPixel, &font);
            }
            GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
            if (sf) {
                GdipSetStringFormatAlign(sf, StringAlignmentCenter);
                GdipSetStringFormatLineAlign(sf, StringAlignmentCenter);
            }
            /* Pick contrasting text color against fill luminance */
            uint32_t cr = (item->color >> 16) & 0xFFu;
            uint32_t cg = (item->color >> 8) & 0xFFu;
            uint32_t cb = item->color & 0xFFu;
            uint32_t lum = (cr * 299u + cg * 587u + cb * 114u) / 1000u;
            ARGB numColor = (lum > 185u) ? 0xFF1A1D24u : 0xFFFFFFFFu;
            GpSolidFill *txtBrush = NULL;
            GdipCreateSolidFill(numColor, &txtBrush);
            if (font && sf && txtBrush) {
                RectF rNum = {x0 - radius, y0 - radius + 0.5f, radius * 2.0f, radius * 2.0f};
                GdipDrawString(gfx, numBuf, -1, font, &rNum, sf, (GpBrush *)txtBrush);
            }
            if (txtBrush) GdipDeleteBrush((GpBrush *)txtBrush);
            if (sf) GdipDeleteStringFormat(sf);
            if (font) GdipDeleteFont(font);
            if (ff) GdipDeleteFontFamily(ff);
            break;
        }
        default:
            break;
    }
}

void Annot_RenderRegionToDIB32(int srcW, int srcH, const uint32_t *srcPixels,
                               RECT cropRect, const AnnotationList *list,
                               const AnnotationItem *draftItem,
                               uint32_t *targetPixels, int targetStridePixels) {
    if (!srcPixels || !targetPixels || srcW <= 0 || srcH <= 0) return;

    int x0 = (cropRect.left < 0) ? 0 : cropRect.left;
    int y0 = (cropRect.top < 0) ? 0 : cropRect.top;
    int x1 = (cropRect.right > srcW) ? srcW : cropRect.right;
    int y1 = (cropRect.bottom > srcH) ? srcH : cropRect.bottom;
    int cw = x1 - x0;
    int ch = y1 - y0;
    if (cw <= 0 || ch <= 0 || targetStridePixels < cw) return;

    /* Copy underlying source pixels */
    size_t rowBytes = (size_t)cw * 4;
    for (int y = 0; y < ch; y++) {
        const uint32_t *srow = srcPixels + (size_t)(y0 + y) * (size_t)srcW + x0;
        uint32_t *drow = targetPixels + (size_t)y * (size_t)targetStridePixels;
        memcpy(drow, srow, rowBytes);
    }

    GpBitmap *wrapBmp = NULL;
    if (GdipCreateBitmapFromScan0(cw, ch, targetStridePixels * 4, PixelFormat32bppARGB,
                                  (BYTE *)targetPixels, &wrapBmp) != Ok || !wrapBmp) {
        return;
    }

    GpGraphics *gfx = NULL;
    if (GdipGetImageGraphicsContext((GpImage *)wrapBmp, &gfx) == Ok && gfx) {
        GdipSetSmoothingMode(gfx, SmoothingModeAntiAlias);
        GdipSetTextRenderingHint(gfx, TextRenderingHintAntiAliasGridFit);

        if (list) {
            for (size_t i = 0; i < list->count; i++) {
                Annot_RenderItem(gfx, targetPixels, targetStridePixels, cw, ch,
                                 &list->items[i], x0, y0);
            }
        }
        if (draftItem && draftItem->tool != TOOL_NONE) {
            Annot_RenderItem(gfx, targetPixels, targetStridePixels, cw, ch,
                             draftItem, x0, y0);
        }
        GdipFlush(gfx, FlushIntentionSync);
        GdipDeleteGraphics(gfx);
    }
    GdipDisposeImage((GpImage *)wrapBmp);
}

GpBitmap *Annot_RenderRegionToGpBitmap(int srcW, int srcH, const uint32_t *srcPixels,
                                       RECT cropRect, const AnnotationList *list,
                                       const AnnotationItem *draftItem) {
    if (!srcPixels || srcW <= 0 || srcH <= 0) return NULL;
    int x0 = (cropRect.left < 0) ? 0 : cropRect.left;
    int y0 = (cropRect.top < 0) ? 0 : cropRect.top;
    int x1 = (cropRect.right > srcW) ? srcW : cropRect.right;
    int y1 = (cropRect.bottom > srcH) ? srcH : cropRect.bottom;
    int cw = x1 - x0;
    int ch = y1 - y0;
    if (cw <= 0 || ch <= 0) return NULL;

    uint32_t *buf = (uint32_t *)malloc((size_t)cw * (size_t)ch * 4);
    if (!buf) return NULL;

    Annot_RenderRegionToDIB32(srcW, srcH, srcPixels, cropRect, list, draftItem, buf, cw);
    GpBitmap *result = Img_CreateGpBitmapFromDIB32(cw, ch, buf);
    free(buf);
    return result;
}
