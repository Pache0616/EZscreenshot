/**
 * @file ocr.c
 * @brief 按需懒加载 ONNX Runtime C API 封装，执行 PP-OCRv5_mobile 检测与识别。
 */

#ifndef _stdcall
#define _stdcall __stdcall
#endif
#define ORT_API_MANUAL_INIT

#include "ocr.h"
#include "onnxruntime_c_api.h"
#include <math.h>
#include <string.h>

#define DET_URL_HF  L"https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_det_onnx/resolve/main/inference.onnx"
#define REC_URL_HF  L"https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_rec_onnx/resolve/main/inference.onnx"
#define YML_URL_HF  L"https://huggingface.co/PaddlePaddle/PP-OCRv5_mobile_rec_onnx/resolve/main/inference.yml"

typedef struct ProcessMemoryCountersMin {
    DWORD cb;
    DWORD PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
} ProcessMemoryCountersMin;

typedef BOOL (WINAPI *PFN_GetProcessMemoryInfo)(HANDLE, ProcessMemoryCountersMin *, DWORD);
typedef HRESULT (WINAPI *PFN_URLDownloadToFileW)(void *, LPCWSTR, LPCWSTR, DWORD, void *);

/** @brief 动态加载的 ONNX Runtime OCR 引擎全局单例状态。 */
typedef struct OcrEngine {
    CRITICAL_SECTION cs;
    BOOL csInit;

    HMODULE hOrtDll;
    const OrtApi *ort;
    OrtEnv *env;
    OrtSessionOptions *opts;
    OrtSession *detSession;
    OrtSession *recSession;
    OrtMemoryInfo *memInfo;

    wchar_t **dict; /* Index 0..dictCount-1 corresponds to class id 1..dictCount */
    size_t dictCount;

    ULONGLONG lastUseTick;
    BOOL loaded;
} OcrEngine;

static OcrEngine g_ocr;

static int ClampIntOcr(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static BOOL FileExistsNonEmpty(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return FALSE;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return FALSE;
    return (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 0);
}

static void GetModelsDir(wchar_t *outDir, size_t cch) {
    wchar_t baseDir[MAX_PATH];
    GetModuleFileNameW(NULL, baseDir, MAX_PATH);
    PathRemoveFileSpecW(baseDir);

    swprintf(outDir, cch, L"%s\\models", baseDir);
    wchar_t probe[MAX_PATH];
    swprintf(probe, MAX_PATH, L"%s\\ppocr_v5_det.onnx", outDir);
    if (FileExistsNonEmpty(probe)) return;

    /* Fallback to parent directory (useful when test binaries live in build/) */
    wchar_t parentProbe[MAX_PATH];
    swprintf(parentProbe, MAX_PATH, L"%s\\..\\models\\ppocr_v5_det.onnx", baseDir);
    if (FileExistsNonEmpty(parentProbe)) {
        swprintf(outDir, cch, L"%s\\..\\models", baseDir);
    }
}

static void GetModelPaths(wchar_t *detPath, wchar_t *recPath, wchar_t *dictPath, size_t cch) {
    wchar_t dir[MAX_PATH];
    GetModelsDir(dir, MAX_PATH);
    swprintf(detPath,  cch, L"%s\\ppocr_v5_det.onnx",  dir);
    swprintf(recPath,  cch, L"%s\\ppocr_v5_rec.onnx",  dir);
    swprintf(dictPath, cch, L"%s\\ppocr_v5_dict.txt",  dir);
}

void Ocr_Init(void) {
    if (!g_ocr.csInit) {
        InitializeCriticalSection(&g_ocr.cs);
        g_ocr.csInit = TRUE;
    }
}

void Ocr_TrimProcessMemory(void) {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

size_t Ocr_GetWorkingSetKB(void) {
    HMODULE hKernel = GetModuleHandleW(L"kernel32.dll");
    PFN_GetProcessMemoryInfo pfn = NULL;
    if (hKernel) {
        pfn = (PFN_GetProcessMemoryInfo)(void *)GetProcAddress(hKernel, "K32GetProcessMemoryInfo");
    }
    if (!pfn) {
        HMODULE hPsapi = LoadLibraryW(L"psapi.dll");
        if (hPsapi) {
            pfn = (PFN_GetProcessMemoryInfo)(void *)GetProcAddress(hPsapi, "GetProcessMemoryInfo");
        }
    }
    if (!pfn) return 0;

    ProcessMemoryCountersMin pmc;
    ZeroMemory(&pmc, sizeof(pmc));
    pmc.cb = sizeof(pmc);
    if (pfn(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return pmc.WorkingSetSize / 1024u;
    }
    return 0;
}

BOOL Ocr_ModelsExist(void) {
    wchar_t det[MAX_PATH], rec[MAX_PATH], dict[MAX_PATH];
    GetModelPaths(det, rec, dict, MAX_PATH);
    return FileExistsNonEmpty(det) && FileExistsNonEmpty(rec) && FileExistsNonEmpty(dict);
}

/** @brief 从 PaddleOCR inference.yml 解析 character_dict 字段并导出 UTF-8 行字典。 */
static BOOL ExtractDictFromYmlFile(const wchar_t *ymlPath, const wchar_t *dictOutPath) {
    FILE *fin = _wfopen(ymlPath, L"rb");
    if (!fin) return FALSE;
    fseek(fin, 0, SEEK_END);
    long sz = ftell(fin);
    fseek(fin, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) {
        fclose(fin);
        return FALSE;
    }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fin);
        return FALSE;
    }
    size_t rd = fread(buf, 1, (size_t)sz, fin);
    fclose(fin);
    buf[rd] = '\0';

    const char *key = strstr(buf, "character_dict:");
    if (!key) {
        free(buf);
        return FALSE;
    }
    const char *p = strchr(key, '\n');
    if (!p) {
        free(buf);
        return FALSE;
    }
    p++;

    FILE *fout = _wfopen(dictOutPath, L"wb");
    if (!fout) {
        free(buf);
        return FALSE;
    }

    size_t count = 0;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && p[len - 1] == '\r') len--;

        if (len >= 4 && strncmp(p, "  - ", 4) == 0) {
            const char *val = p + 4;
            size_t vlen = len - 4;
            if (vlen >= 2 && val[0] == '\'' && val[vlen - 1] == '\'') {
                /* Single-quoted YAML: '' -> ' */
                for (size_t i = 1; i + 1 < vlen; i++) {
                    if (val[i] == '\'' && i + 2 < vlen && val[i + 1] == '\'') {
                        fputc('\'', fout);
                        i++;
                    } else {
                        fputc(val[i], fout);
                    }
                }
            } else if (vlen >= 2 && val[0] == '"' && val[vlen - 1] == '"') {
                for (size_t i = 1; i + 1 < vlen; i++) {
                    if (val[i] == '\\' && i + 2 < vlen) {
                        char nxt = val[i + 1];
                        if (nxt == '"' || nxt == '\\') {
                            fputc(nxt, fout);
                            i++;
                            continue;
                        }
                    }
                    fputc(val[i], fout);
                }
            } else {
                fwrite(val, 1, vlen, fout);
            }
            fputc('\n', fout);
            count++;
        } else if (len > 0 && p[0] != ' ') {
            break;
        }
        if (!eol) break;
        p = eol + 1;
    }

    fclose(fout);
    free(buf);
    return count > 1000;
}

