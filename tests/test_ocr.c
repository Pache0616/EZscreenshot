/**
 * @file test_ocr.c
 * @brief 离线 PP-OCRv5_mobile 按需懒加载推理与空闲工作集内存压缩集成测试。
 */

#include "../src/app.h"
#include "../src/ocr.h"
#include "../src/image_io.h"
#include <assert.h>
#include <stdio.h>
#include <wchar.h>

static AppConfig g_testCfg;
AppConfig *App_GetConfig(void) { return &g_testCfg; }
float App_GetDpiScaleForPoint(POINT pt) { (void)pt; return 1.0f; }

static GpBitmap *RenderSampleTextImage(void) {
    int w = 680, h = 240;
    GpBitmap *bmp = NULL;
    assert(GdipCreateBitmapFromScan0(w, h, 0, PixelFormat32bppARGB, NULL, &bmp) == Ok);
    GpGraphics *gfx = NULL;
    assert(GdipGetImageGraphicsContext((GpImage *)bmp, &gfx) == Ok);
    GdipSetTextRenderingHint(gfx, TextRenderingHintAntiAliasGridFit);
    GdipGraphicsClear(gfx, 0xFFF7F9FCu);

    GpFontFamily *ff = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &ff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &ff);
    }
    GpFont *font = NULL;
    GdipCreateFont(ff, 26.0f, FontStyleRegular, UnitPixel, &font);
    GpStringFormat *sf = NULL;
    GdipCreateStringFormat(0, LANG_NEUTRAL, &sf);
    GpSolidFill *br = NULL;
    GdipCreateSolidFill(0xFF1A1D24u, &br);

    RectF r1 = {24.0f, 24.0f, 620.0f, 44.0f};
    RectF r2 = {24.0f, 84.0f, 620.0f, 44.0f};
    RectF r3 = {24.0f, 144.0f, 620.0f, 44.0f};
    GdipDrawString(gfx, L"EZscreenshot 低占用截图与 OCR 识别测试", -1, font, &r1, sf, (GpBrush *)br);
    GdipDrawString(gfx, L"Hello World 2026! PP-OCRv5_mobile", -1, font, &r2, sf, (GpBrush *)br);
    GdipDrawString(gfx, L"价格: ¥128.50 / RGB(0, 168, 255)", -1, font, &r3, sf, (GpBrush *)br);

    GdipDeleteBrush((GpBrush *)br);
    GdipDeleteStringFormat(sf);
    GdipDeleteFont(font);
    GdipDeleteFontFamily(ff);
    GdipFlush(gfx, FlushIntentionSync);
    GdipDeleteGraphics(gfx);
    return bmp;
}

