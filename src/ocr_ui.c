/**
 * @file ocr_ui.c
 * @brief OCR 后台异步工作线程调度与可编辑结果悬浮窗口。
 */

#include "ocr.h"
#include "image_io.h"
#include "pin_ui.h"
#include <string.h>

#define OCR_WND_CLASS L"EZscreenshotOcrResultWnd"

enum {
    IDC_OCR_STATUS = 5001,
    IDC_OCR_EDIT,
    IDC_OCR_BTN_COPY,
    IDC_OCR_BTN_PIN,
    IDC_OCR_BTN_UNLOAD,
    IDC_OCR_BTN_CLOSE
};

typedef struct OcrAsyncJob {
    HWND notifyOwner;
    GpBitmap *bmp;
    POINT anchorScreen;
    BOOL needDownload;
    BOOL downloadOk;
    OcrResult result;
} OcrAsyncJob;

static HWND g_ocrHwnd = NULL;
static HFONT g_ocrFont = NULL;
static HFONT g_ocrSmallFont = NULL;
static WNDPROC g_origOcrEditProc = NULL;
static BOOL g_ocrBusy = FALSE;

static int OcrS(int px, float sc) {
    return (int)(px * sc + 0.5f);
}

static void RefreshUnloadButtonState(void) {
    if (!g_ocrHwnd) return;
    HWND btn = GetDlgItem(g_ocrHwnd, IDC_OCR_BTN_UNLOAD);
    if (btn) EnableWindow(btn, Ocr_IsLoaded() && !g_ocrBusy);
}

static void LayoutOcrControls(HWND hwnd, int cw, int ch) {
    POINT pt = {0, 0};
    RECT wr;
    if (GetWindowRect(hwnd, &wr)) {
        pt.x = wr.left;
        pt.y = wr.top;
    }
    float sc = App_GetDpiScaleForPoint(pt);

    int pad = OcrS(12, sc);
    int statusH = OcrS(22, sc);
    int btnH = OcrS(30, sc);
    int btnGap = OcrS(8, sc);

    HWND hStatus = GetDlgItem(hwnd, IDC_OCR_STATUS);
    HWND hEdit   = GetDlgItem(hwnd, IDC_OCR_EDIT);
    HWND hCopy   = GetDlgItem(hwnd, IDC_OCR_BTN_COPY);
    HWND hPin    = GetDlgItem(hwnd, IDC_OCR_BTN_PIN);
    HWND hUnload = GetDlgItem(hwnd, IDC_OCR_BTN_UNLOAD);
    HWND hClose  = GetDlgItem(hwnd, IDC_OCR_BTN_CLOSE);

    if (hStatus) MoveWindow(hStatus, pad, pad, cw - pad * 2, statusH, TRUE);

    int editTop = pad + statusH + OcrS(6, sc);
    int btnY = ch - pad - btnH;
    int editH = btnY - OcrS(10, sc) - editTop;
    if (editH < OcrS(60, sc)) editH = OcrS(60, sc);
    if (hEdit) MoveWindow(hEdit, pad, editTop, cw - pad * 2, editH, TRUE);

    int wCopy   = OcrS(124, sc);
    int wPin    = OcrS(82, sc);
    int wUnload = OcrS(104, sc);
    int wClose  = OcrS(76, sc);

    int x = pad;
    if (hCopy)   { MoveWindow(hCopy,   x, btnY, wCopy, btnH, TRUE);   x += wCopy + btnGap; }
    if (hPin)    { MoveWindow(hPin,    x, btnY, wPin, btnH, TRUE);    x += wPin + btnGap; }
    if (hUnload) { MoveWindow(hUnload, x, btnY, wUnload, btnH, TRUE); }
    if (hClose)  { MoveWindow(hClose,  cw - pad - wClose, btnY, wClose, btnH, TRUE); }
}

static LRESULT CALLBACK OcrEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN) {
        BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (wParam == VK_ESCAPE) {
            PostMessageW(GetParent(hwnd), WM_CLOSE, 0, 0);
            return 0;
        }
        if (ctrl && wParam == 'A') {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if (ctrl && wParam == VK_RETURN) {
            PostMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDC_OCR_BTN_COPY, BN_CLICKED), 0);
            return 0;
        }
    }
    return CallWindowProcW(g_origOcrEditProc, hwnd, msg, wParam, lParam);
}