BOOL Ocr_DownloadModels(HWND ownerForProgress) {
    (void)ownerForProgress;
    wchar_t dir[MAX_PATH], det[MAX_PATH], rec[MAX_PATH], dict[MAX_PATH], yml[MAX_PATH];
    GetModelsDir(dir, MAX_PATH);
    CreateDirectoryW(dir, NULL);
    GetModelPaths(det, rec, dict, MAX_PATH);
    swprintf(yml, MAX_PATH, L"%s\\rec_inference.yml", dir);

    HMODULE hUrlmon = LoadLibraryW(L"urlmon.dll");
    if (!hUrlmon) return FALSE;
    PFN_URLDownloadToFileW pDownload =
        (PFN_URLDownloadToFileW)(void *)GetProcAddress(hUrlmon, "URLDownloadToFileW");
    if (!pDownload) {
        FreeLibrary(hUrlmon);
        return FALSE;
    }

    BOOL ok = TRUE;
    if (!FileExistsNonEmpty(det)) {
        if (FAILED(pDownload(NULL, DET_URL_HF, det, 0, NULL))) ok = FALSE;
    }
    if (ok && !FileExistsNonEmpty(rec)) {
        if (FAILED(pDownload(NULL, REC_URL_HF, rec, 0, NULL))) ok = FALSE;
    }
    if (ok && !FileExistsNonEmpty(dict)) {
        if (SUCCEEDED(pDownload(NULL, YML_URL_HF, yml, 0, NULL))) {
            if (!ExtractDictFromYmlFile(yml, dict)) ok = FALSE;
            DeleteFileW(yml);
        } else {
            ok = FALSE;
        }
    }

    FreeLibrary(hUrlmon);
    return ok && Ocr_ModelsExist();
}

static void FreeDictLocked(void) {
    if (g_ocr.dict) {
        for (size_t i = 0; i < g_ocr.dictCount; i++) {
            free(g_ocr.dict[i]);
        }
        free(g_ocr.dict);
        g_ocr.dict = NULL;
    }
    g_ocr.dictCount = 0;
}

