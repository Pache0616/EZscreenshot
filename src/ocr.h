/**
 * @file ocr.h
 * @brief 按需懒加载离线 PP-OCRv5 ONNX Runtime 识别引擎与结果展示窗接口。
 */

#ifndef EZSCREENSHOT_OCR_H
#define EZSCREENSHOT_OCR_H

#include "app.h"

/**
 * @brief 单条检测并识别出的文本行结果。
 */
typedef struct OcrBox {
    RECT rect;     /**< 源图像坐标系下的文本框范围。 */
    wchar_t *text; /**< 识别出的 UTF-16 文本。 */
    float score;   /**< 检测置信度分数（0..1）。 */
} OcrBox;

/**
 * @brief 单次 OCR 推理汇总结果。
 */
typedef struct OcrResult {
    wchar_t *fullText; /**< 按阅读顺序拼接的多行文本（CRLF 换行）。 */
    OcrBox *boxes;     /**< 文本框数组。 */
    size_t boxCount;
    double elapsedMs;  /**< 总识别耗时（毫秒）。 */
    BOOL success;
    wchar_t errorMsg[256];
} OcrResult;

/** @brief 初始化 OCR 互斥临界区（不会提前加载 DLL 或模型）。 */
void Ocr_Init(void);

/** @brief 卸载模型与 DLL 并销毁 OCR 同步原语。 */
void Ocr_Shutdown(void);

/** @return models/ 下检测、识别模型与词典文件均存在且非空时返回 TRUE。 */
BOOL Ocr_ModelsExist(void);

/**
 * @brief 从 HuggingFace 下载 PP-OCRv5_mobile 模型与字典到 models/ 目录。
 * @param ownerForProgress 可选的所属父窗口句柄。
 * @return 所有模型就绪返回 TRUE。
 */
BOOL Ocr_DownloadModels(HWND ownerForProgress);

/** @return ONNX Runtime 推理会话当前已加载到内存时返回 TRUE。 */
BOOL Ocr_IsLoaded(void);

/** @brief 释放 ONNX Runtime 推理会话并裁剪进程物理工作集内存。 */
void Ocr_UnloadModels(void);

/**
 * @brief 空闲时间超过 idleSec 秒时自动卸载 OCR 模型以回收内存。
 * @param idleSec 空闲秒数阈值（<= 0 时跳过定时回收）。
 */
void Ocr_CheckIdleUnload(int idleSec);

/**
 * @brief 对指定 GpBitmap 同步执行 PP-OCRv5 文本检测与识别。
 * @param bmp 输入位图。
 * @param out 输出结果结构（调用方需调用 Ocr_FreeResult 释放）。
 * @return 成功返回 TRUE。
 */
BOOL Ocr_RecognizeGpBitmap(GpBitmap *bmp, OcrResult *out);

/** @brief 释放 OcrResult 内部的文本框数组与字符串内存。 */
void Ocr_FreeResult(OcrResult *res);

/** @brief 请求系统裁剪当前进程工作集，降低闲置物理内存占用。 */
void Ocr_TrimProcessMemory(void);

/** @return 当前进程物理工作集内存占用（KB）。 */
size_t Ocr_GetWorkingSetKB(void);

/**
 * @brief 打开或刷新可编辑的悬浮 OCR 结果查看窗。
 * @param owner        父窗口句柄。
 * @param res          已完成的 OCR 识别结果。
 * @param anchorScreen 结果窗口期望展示的屏幕锚点坐标。
 */
void Ocr_ShowResultWindow(HWND owner, const OcrResult *res, POINT anchorScreen);

/**
 * @brief 在后台工作线程异步执行 OCR，并在完成后弹出结果窗口。
 * @param notifyOwner   接收 WM_APP_OCR_DONE 消息的主窗口句柄。
 * @param bmp           待识别位图。
 * @param anchorScreen  结果窗口定位锚点。
 * @param takeOwnership 为 TRUE 时由 OCR 线程接管并释放 bmp。
 */
void Ocr_RecognizeAndShowAsync(HWND notifyOwner, GpBitmap *bmp, POINT anchorScreen, BOOL takeOwnership);

/** @brief 在 UI 线程分派处理 WM_APP_OCR_DONE / WM_APP_OCR_DOWNLOADED 消息。 */
void Ocr_HandleMainMessage(UINT msg, LPARAM lParam);

/** @return 当前打开的 OCR 结果窗口句柄，关闭时为 NULL。 */
HWND Ocr_GetResultHwnd(void);

#endif /* EZSCREENSHOT_OCR_H */