static wchar_t *GetOcrEditTextAlloc(HWND hwnd) {
    HWND hEdit = GetDlgItem(hwnd, IDC_OCR_EDIT);
    if (!hEdit) return NULL;
    int len = GetWindowTextLengthW(hEdit);
    wchar_t *buf = (wchar_t *)calloc((size_t)len + 1, sizeof(wchar_t));
    if (!buf) return NULL;
    if (len > 0) GetWindowTextW(hEdit, buf, len + 1);
    return buf;
}

static LRESULT CALLBACK OcrWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            float sc = App_GetDpiScaleForWindow(hwnd);
            g_ocrFont = CreateFontW(-OcrS(14, sc), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            g_ocrSmallFont = CreateFontW(-OcrS(13, sc), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

            HWND hStatus = CreateWindowExW(0, L"STATIC", L"正在识别文字...",
                                           WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                           0, 0, 100, 20, hwnd, (HMENU)IDC_OCR_STATUS,
                                           App_GetInstance(), NULL);
            HWND hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                                         ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                                         0, 0, 100, 100, hwnd, (HMENU)IDC_OCR_EDIT,
                                         App_GetInstance(), NULL);
            HWND hCopy = CreateWindowExW(0, L"BUTTON", L"复制并关闭 (Ctrl+Enter)",
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                         0, 0, 100, 30, hwnd, (HMENU)IDC_OCR_BTN_COPY,
                                         App_GetInstance(), NULL);
            HWND hPin = CreateWindowExW(0, L"BUTTON", L"转为贴图",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                        0, 0, 80, 30, hwnd, (HMENU)IDC_OCR_BTN_PIN,
                                        App_GetInstance(), NULL);
            HWND hUnload = CreateWindowExW(0, L"BUTTON", L"释放 OCR 内存",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                           0, 0, 100, 30, hwnd, (HMENU)IDC_OCR_BTN_UNLOAD,
                                           App_GetInstance(), NULL);
            HWND hClose = CreateWindowExW(0, L"BUTTON", L"关闭 (Esc)",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                          0, 0, 76, 30, hwnd, (HMENU)IDC_OCR_BTN_CLOSE,
                                          App_GetInstance(), NULL);

            if (g_ocrSmallFont) {
                SendMessageW(hStatus, WM_SETFONT, (WPARAM)g_ocrSmallFont, TRUE);
                SendMessageW(hCopy,   WM_SETFONT, (WPARAM)g_ocrSmallFont, TRUE);
                SendMessageW(hPin,    WM_SETFONT, (WPARAM)g_ocrSmallFont, TRUE);
                SendMessageW(hUnload, WM_SETFONT, (WPARAM)g_ocrSmallFont, TRUE);
                SendMessageW(hClose,  WM_SETFONT, (WPARAM)g_ocrSmallFont, TRUE);
            }
            if (g_ocrFont && hEdit) {
                SendMessageW(hEdit, WM_SETFONT, (WPARAM)g_ocrFont, TRUE);
                g_origOcrEditProc = (WNDPROC)SetWindowLongPtrW(hEdit, GWLP_WNDPROC,
                                                               (LONG_PTR)OcrEditSubclassProc);
            }

            RECT cr;
            GetClientRect(hwnd, &cr);
            LayoutOcrControls(hwnd, cr.right, cr.bottom);
            RefreshUnloadButtonState();
            return 0;
        }

        case WM_SIZE:
            LayoutOcrControls(hwnd, LOWORD(lParam), HIWORD(lParam));
            return 0;

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (id == IDC_OCR_BTN_COPY) {
                wchar_t *txt = GetOcrEditTextAlloc(hwnd);
                if (txt && txt[0]) {
                    Img_CopyTextToClipboard(hwnd, txt);
                }
                free(txt);
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_OCR_BTN_PIN) {
                wchar_t *txt = GetOcrEditTextAlloc(hwnd);
                if (txt && txt[0]) {
                    RECT wr;
                    GetWindowRect(hwnd, &wr);
                    POINT pt = {wr.left, wr.top};
                    float sc = App_GetDpiScaleForPoint(pt);
                    GpBitmap *card = Img_CreateTextCardBitmap(txt, sc);
                    if (card) {
                        Pin_CreateFromGpBitmap(card, wr.left + 20, wr.top + 20, TRUE);
                    }
                }
                free(txt);
                return 0;
            }
            if (id == IDC_OCR_BTN_UNLOAD) {
                Ocr_UnloadModels();
                RefreshUnloadButtonState();
                size_t mb = (Ocr_GetWorkingSetKB() + 512) / 1024;
                wchar_t status[128];
                swprintf(status, 128, L"已释放 OCR 模型内存 · 当前进程占用约 %zu MB", mb);
                SetDlgItemTextW(hwnd, IDC_OCR_STATUS, status);
                return 0;
            }
            if (id == IDC_OCR_BTN_CLOSE || id == IDCANCEL) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY: {
            HWND hEdit = GetDlgItem(hwnd, IDC_OCR_EDIT);
            if (hEdit && g_origOcrEditProc) {
                SetWindowLongPtrW(hEdit, GWLP_WNDPROC, (LONG_PTR)g_origOcrEditProc);
                g_origOcrEditProc = NULL;
            }
            if (g_ocrFont)      { DeleteObject(g_ocrFont); g_ocrFont = NULL; }
            if (g_ocrSmallFont) { DeleteObject(g_ocrSmallFont); g_ocrSmallFont = NULL; }
            g_ocrHwnd = NULL;
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static HWND EnsureOcrResultWindow(POINT anchorScreen) {
    if (g_ocrHwnd && IsWindow(g_ocrHwnd)) {
        ShowWindow(g_ocrHwnd, SW_RESTORE);
        SetForegroundWindow(g_ocrHwnd);
        return g_ocrHwnd;
    }

    static BOOL reg = FALSE;
    if (!reg) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = OcrWndProc;
        wc.hInstance     = App_GetInstance();
        wc.hIcon         = App_GetIcon();
        wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = OCR_WND_CLASS;
        if (!RegisterClassExW(&wc)) return NULL;
        reg = TRUE;
    }

    float sc = App_GetDpiScaleForPoint(anchorScreen);
    int winW = OcrS(480, sc);
    int winH = OcrS(340, sc);

    HMONITOR hMon = MonitorFromPoint(anchorScreen, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    int x = anchorScreen.x;
    int y = anchorScreen.y;
    if (GetMonitorInfoW(hMon, &mi)) {
        if (x + winW > mi.rcWork.right)  x = mi.rcWork.right - winW - 8;
        if (y + winH > mi.rcWork.bottom) y = mi.rcWork.bottom - winH - 8;
        if (x < mi.rcWork.left) x = mi.rcWork.left + 8;
        if (y < mi.rcWork.top)  y = mi.rcWork.top + 8;
    }

    g_ocrHwnd = CreateWindowExW(
        WS_EX_TOPMOST, OCR_WND_CLASS, L"EZscreenshot OCR 文字识别 (PP-OCRv5)",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_VISIBLE,
        x, y, winW, winH, App_GetMainHwnd(), NULL, App_GetInstance(), NULL);

    if (g_ocrHwnd) {
        SetForegroundWindow(g_ocrHwnd);
    }
    return g_ocrHwnd;
}

void Ocr_ShowResultWindow(HWND owner, const OcrResult *res, POINT anchorScreen) {
    (void)owner;
    HWND hwnd = EnsureOcrResultWindow(anchorScreen);
    if (!hwnd || !res) return;

    size_t memMB = (Ocr_GetWorkingSetKB() + 512) / 1024;
    if (!res->success) {
        wchar_t errStatus[320];
        swprintf(errStatus, 320, L"识别失败: %s", res->errorMsg[0] ? res->errorMsg : L"未知错误");
        SetDlgItemTextW(hwnd, IDC_OCR_STATUS, errStatus);
        SetDlgItemTextW(hwnd, IDC_OCR_EDIT, L"");
    } else if (res->boxCount == 0 || !res->fullText || !res->fullText[0]) {
        wchar_t status[160];
        swprintf(status, 160, L"未检测到文字 · %.0f ms · 内存约 %zu MB", res->elapsedMs, memMB);
        SetDlgItemTextW(hwnd, IDC_OCR_STATUS, status);
        SetDlgItemTextW(hwnd, IDC_OCR_EDIT, L"");
    } else {
        BOOL autoCopied = FALSE;
        if (App_GetConfig()->ocrAutoCopy) {
            autoCopied = Img_CopyTextToClipboard(hwnd, res->fullText);
        }
        wchar_t status[200];
        swprintf(status, 200, L"%s %zu 处文字 · %.0f ms · 进程占用约 %zu MB",
                 autoCopied ? L"已自动复制 · 识别" : L"识别完成 ·",
                 res->boxCount, res->elapsedMs, memMB);
        SetDlgItemTextW(hwnd, IDC_OCR_STATUS, status);
        SetDlgItemTextW(hwnd, IDC_OCR_EDIT, res->fullText);
        HWND hEdit = GetDlgItem(hwnd, IDC_OCR_EDIT);
        if (hEdit) {
            SetFocus(hEdit);
            SendMessageW(hEdit, EM_SETSEL, 0, -1);
        }
    }
    RefreshUnloadButtonState();
}

/** @brief 后台工作线程：按需下载模型并执行 PP-OCRv5 推理识别。 */
static DWORD WINAPI OcrWorkerThread(LPVOID param) {
    OcrAsyncJob *job = (OcrAsyncJob *)param;
    if (!job) return 0;

    if (job->needDownload) {
        job->downloadOk = Ocr_DownloadModels(NULL);
        if (!job->downloadOk) {
            job->result.success = FALSE;
            wcsncpy(job->result.errorMsg, L"从 HuggingFace 下载 PP-OCRv5 模型失败，请检查网络连接。", 255);
        }
    } else {
        job->downloadOk = TRUE;
    }

    if (job->downloadOk && job->bmp) {
        Ocr_RecognizeGpBitmap(job->bmp, &job->result);
        if (App_GetConfig()->ocrIdleUnloadSec == 0) {
            Ocr_UnloadModels();
        }
    }

    if (job->bmp) {
        GdipDisposeImage((GpImage *)job->bmp);
        job->bmp = NULL;
    }

    if (job->notifyOwner && IsWindow(job->notifyOwner)) {
        PostMessageW(job->notifyOwner, WM_APP_OCR_DONE, 0, (LPARAM)job);
    } else {
        Ocr_FreeResult(&job->result);
        free(job);
    }
    return 0;
}

void Ocr_RecognizeAndShowAsync(HWND notifyOwner, GpBitmap *bmp, POINT anchorScreen, BOOL takeOwnership) {
    if (!bmp) return;

    GpBitmap *owned = bmp;
    if (!takeOwnership) {
        UINT w = 0, h = 0;
        GdipGetImageWidth((GpImage *)bmp, &w);
        GdipGetImageHeight((GpImage *)bmp, &h);
        if (w == 0 || h == 0) return;
        GpBitmap *cloned = NULL;
        if (GdipCloneBitmapAreaI(0, 0, (INT)w, (INT)h, PixelFormat32bppARGB, bmp, &cloned) != Ok || !cloned) {
            return;
        }
        owned = cloned;
    }

    BOOL needDownload = !Ocr_ModelsExist();
    if (needDownload) {
        int ans = MessageBoxW(
            notifyOwner,
            L"未在 models 目录检测到 PP-OCRv5 模型文件（约 21 MB）。\n"
            L"是否立即从 HuggingFace 自动下载并启用本地离线 OCR？",
            L"EZscreenshot OCR 模型准备",
            MB_YESNO | MB_ICONQUESTION);
        if (ans != IDYES) {
            GdipDisposeImage((GpImage *)owned);
            return;
        }
    }

    HWND hwnd = EnsureOcrResultWindow(anchorScreen);
    if (hwnd) {
        SetDlgItemTextW(hwnd, IDC_OCR_STATUS,
                        needDownload ? L"正在从 HuggingFace 下载 PP-OCRv5 模型（约 21 MB）..."
                                     : L"正在使用 PP-OCRv5 识别文字...");
        SetDlgItemTextW(hwnd, IDC_OCR_EDIT, L"");
        g_ocrBusy = TRUE;
        RefreshUnloadButtonState();
    }

    OcrAsyncJob *job = (OcrAsyncJob *)calloc(1, sizeof(OcrAsyncJob));
    if (!job) {
        g_ocrBusy = FALSE;
        GdipDisposeImage((GpImage *)owned);
        return;
    }
    job->notifyOwner = notifyOwner ? notifyOwner : App_GetMainHwnd();
    job->bmp = owned;
    job->anchorScreen = anchorScreen;
    job->needDownload = needDownload;

    HANDLE hThread = CreateThread(NULL, 0, OcrWorkerThread, job, 0, NULL);
    if (hThread) {
        CloseHandle(hThread);
    } else {
        g_ocrBusy = FALSE;
        GdipDisposeImage((GpImage *)owned);
        free(job);
    }
}

void Ocr_HandleMainMessage(UINT msg, LPARAM lParam) {
    if (msg == WM_APP_OCR_DONE) {
        OcrAsyncJob *job = (OcrAsyncJob *)lParam;
        g_ocrBusy = FALSE;
        if (job) {
            Ocr_ShowResultWindow(job->notifyOwner, &job->result, job->anchorScreen);
            Ocr_FreeResult(&job->result);
            free(job);
        }
    }
}

HWND Ocr_GetResultHwnd(void) {
    return g_ocrHwnd;
}