static BOOL LoadDictFileLocked(const wchar_t *dictPath) {
    FreeDictLocked();
    FILE *fp = _wfopen(dictPath, L"rb");
    if (!fp) return FALSE;

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) {
        fclose(fp);
        return FALSE;
    }

    char *raw = (char *)malloc((size_t)sz + 1);
    if (!raw) {
        fclose(fp);
        return FALSE;
    }
    size_t rd = fread(raw, 1, (size_t)sz, fp);
    fclose(fp);
    raw[rd] = '\0';

    /* Strip UTF-8 BOM if present */
    char *p = raw;
    if (rd >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) {
        p += 3;
    }

    size_t cap = 20000;
    g_ocr.dict = (wchar_t **)calloc(cap, sizeof(wchar_t *));
    if (!g_ocr.dict) {
        free(raw);
        return FALSE;
    }

    while (*p) {
        char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && p[len - 1] == '\r') len--;

        if (g_ocr.dictCount >= cap) {
            cap *= 2;
            wchar_t **next = (wchar_t **)realloc(g_ocr.dict, cap * sizeof(wchar_t *));
            if (!next) {
                FreeDictLocked();
                free(raw);
                return FALSE;
            }
            g_ocr.dict = next;
        }

        int wlen = MultiByteToWideChar(CP_UTF8, 0, p, (int)len, NULL, 0);
        wchar_t *wstr = (wchar_t *)calloc((size_t)(wlen + 1), sizeof(wchar_t));
        if (wstr && wlen > 0) {
            MultiByteToWideChar(CP_UTF8, 0, p, (int)len, wstr, wlen);
        }
        g_ocr.dict[g_ocr.dictCount++] = wstr;

        if (!eol) break;
        p = eol + 1;
    }

    free(raw);
    return g_ocr.dictCount > 0;
}

static void UnloadModelsLocked(void) {
    if (g_ocr.ort) {
        if (g_ocr.detSession) { g_ocr.ort->ReleaseSession(g_ocr.detSession); g_ocr.detSession = NULL; }
        if (g_ocr.recSession) { g_ocr.ort->ReleaseSession(g_ocr.recSession); g_ocr.recSession = NULL; }
        if (g_ocr.memInfo)    { g_ocr.ort->ReleaseMemoryInfo(g_ocr.memInfo); g_ocr.memInfo = NULL; }
        if (g_ocr.opts)       { g_ocr.ort->ReleaseSessionOptions(g_ocr.opts); g_ocr.opts = NULL; }
        if (g_ocr.env)        { g_ocr.ort->ReleaseEnv(g_ocr.env); g_ocr.env = NULL; }
    }
    FreeDictLocked();
    g_ocr.loaded = FALSE;
}

BOOL Ocr_IsLoaded(void) {
    Ocr_Init();
    EnterCriticalSection(&g_ocr.cs);
    BOOL loaded = g_ocr.loaded;
    LeaveCriticalSection(&g_ocr.cs);
    return loaded;
}

void Ocr_UnloadModels(void) {
    Ocr_Init();
    EnterCriticalSection(&g_ocr.cs);
    UnloadModelsLocked();
    LeaveCriticalSection(&g_ocr.cs);
    Ocr_TrimProcessMemory();
}

void Ocr_CheckIdleUnload(int idleSec) {
    if (idleSec <= 0) return;
    Ocr_Init();
    EnterCriticalSection(&g_ocr.cs);
    if (g_ocr.loaded) {
        ULONGLONG now = GetTickCount64();
        if (now >= g_ocr.lastUseTick && (now - g_ocr.lastUseTick) >= (ULONGLONG)idleSec * 1000ULL) {
            UnloadModelsLocked();
            LeaveCriticalSection(&g_ocr.cs);
            Ocr_TrimProcessMemory();
            return;
        }
    }
    LeaveCriticalSection(&g_ocr.cs);
}

void Ocr_Shutdown(void) {
    if (!g_ocr.csInit) return;
    EnterCriticalSection(&g_ocr.cs);
    UnloadModelsLocked();
    if (g_ocr.hOrtDll) {
        FreeLibrary(g_ocr.hOrtDll);
        g_ocr.hOrtDll = NULL;
        g_ocr.ort = NULL;
    }
    LeaveCriticalSection(&g_ocr.cs);
    DeleteCriticalSection(&g_ocr.cs);
    g_ocr.csInit = FALSE;
}

/** @brief 按需 LoadLibrary 加载 onnxruntime.dll 并解析 OrtApi v14+/v17+ 函数表。 */
static BOOL EnsureOrtLoadedLocked(wchar_t *errBuf, size_t errCch) {
    if (g_ocr.ort) return TRUE;

    wchar_t localDll[MAX_PATH];
    GetModuleFileNameW(NULL, localDll, MAX_PATH);
    PathRemoveFileSpecW(localDll);
    PathAppendW(localDll, L"onnxruntime.dll");

    HMODULE hDll = NULL;
    if (FileExistsNonEmpty(localDll)) {
        hDll = LoadLibraryW(localDll);
    }
    if (!hDll) {
        hDll = LoadLibraryW(L"onnxruntime.dll");
    }
    if (!hDll) {
        swprintf(errBuf, errCch, L"未找到 onnxruntime.dll，请将 onnxruntime.dll 放在程序目录或系统目录。");
        return FALSE;
    }

    typedef const OrtApiBase *(ORT_API_CALL *PFN_OrtGetApiBase)(void);
    PFN_OrtGetApiBase pGetBase = (PFN_OrtGetApiBase)(void *)GetProcAddress(hDll, "OrtGetApiBase");
    if (!pGetBase) {
        FreeLibrary(hDll);
        swprintf(errBuf, errCch, L"onnxruntime.dll 缺少 OrtGetApiBase 导出符号。");
        return FALSE;
    }

    const OrtApiBase *base = pGetBase();
    const OrtApi *api = base ? base->GetApi(17) : NULL;
    if (!api && base) api = base->GetApi(14);
    if (!api) {
        FreeLibrary(hDll);
        swprintf(errBuf, errCch, L"onnxruntime.dll 版本过低（需 >= 1.14）。");
        return FALSE;
    }

    g_ocr.hOrtDll = hDll;
    g_ocr.ort = api;
    return TRUE;
}

