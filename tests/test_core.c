/**
 * @file test_core.c
 * @brief 色值解析、马赛克、卡片渲染、标注与截屏交互生命周期自动化测试。
 */

#include "../src/app.h"
#include "../src/annotate.h"
#include "../src/capture.h"
#include "../src/image_io.h"
#include "../src/ocr.h"
#include "../src/pin_ui.h"
#include "../src/snip_ui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Stub app/pin/ocr helpers for headless unit tests */
static AppConfig g_testCfg = { .autoDetectWindows = TRUE };
AppConfig *App_GetConfig(void) { return &g_testCfg; }
void App_SaveConfig(void) {}
HINSTANCE App_GetInstance(void) { return GetModuleHandleW(NULL); }
HWND App_GetMainHwnd(void) { return NULL; }
void App_ShowTrayBalloon(const wchar_t *title, const wchar_t *msg) { (void)title; (void)msg; }
float App_GetDpiScaleForPoint(POINT pt) { (void)pt; return 1.0f; }
HWND Pin_CreateFromGpBitmap(GpBitmap *bmp, int sx, int sy, BOOL own) {
    (void)sx; (void)sy;
    if (own && bmp) GdipDisposeImage((GpImage *)bmp);
    return NULL;
}
void Ocr_RecognizeAndShowAsync(HWND owner, GpBitmap *bmp, POINT anchor, BOOL own) {
    (void)owner; (void)anchor;
    if (own && bmp) GdipDisposeImage((GpImage *)bmp);
}
void Ocr_TrimProcessMemory(void) {}

static void TestColorParsing(void) {
    uint8_t a = 0, r = 0, g = 0, b = 0;

    assert(Img_ParseColorString(L"#F60", &a, &r, &g, &b));
    assert(a == 255 && r == 255 && g == 102 && b == 0);

    assert(Img_ParseColorString(L"  #1a2B3c  ", &a, &r, &g, &b));
    assert(a == 255 && r == 0x1a && g == 0x2B && b == 0x3c);

    assert(Img_ParseColorString(L"#80FF00AA", &a, &r, &g, &b));
    assert(a == 0x80 && r == 0xFF && g == 0x00 && b == 0xAA);

    assert(Img_ParseColorString(L"rgb(12, 34, 56)", &a, &r, &g, &b));
    assert(a == 255 && r == 12 && g == 34 && b == 56);

    assert(Img_ParseColorString(L"rgba(10, 20, 30, 0.5)", &a, &r, &g, &b));
    assert(a == 128 && r == 10 && g == 20 && b == 30);

    assert(!Img_ParseColorString(L"#12345", &a, &r, &g, &b));
    assert(!Img_ParseColorString(L"rgb(300, 0, 0)", &a, &r, &g, &b));
    assert(!Img_ParseColorString(L"not a color", &a, &r, &g, &b));
    printf("[PASS] TestColorParsing\n");
}

static void TestMosaicAndCrop(void) {
    const int W = 8, H = 8;
    uint32_t buf[64];
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            /* Alternate black and white pixels inside [0..4, 0..4] */
            uint32_t c = ((x + y) % 2 == 0) ? 0xFFFFFFFFu : 0xFF000000u;
            buf[y * W + x] = c;
        }
    }

    RECT mr = {0, 0, 4, 4};
    Img_ApplyMosaicToBuffer(buf, W, W, H, mr, 4);
    /* Average of equal 0xFF and 0x00 bytes is 0x7F (127) */
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            uint32_t px = buf[y * W + x];
            uint8_t b = (uint8_t)(px & 0xFFu);
            uint8_t g = (uint8_t)((px >> 8) & 0xFFu);
            uint8_t r = (uint8_t)((px >> 16) & 0xFFu);
            uint8_t a = (uint8_t)((px >> 24) & 0xFFu);
            assert(a == 255 && r == 127 && g == 127 && b == 127);
        }
    }

    RECT crop = {2, 2, 6, 6};
    GpBitmap *cropped = Img_CloneCropDIB32(W, H, buf, crop);
    assert(cropped != NULL);
    UINT cw = 0, ch = 0;
    GdipGetImageWidth((GpImage *)cropped, &cw);
    GdipGetImageHeight((GpImage *)cropped, &ch);
    assert(cw == 4 && ch == 4);
    GdipDisposeImage((GpImage *)cropped);
    printf("[PASS] TestMosaicAndCrop\n");
}

