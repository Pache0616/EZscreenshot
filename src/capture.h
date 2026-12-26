/**
 * @file capture.h
 * @brief 多显示器虚拟桌面捕获与基于 Z 序的窗口/子控件探测接口。
 */

#ifndef EZSCREENSHOT_CAPTURE_H
#define EZSCREENSHOT_CAPTURE_H

#include "app.h"

/**
 * @brief 存储于 32 位自顶向下 DIB 中的虚拟桌面快照。
 */
typedef struct CapturedScreen {
    int vx;           /**< 虚拟桌面左上角 X 坐标。 */
    int vy;           /**< 虚拟桌面左上角 Y 坐标。 */
    int width;        /**< 物理像素总宽度。 */
    int height;       /**< 物理像素总高度。 */
    HBITMAP hBitmap;  /**< 32bpp DIB 位图句柄。 */
    uint32_t *pixels; /**< 指向自顶向下 BGRA 像素缓冲的直接指针（Alpha 固定为 0xFF）。 */
} CapturedScreen;

/**
 * @brief 枚举得到的顶层窗口或子控件边界矩形。
 */
typedef struct DetectedRect {
    RECT rect;       /**< 已裁剪到虚拟桌面范围内的矩形。 */
    int parentIndex; /**< 顶层窗口为 -1，子控件为其所属 topWindows 数组下标。 */
} DetectedRect;

/**
 * @brief 按 Z 序（由前到后）排列的桌面可见窗口与子控件快照。
 */
typedef struct WindowTree {
    DetectedRect *topWindows; /**< Z 序由前到后排列的顶层窗口数组。 */
    size_t topCount;
    size_t topCapacity;

    DetectedRect *childRects; /**< 挂载于各顶层窗口下的可见子控件数组。 */
    size_t childCount;
    size_t childCapacity;
} WindowTree;

/**
 * @brief 捕获完整多屏虚拟桌面到 32 位 DIB 位图。
 * @param out 输出结构体，接收位图句柄与像素指针。
 * @return 成功返回 TRUE，失败返回 FALSE。
 */
BOOL Capture_VirtualScreen(CapturedScreen *out);

/**
 * @brief 释放 CapturedScreen 持有的位图资源。
 * @param screen 待释放的截屏快照结构。
 */
void Capture_FreeScreen(CapturedScreen *screen);

/**
 * @brief 枚举桌面可见且未被 DWM Cloaked 的顶层窗口及其子控件。
 * @param tree          输出 WindowTree 结构。
 * @param virtualBounds 虚拟桌面裁剪边界。
 */
void Capture_EnumWindows(WindowTree *tree, const RECT *virtualBounds);

/**
 * @brief 释放 WindowTree 内部动态分配的数组内存。
 * @param tree 待释放的窗口树结构。
 */
void Capture_FreeWindowTree(WindowTree *tree);

/**
 * @brief 根据屏幕坐标查询匹配的控件、窗口或显示器矩形区域。
 * @param tree          已枚举的窗口层次树。
 * @param pt            虚拟桌面坐标下的鼠标位置。
 * @param depthLevel    探测粒度：0=子控件，1=顶层窗口，2=整块显示器。
 * @param virtualBounds 虚拟桌面兜底边界。
 * @param outRect       输出命中的边界矩形。
 * @return 解析到有效矩形返回 TRUE。
 */
BOOL Capture_HitTest(const WindowTree *tree, POINT pt, int depthLevel, const RECT *virtualBounds, RECT *outRect);

#endif /* EZSCREENSHOT_CAPTURE_H */