static void ReleaseOrtStatus(const OrtApi *ort, OrtStatus *st, wchar_t *errBuf, size_t errCch) {
    if (!st || !ort) return;
    const char *msg = ort->GetErrorMessage(st);
    if (errBuf && errCch > 0 && msg) {
        MultiByteToWideChar(CP_UTF8, 0, msg, -1, errBuf, (int)errCch);
        errBuf[errCch - 1] = L'\0';
    }
    ort->ReleaseStatus(st);
}

/** @brief 初始化低内存配置 ORT 环境并加载 PP-OCRv5 检测/识别推理会话。 */
static BOOL EnsureModelsLoadedLocked(wchar_t *errBuf, size_t errCch) {
    if (g_ocr.loaded) return TRUE;
    if (!EnsureOrtLoadedLocked(errBuf, errCch)) return FALSE;

    wchar_t detPath[MAX_PATH], recPath[MAX_PATH], dictPath[MAX_PATH];
    GetModelPaths(detPath, recPath, dictPath, MAX_PATH);
    if (!FileExistsNonEmpty(detPath) || !FileExistsNonEmpty(recPath) || !FileExistsNonEmpty(dictPath)) {
        swprintf(errBuf, errCch, L"缺少 PP-OCRv5 模型文件，请先下载模型至 models 目录。");
        return FALSE;
    }

    if (!LoadDictFileLocked(dictPath)) {
        swprintf(errBuf, errCch, L"无法加载字典文件 ppocr_v5_dict.txt。");
        return FALSE;
    }

    const OrtApi *ort = g_ocr.ort;
    OrtStatus *st = NULL;

    st = ort->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "EZscreenshotOCR", &g_ocr.env);
    if (st) { ReleaseOrtStatus(ort, st, errBuf, errCch); UnloadModelsLocked(); return FALSE; }

    st = ort->CreateSessionOptions(&g_ocr.opts);
    if (st) { ReleaseOrtStatus(ort, st, errBuf, errCch); UnloadModelsLocked(); return FALSE; }

    /* Tune for low memory and low background CPU overhead */
    OrtStatus *sTmp;
    if ((sTmp = ort->SetIntraOpNumThreads(g_ocr.opts, 2))) ort->ReleaseStatus(sTmp);
    if ((sTmp = ort->SetInterOpNumThreads(g_ocr.opts, 1))) ort->ReleaseStatus(sTmp);
    if ((sTmp = ort->SetSessionExecutionMode(g_ocr.opts, ORT_SEQUENTIAL))) ort->ReleaseStatus(sTmp);
    if ((sTmp = ort->SetSessionGraphOptimizationLevel(g_ocr.opts, ORT_ENABLE_ALL))) ort->ReleaseStatus(sTmp);
    if ((sTmp = ort->DisableCpuMemArena(g_ocr.opts))) ort->ReleaseStatus(sTmp);
    if ((sTmp = ort->AddSessionConfigEntry(g_ocr.opts, "session.intra_op.allow_spinning", "0"))) {
        ort->ReleaseStatus(sTmp);
    }

    st = ort->CreateSession(g_ocr.env, detPath, g_ocr.opts, &g_ocr.detSession);
    if (st) { ReleaseOrtStatus(ort, st, errBuf, errCch); UnloadModelsLocked(); return FALSE; }

    st = ort->CreateSession(g_ocr.env, recPath, g_ocr.opts, &g_ocr.recSession);
    if (st) { ReleaseOrtStatus(ort, st, errBuf, errCch); UnloadModelsLocked(); return FALSE; }

    st = ort->CreateCpuMemoryInfo(OrtDeviceAllocator, OrtMemTypeDefault, &g_ocr.memInfo);
    if (st) { ReleaseOrtStatus(ort, st, errBuf, errCch); UnloadModelsLocked(); return FALSE; }

    g_ocr.loaded = TRUE;
    return TRUE;
}

