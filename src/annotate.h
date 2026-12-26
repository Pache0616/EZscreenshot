/**
 * @file annotate.h
 * @brief 结构化矢量标注图元、双模式马赛克渲染及撤销/重做栈。
 */

#ifndef EZSCREENSHOT_ANNOTATE_H
#define EZSCREENSHOT_ANNOTATE_H

#include "app.h"

/**
 * @brief 截屏标注工具类型。
 */
typedef enum AnnotTool {
    TOOL_NONE = 0,
    TOOL_RECT,
    TOOL_ELLIPSE,
    TOOL_ARROW,
    TOOL_BRUSH,
    TOOL_HIGHLIGHTER,
    TOOL_MOSAIC,
    TOOL_TEXT,
    TOOL_STEP
} AnnotTool;

/**
 * @brief 截屏缓冲坐标系下的 2D 采样点。
 */
typedef struct AnnotPoint {
    float x;
    float y;
} AnnotPoint;

/**
 * @brief 单个矢量图形、文本、序号或马赛克标注项。
 */
typedef struct AnnotationItem {
    AnnotTool tool;
    ARGB color;
    float strokeWidth;    /**< 描边线宽（像素）。 */
    float fontSize;       /**< TOOL_TEXT 为字号，TOOL_STEP 为圆章半径。 */
    float x0, y0, x1, y1; /**< 起止包围坐标（截屏缓冲坐标系）。 */
    AnnotPoint *points;   /**< 自由路径点集（画笔、荧光笔、涂抹马赛克）。 */
    size_t pointCount;
    size_t pointCap;
    wchar_t *text;        /**< TOOL_TEXT 持有的 UTF-16 字符串。 */
    int stepNumber;       /**< TOOL_STEP 的从 1 开始递增序号。 */
} AnnotationItem;

/**
 * @brief 同时管理生效标注与重做尾部记录的动态历史栈。
 */
typedef struct AnnotationList {
    AnnotationItem *items;
    size_t count;          /**< 当前生效标注条数 [0..count-1]。 */
    size_t maxCount;       /**< 含可重做记录的总条数 [count..maxCount-1]。 */
    size_t capacity;
    int nextStepNumber;    /**< 下一个自动递增圆章序号。 */
} AnnotationList;

/** @brief 初始化空的标注列表。 */
void Annot_InitList(AnnotationList *list);

/** @brief 释放标注列表及其全部内部元素内存。 */
void Annot_FreeList(AnnotationList *list);

/** @brief 清空标注记录但保留底层数组容量。 */
void Annot_ClearList(AnnotationList *list);

/**
 * @brief 深拷贝并压入一条已完成的标注项（同时丢弃重做尾部）。
 * @param list 目标标注列表。
 * @param item 待深拷贝压入的标注项。
 * @return 成功返回 TRUE。
 */
BOOL Annot_PushItem(AnnotationList *list, const AnnotationItem *item);

/** @brief 释放临时 AnnotationItem 内部持有的 points/text 内存。 */
void Annot_FreeItem(AnnotationItem *item);

/**
 * @brief 向自由笔迹追加采样点（自动过滤亚像素重复点）。
 * @param item 目标自由路径标注项。
 * @param x    缓冲像素 X 坐标。
 * @param y    缓冲像素 Y 坐标。
 * @return 成功返回 TRUE。
 */
BOOL Annot_AppendPoint(AnnotationItem *item, float x, float y);

/** @return 当前存在可撤销标注时返回 TRUE。 */
BOOL Annot_CanUndo(const AnnotationList *list);

/** @return 当前存在可重做标注时返回 TRUE。 */
BOOL Annot_CanRedo(const AnnotationList *list);

/** @brief 撤销最近一条标注操作。 */
BOOL Annot_Undo(AnnotationList *list);

/** @brief 重做最近一次撤销的标注操作。 */
BOOL Annot_Redo(AnnotationList *list);

/** @return 根据当前生效的 TOOL_STEP 记录计算下一个序号值。 */
int Annot_GetNextStepNumber(const AnnotationList *list);

/**
 * @brief 将单条标注渲染到已有 GDI+ 上下文或底层像素缓冲上。
 * @param gfx          绑定到 targetPixels 的 GpGraphics 上下文。
 * @param targetPixels 32bpp BGRA 像素缓冲（TOOL_MOSAIC 直接原地修改此缓冲）。
 * @param stridePixels targetPixels 的每行像素步长。
 * @param imgW         目标区域宽度。
 * @param imgH         目标区域高度。
 * @param item         待绘制的标注项。
 * @param offsetX      targetPixels 相对完整截屏缓冲的 X 偏移。
 * @param offsetY      targetPixels 相对完整截屏缓冲的 Y 偏移。
 */
void Annot_RenderItem(GpGraphics *gfx, uint32_t *targetPixels, int stridePixels, int imgW, int imgH,
                      const AnnotationItem *item, int offsetX, int offsetY);

/**
 * @brief 将底图选区、已提交标注与可选草稿合成为新的 GpBitmap。
 * @param srcW      完整抓屏宽度。
 * @param srcH      完整抓屏高度。
 * @param srcPixels 完整抓屏 BGRA 像素数组。
 * @param cropRect  选区矩形。
 * @param list      已提交标注列表。
 * @param draftItem 可选的绘制中草稿项（可为 NULL）。
 * @return 新分配的合成 GpBitmap，失败返回 NULL。
 */
GpBitmap *Annot_RenderRegionToGpBitmap(int srcW, int srcH, const uint32_t *srcPixels,
                                       RECT cropRect, const AnnotationList *list,
                                       const AnnotationItem *draftItem);

/**
 * @brief 将底图选区与标注直接合成写入调用方提供的 32bpp DIB 缓冲。
 * @param srcW               完整抓屏宽度。
 * @param srcH               完整抓屏高度。
 * @param srcPixels          完整抓屏 BGRA 像素数组。
 * @param cropRect           选区矩形。
 * @param list               已提交标注列表。
 * @param draftItem          可选的绘制中草稿项（可为 NULL）。
 * @param targetPixels       目标 32bpp 像素缓冲。
 * @param targetStridePixels 目标缓冲每行像素步长。
 */
void Annot_RenderRegionToDIB32(int srcW, int srcH, const uint32_t *srcPixels,
                               RECT cropRect, const AnnotationList *list,
                               const AnnotationItem *draftItem,
                               uint32_t *targetPixels, int targetStridePixels);

#endif /* EZSCREENSHOT_ANNOTATE_H */
