/**
 * @file pin_ui.h
 * @brief 支持 Per-Pixel Alpha 透明度的桌面悬浮贴图窗口管理接口。
 */

#ifndef EZSCREENSHOT_PIN_UI_H
#define EZSCREENSHOT_PIN_UI_H

#include "app.h"

/** @brief 注册悬浮贴图窗口类。 */
void Pin_InitSystem(void);

/** @brief 关闭全部活跃贴图窗口并清理系统资源。 */
void Pin_ShutdownSystem(void);

/**
 * @brief 从 GpBitmap 创建一个置顶悬浮贴图窗口。
 * @param bmp           源位图。
 * @param screenX       期望左上角 X 坐标（传入 CW_USEDEFAULT 则在光标附近居中）。
 * @param screenY       期望左上角 Y 坐标（传入 CW_USEDEFAULT 则在光标附近居中）。
 * @param takeOwnership TRUE 表示由贴图窗口接管并在关闭时释放 bmp。
 * @return 创建成功的贴图窗口句柄，失败返回 NULL。
 */
HWND Pin_CreateFromGpBitmap(GpBitmap *bmp, int screenX, int screenY, BOOL takeOwnership);

/**
 * @brief 从剪贴板图片、复制文件、色值代码或纯文本创建悬浮贴图。
 * @param owner 剪贴板关联窗口句柄。
 * @return 成功创建贴图返回 TRUE。
 */
BOOL Pin_CreateFromClipboard(HWND owner);

/**
 * @brief 弹出文件选择框读取图片并生成悬浮贴图。
 * @param owner 对话框父窗口句柄。
 * @return 成功创建贴图返回 TRUE。
 */
BOOL Pin_CreateFromFileDialog(HWND owner);

/** @brief 销毁所有打开的贴图窗口。 */
void Pin_CloseAll(void);

/**
 * @brief 切换隐藏或显示全部悬浮贴图。
 * @return 切换后的隐藏状态（TRUE=已全部隐藏）。
 */
BOOL Pin_ToggleHideAll(void);

/** @return 当前是否处于全部隐藏贴图状态。 */
BOOL Pin_AreAllHidden(void);

/**
 * @brief 取消所有贴图窗口的鼠标穿透状态。
 * @return 恢复正常鼠标响应的贴图数量。
 */
int Pin_DisableAllClickThrough(void);

/** @brief 切换光标下方/最近贴图的鼠标穿透；若已有穿透窗口则一键全部取消。 */
void Pin_ToggleClickThroughGlobal(void);

/** @return 当前打开的贴图窗口总数。 */
int Pin_GetCount(void);

/** @return 当前处于鼠标穿透状态的贴图数量。 */
int Pin_GetClickThroughCount(void);

#endif /* EZSCREENSHOT_PIN_UI_H */
