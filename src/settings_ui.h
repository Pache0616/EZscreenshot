/**
 * @file settings_ui.h
 * @brief 原生 Win32 设置面板接口（热键、贴图外观与 OCR 内存策略）。
 */

#ifndef EZSCREENSHOT_SETTINGS_UI_H
#define EZSCREENSHOT_SETTINGS_UI_H

#include "app.h"

/**
 * @brief 打开或前置显示设置对话框。
 * @param owner 父窗口句柄。
 */
void Settings_ShowDialog(HWND owner);

/** @return 当前打开的设置窗口句柄，关闭时返回 NULL。 */
HWND Settings_GetHwnd(void);

#endif /* EZSCREENSHOT_SETTINGS_UI_H */
