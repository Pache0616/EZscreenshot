/**
 * @file app.h
 * @brief 应用全局常量、配置结构与核心公共服务接口。
 */

#ifndef EZSCREENSHOT_APP_H
#define EZSCREENSHOT_APP_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif

#include <windows.h>
#include <ole2.h>
#include <objidl.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <gdiplus/gdiplus.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define APP_NAME    L"EZscreenshot"
#define APP_VERSION L"1.0.0"

#define IDI_APP_ICON 101

/** @name 自定义窗口消息 */
/**@{*/
#define WM_APP_TRAY            (WM_APP + 1)
#define WM_APP_TRIGGER_SNIP    (WM_APP + 2)
#define WM_APP_TRIGGER_PASTE   (WM_APP + 3)
#define WM_APP_PIN_CLOSED      (WM_APP + 4)
#define WM_APP_OPEN_SETTINGS   (WM_APP + 5)
#define WM_APP_OCR_DONE        (WM_APP + 6)
#define WM_APP_OCR_DOWNLOADED  (WM_APP + 7)
/**@}*/

/** @name 全局快捷键 ID */
/**@{*/
#define HOTKEY_SNIP             1
#define HOTKEY_PASTE            2
#define HOTKEY_TOGGLE_PENETRATE 3
#define HOTKEY_HIDE_PINS        4
#define HOTKEY_SNIP_ALT         5
/**@}*/

/** @name 托盘右键菜单命令 ID */
/**@{*/
#define IDM_TRAY_SNIP              1001
#define IDM_TRAY_PASTE             1002
#define IDM_TRAY_OPEN_IMAGE        1003
#define IDM_TRAY_PAUSE_HOTKEYS     1004
#define IDM_TRAY_TOGGLE_HIDE_PINS  1005
#define IDM_TRAY_DISABLE_PENETRATE 1006
#define IDM_TRAY_CLOSE_ALL_PINS    1007
#define IDM_TRAY_UNLOAD_OCR        1008
#define IDM_TRAY_SETTINGS          1009
#define IDM_TRAY_ABOUT             1010
#define IDM_TRAY_EXIT              1011
/**@}*/

/**
 * @brief 全局快捷键组合配置。
 */
typedef struct HotkeyConfig {
    UINT modifiers; /**< Win32 修饰键标志（MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN）。 */
    UINT vk;        /**< 虚拟键码，未绑定时为 0。 */
} HotkeyConfig;

/**
 * @brief 持久化到 ezscreenshot.ini 的用户配置项。
 */
typedef struct AppConfig {
    HotkeyConfig hkSnip;
    HotkeyConfig hkPaste;
    HotkeyConfig hkClickThrough;
    HotkeyConfig hkHidePins;
    int defaultPinOpacity;      /**< 贴图默认不透明度（38..255）。 */
    BOOL showPinBorder;         /**< 贴图非悬停状态是否显示细边框。 */
    BOOL colorFormatRgb;        /**< FALSE 为 #RRGGBB，TRUE 为 rgb(r, g, b)。 */
    BOOL autoDetectWindows;     /**< 截屏悬停时是否自动探测窗口与控件。 */
    BOOL launchAtStartup;       /**< 是否开机自动启动。 */
    BOOL hotkeysPaused;         /**< 是否临时暂停全局快捷键。 */
    int ocrIdleUnloadSec;       /**< OCR 空闲释放秒数：0=立即释放，>0=延迟释放，-1=常驻。 */
    BOOL ocrAutoCopy;           /**< OCR 识别完成后是否自动复制结果文本。 */
    wchar_t lastSaveDir[MAX_PATH];
} AppConfig;

/** @return 可变全局配置单例指针。 */
AppConfig *App_GetConfig(void);

/** @brief 从 ezscreenshot.ini 读取配置（缺失时回落默认值）。 */
void App_LoadConfig(void);

/** @brief 将当前配置保存到 ezscreenshot.ini。 */
void App_SaveConfig(void);

/**
 * @brief 在主消息窗口注册全部已启用的全局快捷键。
 * @return 用户配置的热键全部注册无冲突时返回 TRUE。
 */
BOOL App_RegisterHotkeys(void);

/** @brief 注销全部全局快捷键。 */
void App_UnregisterHotkeys(void);

/**
 * @brief 启用或取消当前用户的 Windows 开机自启注册表项。
 * @param enable TRUE 注册开机启动，FALSE 删除启动项。
 */
void App_SetStartupEnabled(BOOL enable);

/** @return 隐藏主消息窗口句柄。 */
HWND App_GetMainHwnd(void);

/** @return 当前进程实例句柄 HINSTANCE。 */
HINSTANCE App_GetInstance(void);

/** @return 主程序图标句柄。 */
HICON App_GetIcon(void);

/**
 * @brief 通过系统托盘气泡显示提示消息。
 * @param title 气泡标题。
 * @param msg   气泡正文内容。
 */
void App_ShowTrayBalloon(const wchar_t *title, const wchar_t *msg);

/**
 * @brief 查询指定屏幕坐标所在显示器的有效 DPI 缩放倍率。
 * @param pt 虚拟桌面坐标系下的屏幕点。
 * @return DPI 缩放倍率（>= 1.0f，1.0f 对应 96 DPI）。
 */
float App_GetDpiScaleForPoint(POINT pt);

/**
 * @brief 查询指定窗口所在显示器的有效 DPI 缩放倍率。
 * @param hwnd 目标窗口句柄。
 * @return DPI 缩放倍率（>= 1.0f，1.0f 对应 96 DPI）。
 */
float App_GetDpiScaleForWindow(HWND hwnd);

/**
 * @brief 将 HotkeyConfig 格式化为可读快捷键文本（如 "Ctrl+Shift+X"）。
 * @param hk  待格式化的快捷键配置。
 * @param buf 输出宽字符缓冲区。
 * @param cch buf 的宽字符容量。
 */
void App_FormatHotkey(const HotkeyConfig *hk, wchar_t *buf, size_t cch);

#endif /* EZSCREENSHOT_APP_H */