int wmain(void) {
    ULONG_PTR token = 0;
    GdiplusStartupInput in = {1, NULL, FALSE, FALSE};
    assert(GdiplusStartup(&token, &in, NULL) == Ok);
    Ocr_Init();

    assert(Ocr_ModelsExist());
    size_t wsIdle = Ocr_GetWorkingSetKB();
    printf("WorkingSet before OCR load: %zu KB\n", wsIdle);
    assert(!Ocr_IsLoaded());

    GpBitmap *img = RenderSampleTextImage();
    OcrResult res;
    BOOL ok = Ocr_RecognizeGpBitmap(img, &res);
    if (!ok) {
        wprintf(L"OCR failed: %s\n", res.errorMsg);
    }
    assert(ok);
    assert(Ocr_IsLoaded());
    size_t wsLoaded = Ocr_GetWorkingSetKB();
    printf("OCR done in %.1f ms | boxes=%zu | WorkingSet loaded: %zu KB\n",
           res.elapsedMs, res.boxCount, wsLoaded);
    for (size_t i = 0; i < res.boxCount; i++) {
        wprintf(L"  Box[%zu] (%ld,%ld-%ld,%ld) score=%.2f: %ls\n",
                i, res.boxes[i].rect.left, res.boxes[i].rect.top,
                res.boxes[i].rect.right, res.boxes[i].rect.bottom,
                res.boxes[i].score, res.boxes[i].text);
    }
    wprintf(L"FullText:\n%ls\n", res.fullText ? res.fullText : L"(null)");

    assert(res.fullText != NULL);
    /* Verify exact Unicode Chinese + symbol strings via UTF-8 conversion */
    char utf8[2048] = {0};
    WideCharToMultiByte(CP_UTF8, 0, res.fullText, -1, utf8, sizeof(utf8), NULL, NULL);
    SetConsoleOutputCP(CP_UTF8);
    printf("FullText (UTF-8):\n%s\n", utf8);

    assert(wcsstr(res.fullText, L"EZscreenshot") != NULL);
    assert(wcsstr(res.fullText, L"低占用截图与") != NULL);
    assert(wcsstr(res.fullText, L"识别测试") != NULL);
    assert(wcsstr(res.fullText, L"Hello World 2026! PP-OCRv5_mobile") != NULL);
    assert(wcsstr(res.fullText, L"价格") != NULL);
    assert(wcsstr(res.fullText, L"128.50") != NULL);
    assert(wcsstr(res.fullText, L"RGB(0, 168, 255)") != NULL);

    /* Measure warm second inference time */
    OcrResult res2;
    assert(Ocr_RecognizeGpBitmap(img, &res2));
    printf("Warm 2nd OCR elapsed: %.1f ms | boxes=%zu\n", res2.elapsedMs, res2.boxCount);
    Ocr_FreeResult(&res2);

    Ocr_FreeResult(&res);
    GdipDisposeImage((GpImage *)img);

    Ocr_UnloadModels();
    assert(!Ocr_IsLoaded());
    size_t wsUnloaded = Ocr_GetWorkingSetKB();
    printf("WorkingSet after Ocr_UnloadModels + trim: %zu KB\n", wsUnloaded);

    /* Test dark-mode white-on-dark UI screenshot + clean reload after unload */
    int dw = 480, dh = 100;
    GpBitmap *darkBmp = NULL;
    assert(GdipCreateBitmapFromScan0(dw, dh, 0, PixelFormat32bppARGB, NULL, &darkBmp) == Ok);
    GpGraphics *dgfx = NULL;
    assert(GdipGetImageGraphicsContext((GpImage *)darkBmp, &dgfx) == Ok);
    GdipSetTextRenderingHint(dgfx, TextRenderingHintAntiAliasGridFit);
    GdipGraphicsClear(dgfx, 0xFF1E222Au);
    GpFontFamily *dff = NULL;
    if (GdipCreateFontFamilyFromName(L"Microsoft YaHei UI", NULL, &dff) != Ok) {
        GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &dff);
    }
    GpFont *dfont = NULL;
    GdipCreateFont(dff, 22.0f, FontStyleRegular, UnitPixel, &dfont);
    GpStringFormat *dsf = NULL;
    GdipCreateStringFormat(0, LANG_NEUTRAL, &dsf);
    GpSolidFill *dbr = NULL;
    GdipCreateSolidFill(0xFFF3F6FCu, &dbr);
    RectF dr = {20.0f, 30.0f, 440.0f, 40.0f};
    GdipDrawString(dgfx, L"DarkMode 暗黑模式文字识别 100%", -1, dfont, &dr, dsf, (GpBrush *)dbr);
    GdipDeleteBrush((GpBrush *)dbr);
    GdipDeleteStringFormat(dsf);
    GdipDeleteFont(dfont);
    GdipDeleteFontFamily(dff);
    GdipFlush(dgfx, FlushIntentionSync);
    GdipDeleteGraphics(dgfx);

    OcrResult resDark;
    assert(Ocr_RecognizeGpBitmap(darkBmp, &resDark));
    char utf8Dark[512] = {0};
    WideCharToMultiByte(CP_UTF8, 0, resDark.fullText, -1, utf8Dark, sizeof(utf8Dark), NULL, NULL);
    printf("DarkMode OCR (reloaded): %s\n", utf8Dark);
    assert(wcsstr(resDark.fullText, L"DarkMode") != NULL);
    assert(wcsstr(resDark.fullText, L"暗黑模式") != NULL);
    assert(wcsstr(resDark.fullText, L"100%") != NULL);
    Ocr_FreeResult(&resDark);
    GdipDisposeImage((GpImage *)darkBmp);

    Ocr_UnloadModels();
    Ocr_Shutdown();
    GdiplusShutdown(token);
    printf("[PASS] test_ocr completed!\n");
    return 0;
}