static void TestCardsAndFileRoundTrip(void) {
    GpBitmap *colorCard = Img_CreateColorCardBitmap(255, 0, 168, 255, 1.0f);
    assert(colorCard != NULL);
    UINT w = 0, h = 0;
    GdipGetImageWidth((GpImage *)colorCard, &w);
    GdipGetImageHeight((GpImage *)colorCard, &h);
    assert(w == 220 && h == 110);

    wchar_t tmpDir[MAX_PATH], pngPath[MAX_PATH], jpgPath[MAX_PATH];
    GetTempPathW(MAX_PATH, tmpDir);
    swprintf(pngPath, MAX_PATH, L"%sezscreenshot_test_card.png", tmpDir);
    swprintf(jpgPath, MAX_PATH, L"%sezscreenshot_test_card.jpg", tmpDir);

    assert(Img_SaveToFile(colorCard, pngPath));
    assert(Img_SaveToFile(colorCard, jpgPath));
    GdipDisposeImage((GpImage *)colorCard);

    GpBitmap *loadedPng = Img_LoadFromFile(pngPath);
    assert(loadedPng != NULL);
    GdipGetImageWidth((GpImage *)loadedPng, &w);
    GdipGetImageHeight((GpImage *)loadedPng, &h);
    assert(w == 220 && h == 110);
    GdipDisposeImage((GpImage *)loadedPng);

    GpBitmap *textCard = Img_CreateTextCardBitmap(L"Hello EZscreenshot\n第二行测试中文文本", 1.25f);
    assert(textCard != NULL);
    GdipGetImageWidth((GpImage *)textCard, &w);
    GdipGetImageHeight((GpImage *)textCard, &h);
    assert(w > 80 && h > 40);
    GdipDisposeImage((GpImage *)textCard);

    DeleteFileW(pngPath);
    DeleteFileW(jpgPath);
    printf("[PASS] TestCardsAndFileRoundTrip\n");
}

static void TestAnnotationsAndUndoRedo(void) {
    AnnotationList list;
    Annot_InitList(&list);
    assert(!Annot_CanUndo(&list));
    assert(!Annot_CanRedo(&list));

    AnnotationItem r1;
    ZeroMemory(&r1, sizeof(r1));
    r1.tool = TOOL_RECT;
    r1.color = 0xFFFF0000u;
    r1.strokeWidth = 3.0f;
    r1.x0 = 10; r1.y0 = 10; r1.x1 = 50; r1.y1 = 50;
    assert(Annot_PushItem(&list, &r1));

    AnnotationItem s1;
    ZeroMemory(&s1, sizeof(s1));
    s1.tool = TOOL_STEP;
    s1.color = 0xFF00A8FFu;
    s1.fontSize = 14.0f;
    s1.x0 = 30; s1.y0 = 30;
    s1.stepNumber = list.nextStepNumber;
    assert(s1.stepNumber == 1);
    assert(Annot_PushItem(&list, &s1));
    assert(list.nextStepNumber == 2);

    AnnotationItem brush;
    ZeroMemory(&brush, sizeof(brush));
    brush.tool = TOOL_BRUSH;
    brush.color = 0xFF34C759u;
    brush.strokeWidth = 4.0f;
    assert(Annot_AppendPoint(&brush, 5.0f, 5.0f));
    assert(Annot_AppendPoint(&brush, 5.5f, 5.5f)); /* Should be skipped (< 1.5px) */
    assert(brush.pointCount == 1);
    assert(Annot_AppendPoint(&brush, 20.0f, 20.0f));
    assert(brush.pointCount == 2);
    assert(Annot_PushItem(&list, &brush));
    Annot_FreeItem(&brush);

    assert(list.count == 3);
    assert(Annot_Undo(&list));
    assert(list.count == 2);
    assert(Annot_Undo(&list));
    assert(list.count == 1);
    assert(list.nextStepNumber == 1);
    assert(Annot_Redo(&list));
    assert(list.count == 2);
    assert(list.nextStepNumber == 2);

    /* Add remaining tool types: Ellipse, Arrow, Highlighter, Mosaic, Text */
    AnnotationItem ell = {.tool = TOOL_ELLIPSE, .color = 0xFFFFCC00u, .strokeWidth = 3.0f,
                          .x0 = 40, .y0 = 10, .x1 = 75, .y1 = 45};
    AnnotationItem arr = {.tool = TOOL_ARROW, .color = 0xFFFF3B30u, .strokeWidth = 4.0f,
                          .x0 = 5, .y0 = 70, .x1 = 70, .y1 = 60};
    AnnotationItem mos = {.tool = TOOL_MOSAIC, .strokeWidth = 4.0f,
                          .x0 = 0, .y0 = 0, .x1 = 20, .y1 = 20};
    AnnotationItem txt = {.tool = TOOL_TEXT, .color = 0xFFFFFFFFu, .fontSize = 14.0f,
                          .x0 = 12, .y0 = 52, .text = L"OK"};
    AnnotationItem hl;
    ZeroMemory(&hl, sizeof(hl));
    hl.tool = TOOL_HIGHLIGHTER;
    hl.color = 0xFFFFCC00u;
    hl.strokeWidth = 3.0f;
    assert(Annot_AppendPoint(&hl, 10.0f, 65.0f));
    assert(Annot_AppendPoint(&hl, 50.0f, 65.0f));

    AnnotationItem mosBrush;
    ZeroMemory(&mosBrush, sizeof(mosBrush));
    mosBrush.tool = TOOL_MOSAIC;
    mosBrush.strokeWidth = 4.0f;
    assert(Annot_AppendPoint(&mosBrush, 50.0f, 50.0f));
    assert(Annot_AppendPoint(&mosBrush, 68.0f, 50.0f));

    assert(Annot_PushItem(&list, &ell));
    assert(Annot_PushItem(&list, &arr));
    assert(Annot_PushItem(&list, &mos));
    assert(Annot_PushItem(&list, &mosBrush));
    assert(Annot_PushItem(&list, &txt));
    assert(Annot_PushItem(&list, &hl));
    Annot_FreeItem(&mosBrush);
    Annot_FreeItem(&hl);

    /* Render onto a striped canvas and check pixels modified */
    const int W = 80, H = 80;
    uint32_t *src = (uint32_t *)malloc((size_t)W * (size_t)H * 4);
    assert(src != NULL);
    for (int i = 0; i < W * H; i++) src[i] = (i % 2 == 0) ? 0xFF202020u : 0xFF303030u;

    RECT crop = {0, 0, W, H};
    GpBitmap *out = Annot_RenderRegionToGpBitmap(W, H, src, crop, &list, NULL);
    assert(out != NULL);
    ARGB centerPx = 0;
    GdipBitmapGetPixel(out, 30, 30, &centerPx);
    assert(centerPx != 0xFF202020u && centerPx != 0xFF303030u); /* Step badge drew over center */
    ARGB mosBrushPx = 0;
    GdipBitmapGetPixel(out, 55, 50, &mosBrushPx);
    assert(mosBrushPx != 0xFF202020u && mosBrushPx != 0xFF303030u); /* Brush mosaic averaged stripes */

    GdipDisposeImage((GpImage *)out);
    free(src);
    Annot_FreeList(&list);
    printf("[PASS] TestAnnotationsAndUndoRedo\n");
}

