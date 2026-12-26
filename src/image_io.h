/**
 * @file image_io.h
 * @brief 32 位 DIB 工具、马赛克像素滤波、GDI+ 文件编解码与多格式剪贴板读写。
 */

#ifndef EZSCREENSHOT_IMAGE_IO_H
#define EZSCREENSHOT_IMAGE_IO_H

#include "app.h"

/**
 * @brief 创建 32bpp 自顶向下 DIB Section。
 * @param w         图像宽度（像素）。
 * @param h         图像高度（像素）。
 * @param outPixels 可选输出参数，接收原始 BGRA 像素缓冲地址。
 * @return 新建的 HBITMAP（由调用方释放），失败返回 NULL。
 */
HBITMAP Img_CreateDIB32(int w, int h, uint32_t **outPixels);

/**
 * @brief 将 32bpp 自顶向下 BGRA 像素缓冲复制为独立的 GDI+ ARGB 位图。
 * @param w          宽度（像素）。
 * @param h          高度（像素）。
 * @param bgraPixels 源像素数组（行跨度 = w * 4 字节）。
 * @return 新分配的 GpBitmap，失败返回 NULL。
 */
GpBitmap *Img_CreateGpBitmapFromDIB32(int w, int h, const uint32_t *bgraPixels);

/**
 * @brief 从 32bpp BGRA 缓冲中裁剪指定矩形区域为独立 GDI+ 位图。
 * @param srcW      源缓冲宽度。
 * @param srcH      源缓冲高度。
 * @param srcPixels 源 BGRA 像素缓冲。
 * @param cropRect  裁剪矩形（自动夹取到源图范围）。
 * @return 新分配的 GpBitmap，区域无效或失败返回 NULL。
 */
GpBitmap *Img_CloneCropDIB32(int srcW, int srcH, const uint32_t *srcPixels, RECT cropRect);

/**
 * @brief 在 32bpp BGRA 缓冲上执行网格对齐的像素块均值马赛克。
 * @param pixels       目标像素缓冲。
 * @param stridePixels 每行像素步长。
 * @param imgW         缓冲宽度。
 * @param imgH         缓冲高度。
 * @param rect         需要打码的区域。
 * @param blockSize    马赛克方块边长（像素）。
 */
void Img_ApplyMosaicToBuffer(uint32_t *pixels, int stridePixels, int imgW, int imgH,
                             RECT rect, int blockSize);

/**
 * @brief 将 GpBitmap 同时以无损 PNG 和 CF_DIB 格式写入 Windows 剪贴板。
 * @param owner 剪贴板关联窗口句柄。
 * @param bmp   源位图。
 * @return 至少写入一种图像格式时返回 TRUE。
 */
BOOL Img_CopyGpBitmapToClipboard(HWND owner, GpBitmap *bmp);

/**
 * @brief 将 UTF-16 文本写入 Windows 剪贴板（CF_UNICODETEXT）。
 * @param owner 剪贴板关联窗口句柄。
 * @param text  以空字符结尾的宽字符串。
 * @return 成功返回 TRUE。
 */
BOOL Img_CopyTextToClipboard(HWND owner, const wchar_t *text);

/**
 * @brief 解析十六进制或 CSS 色值字符串（#RGB/#RRGGBB/#AARRGGBB/rgb()/rgba()/r,g,b）。
 * @param text 输入字符串。
 * @param outA 可选输出 Alpha（0..255）。
 * @param outR 可选输出 Red（0..255）。
 * @param outG 可选输出 Green（0..255）。
 * @param outB 可选输出 Blue（0..255）。
 * @return 解析为合法色值返回 TRUE。
 */
BOOL Img_ParseColorString(const wchar_t *text, uint8_t *outA, uint8_t *outR, uint8_t *outG, uint8_t *outB);

/**
 * @brief 将色值渲染为带色块与 HEX/RGB 标签的色卡位图。
 * @param a        Alpha 分量。
 * @param r        Red 分量。
 * @param g        Green 分量。
 * @param b        Blue 分量。
 * @param dpiScale 目标显示器 DPI 缩放倍率。
 * @return 新分配的 GpBitmap，失败返回 NULL。
 */
GpBitmap *Img_CreateColorCardBitmap(uint8_t a, uint8_t r, uint8_t g, uint8_t b, float dpiScale);

/**
 * @brief 将纯文本自动换行渲染为文字便签贴图卡片。
 * @param text     UTF-16 文本内容。
 * @param dpiScale 目标显示器 DPI 缩放倍率。
 * @return 新分配的 GpBitmap，失败返回 NULL。
 */
GpBitmap *Img_CreateTextCardBitmap(const wchar_t *text, float dpiScale);

/**
 * @brief 从剪贴板读取图像（支持图片、拖放文件或自动渲染色卡/文字卡片）。
 * @param owner         剪贴板关联窗口句柄。
 * @param outIsCard     可选标志位，由色值/文本自动渲染成卡片时置为 TRUE。
 * @param outSourceInfo 可选缓冲区，CF_HDROP 模式下输出源文件路径。
 * @param infoCch       outSourceInfo 的宽字符容量。
 * @return 新分配的 GpBitmap，剪贴板无支持内容时返回 NULL。
 */
GpBitmap *Img_LoadFromClipboard(HWND owner, BOOL *outIsCard, wchar_t *outSourceInfo, size_t infoCch);

/**
 * @brief 从磁盘加载图像文件并转为独立 32bpp ARGB GpBitmap。
 * @param path 文件路径（支持 PNG、JPG、BMP、GIF、TIFF、ICO）。
 * @return 新分配的 GpBitmap，失败返回 NULL。
 */
GpBitmap *Img_LoadFromFile(const wchar_t *path);

/**
 * @brief 按扩展名（.png/.jpg/.bmp）将 GpBitmap 编码保存到磁盘。
 * @param bmp  源位图。
 * @param path 目标文件路径。
 * @return 成功返回 TRUE。
 */
BOOL Img_SaveToFile(GpBitmap *bmp, const wchar_t *path);

/**
 * @brief 弹出系统保存文件对话框并导出 GpBitmap。
 * @param owner    父窗口句柄。
 * @param bmp      待导出的位图。
 * @param inOutDir 默认起始目录缓冲，保存成功后更新为所选目录。
 * @param dirCch   inOutDir 宽字符容量。
 * @return 用户确认保存且写入成功返回 TRUE。
 */
BOOL Img_SaveDialogAndExport(HWND owner, GpBitmap *bmp, wchar_t *inOutDir, size_t dirCch);

/**
 * @brief 弹出打开文件对话框供用户选择图片文件。
 * @param owner   父窗口句柄。
 * @param outPath 接收选中路径的缓冲区。
 * @param pathCch outPath 宽字符容量。
 * @return 成功选择文件返回 TRUE。
 */
BOOL Img_OpenFileDialog(HWND owner, wchar_t *outPath, size_t pathCch);

#endif /* EZSCREENSHOT_IMAGE_IO_H */