/* Resize GpBitmap into a 32bpp BGRA pixel buffer using high quality bicubic interpolation. */
static BOOL ResizeBitmapToBGRA(GpBitmap *srcBmp, int srcX, int srcY, int srcW, int srcH,
                               int dstW, int dstH, uint8_t **outBgra) {
    if (!srcBmp || dstW <= 0 || dstH <= 0 || srcW <= 0 || srcH <= 0) return FALSE;
    uint8_t *buf = (uint8_t *)calloc((size_t)dstW * (size_t)dstH * 4, 1);
    if (!buf) return FALSE;

    GpBitmap *dstBmp = NULL;
    if (GdipCreateBitmapFromScan0(dstW, dstH, dstW * 4, PixelFormat32bppARGB, buf, &dstBmp) != Ok || !dstBmp) {
        free(buf);
        return FALSE;
    }

    GpGraphics *gfx = NULL;
    if (GdipGetImageGraphicsContext((GpImage *)dstBmp, &gfx) == Ok && gfx) {
        GdipSetCompositingMode(gfx, CompositingModeSourceCopy);
        GdipSetInterpolationMode(gfx, InterpolationModeHighQualityBicubic);
        GdipSetPixelOffsetMode(gfx, PixelOffsetModeHalf);

        GpImageAttributes *attr = NULL;
        GdipCreateImageAttributes(&attr);
        if (attr) GdipSetImageAttributesWrapMode(attr, WrapModeTileFlipXY, 0, FALSE);

        GdipDrawImageRectRectI(gfx, (GpImage *)srcBmp,
                               0, 0, dstW, dstH,
                               srcX, srcY, srcW, srcH,
                               UnitPixel, attr, NULL, NULL);

        if (attr) GdipDisposeImageAttributes(attr);
        GdipFlush(gfx, FlushIntentionSync);
        GdipDeleteGraphics(gfx);
    }
    GdipDisposeImage((GpImage *)dstBmp);
    *outBgra = buf;
    return TRUE;
}

typedef struct RawBox {
    RECT rect;
    float score;
    int centerY;
} RawBox;

static int CmpByCenterY(const void *a, const void *b) {
    const RawBox *ba = (const RawBox *)a;
    const RawBox *bb = (const RawBox *)b;
    if (ba->centerY < bb->centerY) return -1;
    if (ba->centerY > bb->centerY) return 1;
    return (ba->rect.left < bb->rect.left) ? -1 : (ba->rect.left > bb->rect.left);
}

static int CmpByLeft(const void *a, const void *b) {
    const RawBox *ba = (const RawBox *)a;
    const RawBox *bb = (const RawBox *)b;
    if (ba->rect.left < bb->rect.left) return -1;
    if (ba->rect.left > bb->rect.left) return 1;
    return (ba->centerY < bb->centerY) ? -1 : (ba->centerY > bb->centerY);
}