static void TestScreenCaptureAndWindowDetect(void) {
    wchar_t deskName[128] = {0};
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                              deskName, sizeof(deskName), NULL);

    CapturedScreen screen;
    BOOL capOk = Capture_VirtualScreen(&screen);
    if (_wcsicmp(deskName, L"Default") == 0) {
        assert(capOk);
        assert(screen.width > 0 && screen.height > 0);
        assert(screen.hBitmap != NULL && screen.pixels != NULL);
        assert((screen.pixels[0] & 0xFF000000u) == 0xFF000000u);
        printf("[PASS] Capture_VirtualScreen (%dx%d)\n", screen.width, screen.height);
        Capture_FreeScreen(&screen);
    } else {
        if (capOk) {
            assert(screen.width > 0 && screen.height > 0);
            Capture_FreeScreen(&screen);
            printf("[PASS] Capture_VirtualScreen (%dx%d)\n", screen.width, screen.height);
        } else {
            wprintf(L"[INFO] Capture_VirtualScreen blocked on isolated desktop '%s' (expected in sandbox)\n",
                    deskName);
        }
    }

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    RECT vBounds = {vx, vy, vx + vw, vy + vh};

    /* Create a real top-level test window + child button to verify Capture_EnumWindows & HitTest */
    HWND hTestWnd = CreateWindowExW(0, L"STATIC", L"EZscreenshotHitTest",
                                    WS_POPUP | WS_VISIBLE,
                                    vx + 40, vy + 40, 260, 180,
                                    NULL, NULL, GetModuleHandleW(NULL), NULL);
    HWND hChild = NULL;
    if (hTestWnd) {
        hChild = CreateWindowExW(0, L"BUTTON", L"Btn",
                                 WS_CHILD | WS_VISIBLE,
                                 20, 20, 100, 40,
                                 hTestWnd, NULL, GetModuleHandleW(NULL), NULL);
    }

    WindowTree tree;
    Capture_EnumWindows(&tree, &vBounds);

    POINT childPt = {vx + 80, vy + 70};
    RECT hitChild = {0}, hitParent = {0}, hitMon = {0};
    assert(Capture_HitTest(&tree, childPt, 0, &vBounds, &hitChild));
    assert(Capture_HitTest(&tree, childPt, 1, &vBounds, &hitParent));
    assert(Capture_HitTest(&tree, childPt, 2, &vBounds, &hitMon));
    assert(hitChild.right > hitChild.left && hitChild.bottom > hitChild.top);
    assert(hitParent.right > hitParent.left && hitParent.bottom > hitParent.top);
    assert(hitMon.right > hitMon.left && hitMon.bottom > hitMon.top);

    if (hTestWnd) {
        /* Verify depth 0 hit child is strictly smaller than depth 1 parent window */
        assert((hitChild.right - hitChild.left) <= (hitParent.right - hitParent.left));
        if (hChild) DestroyWindow(hChild);
        DestroyWindow(hTestWnd);
    }

    size_t tc = tree.topCount, cc = tree.childCount;
    Capture_FreeWindowTree(&tree);
    printf("[PASS] TestWindowDetectAndHitTest (topWindows=%zu, children=%zu)\n", tc, cc);
}

