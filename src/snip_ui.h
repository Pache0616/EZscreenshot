/**
 * @file snip_ui.h
 * @brief 全屏交互式截屏遮罩、像素放大镜与悬浮标注工具栏接口。
 */

#ifndef EZSCREENSHOT_SNIP_UI_H
#define EZSCREENSHOT_SNIP_UI_H

#include "app.h"

/**
 * @brief 捕获当前虚拟桌面并开启全屏交互截屏遮罩。
 * @return 遮罩激活成功返回 TRUE，抓屏失败返回 FALSE。
 */
BOOL Snip_Start(void);

/** @return 截屏遮罩当前处于打开状态时返回 TRUE。 */
BOOL Snip_IsActive(void);

/** @brief 退出截屏遮罩并立即释放全屏缓冲资源。 */
void Snip_Cancel(void);

#ifdef EZP_TEST
/** @brief 单元测试专用：在无头环境中构造合成帧启动截屏状态机。 */
BOOL Snip_TestStartSynthetic(int w, int h);
/** @brief 单元测试专用：获取当前截屏遮罩窗口句柄。 */
HWND Snip_TestGetHwnd(void);
/** @brief 单元测试专用：读取当前选区、状态、工具栏区域与标注数量。 */
BOOL Snip_TestGetSelection(RECT *outSel, BOOL *outIsSelected, RECT *outToolbar, int *outAnnotCount);
/** @brief 单元测试专用：按工具栏按钮索引模拟点击。 */
void Snip_TestClickToolbarBtn(int index);
#endif

#endif /* EZSCREENSHOT_SNIP_UI_H */