/** @brief 纯 C DBNet 后处理：8 邻域连通域提取、Unclip 外扩及阅读顺序排序。 */
static BOOL DBPostProcess(const float *prob, int W, int H, int origW, int origH,
                          RawBox **outBoxes, size_t *outCount) {
    *outBoxes = NULL;
    *outCount = 0;
    size_t total = (size_t)W * (size_t)H;
    uint8_t *visited = (uint8_t *)calloc(total, 1);
    int32_t *queue = (int32_t *)malloc(total * sizeof(int32_t));
    if (!visited || !queue) {
        free(visited);
        free(queue);
        return FALSE;
    }

    size_t cap = 64;
    RawBox *boxes = (RawBox *)malloc(cap * sizeof(RawBox));
    size_t count = 0;
    if (!boxes) {
        free(visited);
        free(queue);
        return FALSE;
    }

    const float thresh = 0.30f;
    const float boxThresh = 0.50f;
    const float unclipRatio = 1.50f;
    const float scaleX = (float)origW / (float)W;
    const float scaleY = (float)origH / (float)H;

    static const int dx8[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static const int dy8[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (int sy = 0; sy < H; sy++) {
        for (int sx = 0; sx < W; sx++) {
            int startIdx = sy * W + sx;
            if (visited[startIdx] || prob[startIdx] <= thresh) continue;

            visited[startIdx] = 1;
            int qHead = 0, qTail = 0;
            queue[qTail++] = startIdx;

            int minX = sx, maxX = sx, minY = sy, maxY = sy;
            double sumP = 0.0;
            int pixCount = 0;

            while (qHead < qTail) {
                int cur = queue[qHead++];
                int cx = cur % W;
                int cy = cur / W;
                sumP += prob[cur];
                pixCount++;
                if (cx < minX) minX = cx;
                if (cx > maxX) maxX = cx;
                if (cy < minY) minY = cy;
                if (cy > maxY) maxY = cy;

                for (int k = 0; k < 8; k++) {
                    int nx = cx + dx8[k];
                    int ny = cy + dy8[k];
                    if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
                    int nIdx = ny * W + nx;
                    if (!visited[nIdx] && prob[nIdx] > thresh) {
                        visited[nIdx] = 1;
                        queue[qTail++] = nIdx;
                    }
                }
            }

            if (pixCount < 4) continue;
            float meanScore = (float)(sumP / (double)pixCount);
            if (meanScore < boxThresh) continue;

            float bw = (float)(maxX - minX + 1);
            float bh = (float)(maxY - minY + 1);
            float perim = 2.0f * (bw + bh);
            float dist = (perim > 0.0f) ? (bw * bh * unclipRatio / perim) : 0.0f;

            float fx0 = ((float)minX - dist) * scaleX;
            float fy0 = ((float)minY - dist) * scaleY;
            float fx1 = ((float)(maxX + 1) + dist) * scaleX;
            float fy1 = ((float)(maxY + 1) + dist) * scaleY;

            RECT r;
            r.left   = ClampIntOcr((int)floorf(fx0), 0, origW);
            r.top    = ClampIntOcr((int)floorf(fy0), 0, origH);
            r.right  = ClampIntOcr((int)ceilf(fx1),  0, origW);
            r.bottom = ClampIntOcr((int)ceilf(fy1),  0, origH);
            if ((r.right - r.left) < 4 || (r.bottom - r.top) < 4) continue;

            if (count >= cap) {
                if (count >= 1000) break;
                cap *= 2;
                RawBox *next = (RawBox *)realloc(boxes, cap * sizeof(RawBox));
                if (!next) break;
                boxes = next;
            }
            boxes[count].rect = r;
            boxes[count].score = meanScore;
            boxes[count].centerY = (r.top + r.bottom) / 2;
            count++;
        }
        if (count >= 1000) break;
    }

    free(visited);
    free(queue);

    /* Sort into natural top-to-bottom, left-to-right reading order */
    if (count > 1) {
        qsort(boxes, count, sizeof(RawBox), CmpByCenterY);
        size_t start = 0;
        while (start < count) {
            int baseH = boxes[start].rect.bottom - boxes[start].rect.top;
            int baseCy = boxes[start].centerY;
            size_t end = start + 1;
            while (end < count) {
                int h2 = boxes[end].rect.bottom - boxes[end].rect.top;
                int minH = (baseH < h2) ? baseH : h2;
                if (abs(boxes[end].centerY - baseCy) > (int)(minH * 0.55f + 2)) {
                    break;
                }
                end++;
            }
            if (end - start > 1) {
                qsort(&boxes[start], end - start, sizeof(RawBox), CmpByLeft);
            }
            start = end;
        }
    }

    *outBoxes = boxes;
    *outCount = count;
    return TRUE;
}

/** @brief 对单个裁剪文本行区域执行 PP-OCRv5 CTC 识别解码。 */
static wchar_t *RunRecOnCropLocked(GpBitmap *bmp, RECT boxRect, wchar_t *errBuf, size_t errCch) {
    int cw = boxRect.right - boxRect.left;
    int ch = boxRect.bottom - boxRect.top;
    if (cw <= 0 || ch <= 0) return NULL;

    const int targetH = 48;
    int targetW = (int)ceilf(48.0f * ((float)cw / (float)ch));
    targetW = ClampIntOcr(targetW, 16, 1280);
    targetW = ((targetW + 7) / 8) * 8;

    uint8_t *bgra = NULL;
    if (!ResizeBitmapToBGRA(bmp, boxRect.left, boxRect.top, cw, ch, targetW, targetH, &bgra)) {
        return NULL;
    }

    size_t planeSize = (size_t)targetH * (size_t)targetW;
    float *tensor = (float *)malloc(3 * planeSize * sizeof(float));
    if (!tensor) {
        free(bgra);
        return NULL;
    }

    for (size_t i = 0; i < planeSize; i++) {
        uint8_t b = bgra[i * 4 + 0];
        uint8_t g = bgra[i * 4 + 1];
        uint8_t r = bgra[i * 4 + 2];
        tensor[0 * planeSize + i] = ((float)b / 255.0f - 0.5f) / 0.5f;
        tensor[1 * planeSize + i] = ((float)g / 255.0f - 0.5f) / 0.5f;
        tensor[2 * planeSize + i] = ((float)r / 255.0f - 0.5f) / 0.5f;
    }
    free(bgra);

    const OrtApi *ort = g_ocr.ort;
    int64_t inShape[4] = {1, 3, targetH, targetW};
    OrtValue *inVal = NULL;
    OrtValue *outVal = NULL;
    OrtStatus *st = ort->CreateTensorWithDataAsOrtValue(
        g_ocr.memInfo, tensor, 3 * planeSize * sizeof(float),
        inShape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal);

    if (st) {
        ReleaseOrtStatus(ort, st, errBuf, errCch);
        free(tensor);
        return NULL;
    }

    const char *inNames[] = {"x"};
    const char *outNames[] = {"fetch_name_0"};
    st = ort->Run(g_ocr.recSession, NULL, inNames, (const OrtValue *const *)&inVal, 1,
                  outNames, 1, &outVal);
    ort->ReleaseValue(inVal);
    free(tensor);

    if (st) {
        ReleaseOrtStatus(ort, st, errBuf, errCch);
        return NULL;
    }

    OrtTensorTypeAndShapeInfo *ti = NULL;
    size_t dimCount = 0;
    int64_t outShape[8] = {0};
    float *logits = NULL;
    wchar_t *textOut = NULL;

    if ((st = ort->GetTensorTypeAndShape(outVal, &ti)) == NULL &&
        (st = ort->GetDimensionsCount(ti, &dimCount)) == NULL &&
        dimCount == 3 &&
        (st = ort->GetDimensions(ti, outShape, dimCount)) == NULL &&
        (st = ort->GetTensorMutableData(outVal, (void **)&logits)) == NULL &&
        logits != NULL) {

        int64_t T = outShape[1];
        int64_t C = outShape[2];
        size_t cap = (size_t)T * 2 + 8;
        textOut = (wchar_t *)calloc(cap, sizeof(wchar_t));
        if (textOut) {
            size_t outLen = 0;
            int64_t prevIdx = 0;
            for (int64_t t = 0; t < T; t++) {
                const float *row = logits + (size_t)t * (size_t)C;
                int64_t bestIdx = 0;
                float bestVal = row[0];
                for (int64_t c = 1; c < C; c++) {
                    if (row[c] > bestVal) {
                        bestVal = row[c];
                        bestIdx = c;
                    }
                }
                if (bestIdx != 0 && bestIdx != prevIdx) {
                    const wchar_t *sym = NULL;
                    if (bestIdx >= 1 && (size_t)(bestIdx - 1) < g_ocr.dictCount) {
                        sym = g_ocr.dict[bestIdx - 1];
                    } else if ((size_t)(bestIdx - 1) == g_ocr.dictCount) {
                        sym = L" ";
                    }
                    if (sym && sym[0]) {
                        size_t slen = wcslen(sym);
                        if (outLen + slen + 1 >= cap) {
                            cap = (cap + slen + 16) * 2;
                            wchar_t *next = (wchar_t *)realloc(textOut, cap * sizeof(wchar_t));
                            if (!next) break;
                            textOut = next;
                        }
                        wmemcpy(textOut + outLen, sym, slen);
                        outLen += slen;
                    }
                }
                prevIdx = bestIdx;
            }
            textOut[outLen] = L'\0';
        }
    } else if (st) {
        ReleaseOrtStatus(ort, st, errBuf, errCch);
    }

    if (ti) ort->ReleaseTensorTypeAndShapeInfo(ti);
    ort->ReleaseValue(outVal);
    return textOut;
}

BOOL Ocr_RecognizeGpBitmap(GpBitmap *bmp, OcrResult *out) {
    if (!out) return FALSE;
    ZeroMemory(out, sizeof(*out));
    if (!bmp) {
        wcsncpy(out->errorMsg, L"无效图像。", 255);
        return FALSE;
    }

    Ocr_Init();
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    UINT uw = 0, uh = 0;
    GdipGetImageWidth((GpImage *)bmp, &uw);
    GdipGetImageHeight((GpImage *)bmp, &uh);
    int origW = (int)uw, origH = (int)uh;
    if (origW <= 0 || origH <= 0) {
        wcsncpy(out->errorMsg, L"图像尺寸为空。", 255);
        return FALSE;
    }

    /* DetResizeForTest: resize_long = 960, multiple of 32 */
    int maxSide = (origW > origH) ? origW : origH;
    float ratio = (maxSide > 960) ? (960.0f / (float)maxSide) : 1.0f;
    int detW = ((int)roundf((float)origW * ratio / 32.0f)) * 32;
    int detH = ((int)roundf((float)origH * ratio / 32.0f)) * 32;
    if (detW < 32) detW = 32;
    if (detH < 32) detH = 32;

    uint8_t *detBgra = NULL;
    if (!ResizeBitmapToBGRA(bmp, 0, 0, origW, origH, detW, detH, &detBgra)) {
        wcsncpy(out->errorMsg, L"图像缩放预处理失败。", 255);
        return FALSE;
    }

    size_t detPlane = (size_t)detW * (size_t)detH;
    float *detTensor = (float *)malloc(3 * detPlane * sizeof(float));
    if (!detTensor) {
        free(detBgra);
        wcsncpy(out->errorMsg, L"内存不足。", 255);
        return FALSE;
    }

    /* BGR normalization per inference.yml: mean=[0.485, 0.456, 0.406], std=[0.229, 0.224, 0.225] */
    for (size_t i = 0; i < detPlane; i++) {
        uint8_t b = detBgra[i * 4 + 0];
        uint8_t g = detBgra[i * 4 + 1];
        uint8_t r = detBgra[i * 4 + 2];
        detTensor[0 * detPlane + i] = ((float)b / 255.0f - 0.485f) / 0.229f;
        detTensor[1 * detPlane + i] = ((float)g / 255.0f - 0.456f) / 0.224f;
        detTensor[2 * detPlane + i] = ((float)r / 255.0f - 0.406f) / 0.225f;
    }
    free(detBgra);

    EnterCriticalSection(&g_ocr.cs);
    if (!EnsureModelsLoadedLocked(out->errorMsg, 256)) {
        LeaveCriticalSection(&g_ocr.cs);
        free(detTensor);
        return FALSE;
    }

    const OrtApi *ort = g_ocr.ort;
    int64_t detShape[4] = {1, 3, detH, detW};
    OrtValue *detIn = NULL, *detOut = NULL;
    OrtStatus *st = ort->CreateTensorWithDataAsOrtValue(
        g_ocr.memInfo, detTensor, 3 * detPlane * sizeof(float),
        detShape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &detIn);
    if (st) {
        ReleaseOrtStatus(ort, st, out->errorMsg, 256);
        LeaveCriticalSection(&g_ocr.cs);
        free(detTensor);
        return FALSE;
    }

    const char *inNames[] = {"x"};
    const char *outNames[] = {"fetch_name_0"};
    st = ort->Run(g_ocr.detSession, NULL, inNames, (const OrtValue *const *)&detIn, 1,
                  outNames, 1, &detOut);
    ort->ReleaseValue(detIn);
    free(detTensor);

    if (st) {
        ReleaseOrtStatus(ort, st, out->errorMsg, 256);
        LeaveCriticalSection(&g_ocr.cs);
        return FALSE;
    }

    float *probMap = NULL;
    st = ort->GetTensorMutableData(detOut, (void **)&probMap);
    if (st || !probMap) {
        if (st) ReleaseOrtStatus(ort, st, out->errorMsg, 256);
        ort->ReleaseValue(detOut);
        LeaveCriticalSection(&g_ocr.cs);
        return FALSE;
    }

    RawBox *rawBoxes = NULL;
    size_t rawCount = 0;
    DBPostProcess(probMap, detW, detH, origW, origH, &rawBoxes, &rawCount);
    ort->ReleaseValue(detOut);

    /* Fallback: if user cropped a tiny single text strip and DB missed, run rec directly */
    if (rawCount == 0 && origW >= 8 && origH >= 8 && origH <= 96) {
        rawBoxes = (RawBox *)malloc(sizeof(RawBox));
        if (rawBoxes) {
            SetRect(&rawBoxes[0].rect, 0, 0, origW, origH);
            rawBoxes[0].score = 1.0f;
            rawBoxes[0].centerY = origH / 2;
            rawCount = 1;
        }
    }

    if (rawCount > 0) {
        out->boxes = (OcrBox *)calloc(rawCount, sizeof(OcrBox));
        if (out->boxes) {
            for (size_t i = 0; i < rawCount; i++) {
                wchar_t *txt = RunRecOnCropLocked(bmp, rawBoxes[i].rect, out->errorMsg, 256);
                if (txt && txt[0]) {
                    out->boxes[out->boxCount].rect = rawBoxes[i].rect;
                    out->boxes[out->boxCount].score = rawBoxes[i].score;
                    out->boxes[out->boxCount].text = txt;
                    out->boxCount++;
                } else {
                    free(txt);
                }
            }
        }
    }
    free(rawBoxes);

    g_ocr.lastUseTick = GetTickCount64();
    LeaveCriticalSection(&g_ocr.cs);

    /* Join lines in reading order */
    size_t totalChars = 1;
    for (size_t i = 0; i < out->boxCount; i++) {
        totalChars += wcslen(out->boxes[i].text) + 4;
    }
    out->fullText = (wchar_t *)calloc(totalChars, sizeof(wchar_t));
    if (out->fullText) {
        size_t pos = 0;
        for (size_t i = 0; i < out->boxCount; i++) {
            if (i > 0) {
                const RECT *prev = &out->boxes[i - 1].rect;
                const RECT *cur  = &out->boxes[i].rect;
                int overlapY = ((prev->bottom < cur->bottom) ? prev->bottom : cur->bottom) -
                               ((prev->top > cur->top) ? prev->top : cur->top);
                int minH = ((prev->bottom - prev->top) < (cur->bottom - cur->top))
                           ? (prev->bottom - prev->top) : (cur->bottom - cur->top);
                if (overlapY > (int)(minH * 0.45f) && cur->left >= prev->left) {
                    out->fullText[pos++] = L' ';
                } else {
                    out->fullText[pos++] = L'\r';
                    out->fullText[pos++] = L'\n';
                }
            }
            size_t len = wcslen(out->boxes[i].text);
            wmemcpy(out->fullText + pos, out->boxes[i].text, len);
            pos += len;
        }
        out->fullText[pos] = L'\0';
    }

    QueryPerformanceCounter(&t1);
    out->elapsedMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    out->success = TRUE;
    return TRUE;
}

void Ocr_FreeResult(OcrResult *res) {
    if (!res) return;
    free(res->fullText);
    if (res->boxes) {
        for (size_t i = 0; i < res->boxCount; i++) {
            free(res->boxes[i].text);
        }
        free(res->boxes);
    }
    ZeroMemory(res, sizeof(*res));
}