static LPARAM MakeMousePt(int x, int y) {
    return (LPARAM)(((uint32_t)(uint16_t)(int16_t)x) | (((uint32_t)(uint16_t)(int16_t)y) << 16));
}

/** @brief 端到端 Win32 消息回归测试：覆盖窗口单击、拖动边框改范围、拉框、画笔与涂抹马赛克。 */
static void TestSnipInteractiveLifecycle(void) {
    g_testCfg.autoDetectWindows = TRUE;
    assert(Snip_TestStartSynthetic(800, 600));
    HWND hwnd = Snip_TestGetHwnd();
    assert(hwnd != NULL && IsWindow(hwnd));

    /* 1. Move cursor over synthetic window (80,60..680,500) and single-click:
          verifies ReleaseCapture() / WM_CAPTURECHANGED does NOT cancel selection! */
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MakeMousePt(250, 200));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MakeMousePt(250, 200));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MakeMousePt(250, 200));
    UpdateWindow(hwnd);

    RECT sel = {0}, tb = {0};
    BOOL isSelected = FALSE;
    int annotCount = -1;
    assert(Snip_TestGetSelection(&sel, &isSelected, &tb, &annotCount));
    assert(isSelected);
    assert(sel.left == 80 && sel.top == 60 && sel.right == 680 && sel.bottom == 500);
    assert(!IsRectEmpty(&tb));
    assert(annotCount == 0);

    /* 2. Drag right border handle (x=680, y=220 -> x=730, y=220) to resize range */
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MakeMousePt(680, 220));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MakeMousePt(730, 220));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MakeMousePt(730, 220));
    UpdateWindow(hwnd);
    assert(Snip_TestGetSelection(&sel, &isSelected, &tb, &annotCount));
    assert(isSelected && sel.right == 730);
    assert(!IsRectEmpty(&tb));

    /* 3. Right-click resets unannotated selection to SNIP_IDLE, then drag-create custom box */
    SendMessageW(hwnd, WM_RBUTTONUP, 0, MakeMousePt(300, 200));
    assert(Snip_TestGetSelection(&sel, &isSelected, &tb, &annotCount));
    assert(!isSelected);

    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MakeMousePt(120, 100));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MakeMousePt(460, 360));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MakeMousePt(460, 360));
    UpdateWindow(hwnd);
    assert(Snip_TestGetSelection(&sel, &isSelected, &tb, &annotCount));
    assert(isSelected);
    assert(sel.left == 120 && sel.top == 100 && sel.right == 460 && sel.bottom == 360);
    assert(!IsRectEmpty(&tb));

    /* 4. Draw a brush stroke (button index 3 = TB_BRUSH) and brush mosaic (button index 5 = TB_MOSAIC) */
    Snip_TestClickToolbarBtn(3);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MakeMousePt(160, 150));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MakeMousePt(240, 210));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MakeMousePt(240, 210));
    UpdateWindow(hwnd);
    assert(Snip_TestGetSelection(&sel, &isSelected, &tb, &annotCount));
    assert(isSelected && annotCount == 1);

    Snip_TestClickToolbarBtn(5);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MakeMousePt(260, 180));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MakeMousePt(340, 230));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MakeMousePt(340, 230));
    UpdateWindow(hwnd);
    assert(Snip_TestGetSelection(&sel, &isSelected, &tb, &annotCount));
    assert(isSelected && annotCount == 2);

    Snip_Cancel();
    assert(!Snip_IsActive());
    printf("[PASS] TestSnipInteractiveLifecycle (click, resize, drag-box, brush, mosaic)\n");
}

int wmain(void) {
    ULONG_PTR token = 0;
    GdiplusStartupInput in;
    ZeroMemory(&in, sizeof(in));
    in.GdiplusVersion = 1;
    assert(GdiplusStartup(&token, &in, NULL) == Ok);

    TestColorParsing();
    TestMosaicAndCrop();
    TestCardsAndFileRoundTrip();
    TestAnnotationsAndUndoRedo();
    TestScreenCaptureAndWindowDetect();
    TestSnipInteractiveLifecycle();

    GdiplusShutdown(token);
    printf("All core tests passed!\n");
    return 0;
}
