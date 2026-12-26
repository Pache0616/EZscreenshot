/**
 * @file main.c
 * @brief 程序入口、Per-Monitor V2 高分屏初始化、INI 配置持久化、托盘与全局热键。
 */

#include "app.h"
#include "capture.h"
#include "image_io.h"
#include "ocr.h"
#include "pin_ui.h"
#include "settings_ui.h"
#include "snip_ui.h"
#include <string.h>

#define MAIN_WND_CLASS     L"EZscreenshotMainWnd"
#define TRAY_UID           1
#define TIMER_MAINTENANCE  1
#define TIMER_DELAYED_SNIP 2

static HINSTANCE g_hInst = NULL;
static HWND      g_mainHwnd = NULL;
static HICON     g_appIcon = NULL;
static ULONG_PTR g_gdipToken = 0;
static UINT      g_wmTaskbarCreated = 0;
static AppConfig g_cfg;
static wchar_t   g_iniPath[MAX_PATH] = {0};
static wchar_t   g_exePath[MAX_PATH] = {0};

typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef HRESULT (WINAPI *PFN_GetDpiForMonitor)(HMONITOR, int, UINT *, UINT *);
typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);

static PFN_GetDpiForMonitor g_pfnGetDpiForMonitor = NULL;
static PFN_GetDpiForWindow  g_pfnGetDpiForWindow = NULL;

/** @brief 开启 Per-Monitor V2 DPI 感知并绑定运行时 DPI 查询 API。 */
static void InitDpiAwareness(void) {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        PFN_SetProcessDpiAwarenessContext pfnSetCtx =
            (PFN_SetProcessDpiAwarenessContext)(void *)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
        if (pfnSetCtx) {
            /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4 */
            if (!pfnSetCtx((HANDLE)(INT_PTR)-4)) {
                /* Fallback to PER_MONITOR_AWARE = (HANDLE)-3 */
                pfnSetCtx((HANDLE)(INT_PTR)-3);
            }
        } else {
            SetProcessDPIAware();
        }
        g_pfnGetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(hUser32, "GetDpiForWindow");
    }

    HMODULE hShcore = LoadLibraryW(L"shcore.dll");
    if (hShcore) {
        g_pfnGetDpiForMonitor = (PFN_GetDpiForMonitor)(void *)GetProcAddress(hShcore, "GetDpiForMonitor");
    }
}

float App_GetDpiScaleForPoint(POINT pt) {
    if (g_pfnGetDpiForMonitor) {
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        UINT dx = 96, dy = 96;
        if (hMon && SUCCEEDED(g_pfnGetDpiForMonitor(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy))) {
            float sc = (float)dx / 96.0f;
            return (sc < 1.0f) ? 1.0f : sc;
        }
    }
    HDC hdc = GetDC(NULL);
    int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(NULL, hdc);
    float sc = (float)dpi / 96.0f;
    return (sc < 1.0f) ? 1.0f : sc;
}

float App_GetDpiScaleForWindow(HWND hwnd) {
    if (hwnd && g_pfnGetDpiForWindow) {
        UINT dpi = g_pfnGetDpiForWindow(hwnd);
        if (dpi >= 96) return (float)dpi / 96.0f;
    }
    POINT pt = {0, 0};
    GetCursorPos(&pt);
    return App_GetDpiScaleForPoint(pt);
}

AppConfig *App_GetConfig(void) {
    return &g_cfg;
}

HWND App_GetMainHwnd(void) {
    return g_mainHwnd;
}

HINSTANCE App_GetInstance(void) {
    return g_hInst;
}

HICON App_GetIcon(void) {
    return g_appIcon;
}

static void InitPaths(void) {
    GetModuleFileNameW(NULL, g_exePath, MAX_PATH);
    wcsncpy(g_iniPath, g_exePath, MAX_PATH - 1);
    g_iniPath[MAX_PATH - 1] = L'\0';
    PathRemoveFileSpecW(g_iniPath);
    PathAppendW(g_iniPath, L"ezscreenshot.ini");
}

static void SetDefaultConfig(void) {
    ZeroMemory(&g_cfg, sizeof(g_cfg));
    g_cfg.hkSnip         = (HotkeyConfig){0, VK_F1};
    g_cfg.hkPaste        = (HotkeyConfig){0, VK_F3};
    g_cfg.hkClickThrough = (HotkeyConfig){MOD_CONTROL | MOD_SHIFT, 'X'};
    g_cfg.hkHidePins     = (HotkeyConfig){MOD_CONTROL | MOD_SHIFT, 'H'};
    g_cfg.defaultPinOpacity = 255;
    g_cfg.showPinBorder     = TRUE;
    g_cfg.colorFormatRgb    = FALSE;
    g_cfg.autoDetectWindows = TRUE;
    g_cfg.launchAtStartup   = FALSE;
    g_cfg.hotkeysPaused     = FALSE;
    g_cfg.ocrIdleUnloadSec  = 20;
    g_cfg.ocrAutoCopy       = FALSE;
}

static BOOL IsStartupRegistryEnabled(void) {
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return FALSE;
    }
    DWORD type = 0, size = 0;
    LONG res = RegQueryValueExW(hKey, APP_NAME, NULL, &type, NULL, &size);
    RegCloseKey(hKey);
    return (res == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ));
}

void App_SetStartupEnabled(BOOL enable) {
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        wchar_t quoted[MAX_PATH + 20];
        swprintf(quoted, MAX_PATH + 20, L"\"%s\" --autostart", g_exePath);
        RegSetValueExW(hKey, APP_NAME, 0, REG_SZ,
                       (const BYTE *)quoted, (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(hKey, APP_NAME);
    }
    RegCloseKey(hKey);
}

static void ReadHotkeyIni(const wchar_t *keyMod, const wchar_t *keyVk, HotkeyConfig *hk) {
    hk->modifiers = (UINT)GetPrivateProfileIntW(L"Hotkeys", keyMod, (INT)hk->modifiers, g_iniPath);
    hk->vk        = (UINT)GetPrivateProfileIntW(L"Hotkeys", keyVk, (INT)hk->vk, g_iniPath);
}

static void WriteHotkeyIni(const wchar_t *keyMod, const wchar_t *keyVk, const HotkeyConfig *hk) {
    wchar_t buf[32];
    swprintf(buf, 32, L"%u", hk->modifiers);
    WritePrivateProfileStringW(L"Hotkeys", keyMod, buf, g_iniPath);
    swprintf(buf, 32, L"%u", hk->vk);
    WritePrivateProfileStringW(L"Hotkeys", keyVk, buf, g_iniPath);
}

void App_LoadConfig(void) {
    SetDefaultConfig();
    if (g_iniPath[0] == L'\0') InitPaths();

    ReadHotkeyIni(L"SnipMod",        L"SnipVk",        &g_cfg.hkSnip);
    ReadHotkeyIni(L"PasteMod",       L"PasteVk",       &g_cfg.hkPaste);
    ReadHotkeyIni(L"PenetrateMod",   L"PenetrateVk",   &g_cfg.hkClickThrough);
    ReadHotkeyIni(L"HidePinsMod",    L"HidePinsVk",    &g_cfg.hkHidePins);

    g_cfg.defaultPinOpacity = GetPrivateProfileIntW(L"General", L"DefaultPinOpacity", 255, g_iniPath);
    if (g_cfg.defaultPinOpacity < 38) g_cfg.defaultPinOpacity = 38;
    if (g_cfg.defaultPinOpacity > 255) g_cfg.defaultPinOpacity = 255;

    g_cfg.showPinBorder     = GetPrivateProfileIntW(L"General", L"ShowPinBorder", 1, g_iniPath) != 0;
    g_cfg.colorFormatRgb    = GetPrivateProfileIntW(L"General", L"ColorFormatRgb", 0, g_iniPath) != 0;
    g_cfg.autoDetectWindows = GetPrivateProfileIntW(L"General", L"AutoDetectWindows", 1, g_iniPath) != 0;
    g_cfg.ocrIdleUnloadSec  = (int)GetPrivateProfileIntW(L"General", L"OcrIdleUnloadSec", 20, g_iniPath);
    g_cfg.ocrAutoCopy       = GetPrivateProfileIntW(L"General", L"OcrAutoCopy", 0, g_iniPath) != 0;
    g_cfg.launchAtStartup   = IsStartupRegistryEnabled();

    GetPrivateProfileStringW(L"General", L"LastSaveDir", L"", g_cfg.lastSaveDir, MAX_PATH, g_iniPath);
}

void App_SaveConfig(void) {
    if (g_iniPath[0] == L'\0') InitPaths();

    WriteHotkeyIni(L"SnipMod",      L"SnipVk",      &g_cfg.hkSnip);
    WriteHotkeyIni(L"PasteMod",     L"PasteVk",     &g_cfg.hkPaste);
    WriteHotkeyIni(L"PenetrateMod", L"PenetrateVk", &g_cfg.hkClickThrough);
    WriteHotkeyIni(L"HidePinsMod",  L"HidePinsVk",  &g_cfg.hkHidePins);

    wchar_t buf[32];
    swprintf(buf, 32, L"%d", g_cfg.defaultPinOpacity);
    WritePrivateProfileStringW(L"General", L"DefaultPinOpacity", buf, g_iniPath);
    WritePrivateProfileStringW(L"General", L"ShowPinBorder", g_cfg.showPinBorder ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"ColorFormatRgb", g_cfg.colorFormatRgb ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"AutoDetectWindows", g_cfg.autoDetectWindows ? L"1" : L"0", g_iniPath);
    swprintf(buf, 32, L"%d", g_cfg.ocrIdleUnloadSec);
    WritePrivateProfileStringW(L"General", L"OcrIdleUnloadSec", buf, g_iniPath);
    WritePrivateProfileStringW(L"General", L"OcrAutoCopy", g_cfg.ocrAutoCopy ? L"1" : L"0", g_iniPath);
    WritePrivateProfileStringW(L"General", L"LastSaveDir", g_cfg.lastSaveDir, g_iniPath);
}

void App_FormatHotkey(const HotkeyConfig *hk, wchar_t *buf, size_t cch) {
    if (!buf || cch == 0) return;
    buf[0] = L'\0';
    if (!hk || hk->vk == 0) {
        wcsncpy(buf, L"未设置", cch - 1);
        buf[cch - 1] = L'\0';
        return;
    }

    if (hk->modifiers & MOD_CONTROL) wcsncat(buf, L"Ctrl+", cch - wcslen(buf) - 1);
    if (hk->modifiers & MOD_ALT)     wcsncat(buf, L"Alt+",  cch - wcslen(buf) - 1);
    if (hk->modifiers & MOD_SHIFT)   wcsncat(buf, L"Shift+", cch - wcslen(buf) - 1);
    if (hk->modifiers & MOD_WIN)     wcsncat(buf, L"Win+",  cch - wcslen(buf) - 1);

    wchar_t keyName[64] = {0};
    UINT scan = MapVirtualKeyW(hk->vk, MAPVK_VK_TO_VSC);
    /* Mark extended keys so GetKeyNameTextW prints arrow/Ins/Del names properly */
    switch (hk->vk) {
        case VK_LEFT: case VK_UP: case VK_RIGHT: case VK_DOWN:
        case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME:
        case VK_INSERT: case VK_DELETE: case VK_DIVIDE:
            scan |= 0x100;
            break;
        default:
            break;
    }
    if (scan == 0 || GetKeyNameTextW((LONG)(scan << 16), keyName, 64) == 0) {
        if (hk->vk >= VK_F1 && hk->vk <= VK_F24) {
            swprintf(keyName, 64, L"F%u", hk->vk - VK_F1 + 1);
        } else if ((hk->vk >= '0' && hk->vk <= '9') || (hk->vk >= 'A' && hk->vk <= 'Z')) {
            swprintf(keyName, 64, L"%c", (wchar_t)hk->vk);
        } else {
            swprintf(keyName, 64, L"Key(0x%X)", hk->vk);
        }
    }
    wcsncat(buf, keyName, cch - wcslen(buf) - 1);
}

static BOOL TryRegisterOne(int id, HotkeyConfig hk, const wchar_t *label, wchar_t *errBuf, size_t errCch) {
    if (hk.vk == 0) return TRUE;
    UINT mods = hk.modifiers | MOD_NOREPEAT;
    if (!RegisterHotKey(g_mainHwnd, id, mods, hk.vk)) {
        wchar_t hkText[64];
        App_FormatHotkey(&hk, hkText, 64);
        wchar_t line[128];
        swprintf(line, 128, L"%s (%s) ", label, hkText);
        wcsncat(errBuf, line, errCch - wcslen(errBuf) - 1);
        return FALSE;
    }
    return TRUE;
}

void App_UnregisterHotkeys(void) {
    if (!g_mainHwnd) return;
    UnregisterHotKey(g_mainHwnd, HOTKEY_SNIP);
    UnregisterHotKey(g_mainHwnd, HOTKEY_SNIP_ALT);
    UnregisterHotKey(g_mainHwnd, HOTKEY_PASTE);
    UnregisterHotKey(g_mainHwnd, HOTKEY_TOGGLE_PENETRATE);
    UnregisterHotKey(g_mainHwnd, HOTKEY_HIDE_PINS);
}

BOOL App_RegisterHotkeys(void) {
    if (!g_mainHwnd) return FALSE;
    App_UnregisterHotkeys();
    if (g_cfg.hotkeysPaused) return TRUE;

    wchar_t conflicts[256] = {0};
    BOOL ok = TRUE;
    ok &= TryRegisterOne(HOTKEY_SNIP,             g_cfg.hkSnip,         L"截屏", conflicts, 256);
    ok &= TryRegisterOne(HOTKEY_PASTE,            g_cfg.hkPaste,        L"贴图", conflicts, 256);
    ok &= TryRegisterOne(HOTKEY_TOGGLE_PENETRATE, g_cfg.hkClickThrough, L"鼠标穿透", conflicts, 256);
    ok &= TryRegisterOne(HOTKEY_HIDE_PINS,        g_cfg.hkHidePins,     L"隐藏贴图", conflicts, 256);

    /* Also register Ctrl+Alt+A as an auxiliary snip shortcut (immune to laptop Fn-F1 lock) */
    if (!(g_cfg.hkSnip.modifiers == (MOD_CONTROL | MOD_ALT) && g_cfg.hkSnip.vk == 'A')) {
        RegisterHotKey(g_mainHwnd, HOTKEY_SNIP_ALT, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'A');
    }

    if (!ok) {
        wchar_t msg[360];
        swprintf(msg, 360, L"以下快捷键被其他程序占用：%s\n也可按 Ctrl+Alt+A 截屏，或在右键“设置”中修改。", conflicts);
        App_ShowTrayBalloon(L"EZscreenshot 快捷键冲突", msg);
    }
    return ok;
}

static void AddOrUpdateTrayIcon(DWORD msgType) {
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = g_mainHwnd;
    nid.uID              = TRAY_UID;
    nid.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon            = g_appIcon;

    wchar_t hkSnip[64], hkPaste[64];
    App_FormatHotkey(&g_cfg.hkSnip, hkSnip, 64);
    App_FormatHotkey(&g_cfg.hkPaste, hkPaste, 64);
    swprintf(nid.szTip, 128, L"EZscreenshot - 截屏(%s) / 贴图(%s)", hkSnip, hkPaste);

    Shell_NotifyIconW(msgType, &nid);
}

static void RemoveTrayIcon(void) {
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g_mainHwnd;
    nid.uID    = TRAY_UID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void App_ShowTrayBalloon(const wchar_t *title, const wchar_t *msg) {
    if (!g_mainHwnd) return;
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize      = sizeof(nid);
    nid.hWnd        = g_mainHwnd;
    nid.uID         = TRAY_UID;
    nid.uFlags      = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcsncpy(nid.szInfoTitle, title ? title : APP_NAME, 63);
    wcsncpy(nid.szInfo, msg ? msg : L"", 255);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

/** @brief 构建并弹出系统托盘右键上下文菜单。 */
static void ShowTrayContextMenu(void) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    wchar_t hkSnip[64], hkPaste[64], itemBuf[128];
    App_FormatHotkey(&g_cfg.hkSnip, hkSnip, 64);
    App_FormatHotkey(&g_cfg.hkPaste, hkPaste, 64);

    swprintf(itemBuf, 128, L"截屏\t%s", hkSnip);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_SNIP, itemBuf);

    swprintf(itemBuf, 128, L"贴图 (来自剪贴板)\t%s", hkPaste);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_PASTE, itemBuf);

    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_OPEN_IMAGE, L"打开图片贴图...");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    int pinCount = Pin_GetCount();
    int penCount = Pin_GetClickThroughCount();

    swprintf(itemBuf, 128, L"%s所有贴图 (%d)", Pin_AreAllHidden() ? L"显示" : L"隐藏", pinCount);
    AppendMenuW(hMenu, MF_STRING | (pinCount == 0 ? MF_GRAYED : 0), IDM_TRAY_TOGGLE_HIDE_PINS, itemBuf);

    if (penCount > 0) {
        swprintf(itemBuf, 128, L"取消所有鼠标穿透 (%d)", penCount);
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_DISABLE_PENETRATE, itemBuf);
    }

    swprintf(itemBuf, 128, L"关闭所有贴图 (%d)", pinCount);
    AppendMenuW(hMenu, MF_STRING | (pinCount == 0 ? MF_GRAYED : 0), IDM_TRAY_CLOSE_ALL_PINS, itemBuf);

    if (Ocr_IsLoaded()) {
        size_t mb = (Ocr_GetWorkingSetKB() + 512) / 1024;
        swprintf(itemBuf, 128, L"释放 OCR 内存 (当前约 %zu MB)", mb);
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_UNLOAD_OCR, itemBuf);
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING | (g_cfg.hotkeysPaused ? MF_CHECKED : 0),
                IDM_TRAY_PAUSE_HOTKEYS, L"暂停全局快捷键");
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_SETTINGS, L"设置...");
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_ABOUT, L"关于 EZscreenshot...");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_EXIT, L"退出");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_mainHwnd);
    UINT cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_mainHwnd, NULL);
    PostMessageW(g_mainHwnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);

    switch (cmd) {
        case IDM_TRAY_SNIP:
            SetTimer(g_mainHwnd, TIMER_DELAYED_SNIP, 140, NULL);
            break;
        case IDM_TRAY_PASTE:
            PostMessageW(g_mainHwnd, WM_APP_TRIGGER_PASTE, 0, 0);
            break;
        case IDM_TRAY_OPEN_IMAGE:
            Pin_CreateFromFileDialog(g_mainHwnd);
            break;
        case IDM_TRAY_TOGGLE_HIDE_PINS:
            Pin_ToggleHideAll();
            break;
        case IDM_TRAY_DISABLE_PENETRATE:
            Pin_DisableAllClickThrough();
            break;
        case IDM_TRAY_CLOSE_ALL_PINS:
            Pin_CloseAll();
            break;
        case IDM_TRAY_UNLOAD_OCR:
            Ocr_UnloadModels();
            break;
        case IDM_TRAY_PAUSE_HOTKEYS:
            g_cfg.hotkeysPaused = !g_cfg.hotkeysPaused;
            if (g_cfg.hotkeysPaused) App_UnregisterHotkeys();
            else App_RegisterHotkeys();
            break;
        case IDM_TRAY_SETTINGS:
            Settings_ShowDialog(g_mainHwnd);
            break;
        case IDM_TRAY_ABOUT: {
            wchar_t hk1[64], hk2[64], hk3[64], hk4[64], about[600];
            App_FormatHotkey(&g_cfg.hkSnip, hk1, 64);
            App_FormatHotkey(&g_cfg.hkPaste, hk2, 64);
            App_FormatHotkey(&g_cfg.hkClickThrough, hk3, 64);
            App_FormatHotkey(&g_cfg.hkHidePins, hk4, 64);
            swprintf(about, 600,
                     L"EZscreenshot v%s (纯 C 语言 / Win32 + GDI+ / PP-OCRv5)\n\n"
                     L"核心操作：\n"
                     L"• %s：截屏（自动探测窗口 / 放大镜取色 / 标注打码 / O 键 OCR）\n"
                     L"• %s：贴图（支持剪贴板图片、文件、文字与色值卡片）\n"
                     L"• %s：开关鼠标穿透\n"
                     L"• %s：隐藏或显示全部贴图\n\n"
                     L"贴图操作：\n"
                     L"• 滚轮缩放 · Ctrl+滚轮调透明度 · 双击缩略图 · O 识别文字 · C 取色 · Esc/中键关闭",
                     APP_VERSION, hk1, hk2, hk3, hk4);
            MessageBoxW(g_mainHwnd, about, L"关于 EZscreenshot", MB_OK | MB_ICONINFORMATION);
            break;
        }
        case IDM_TRAY_EXIT:
            DestroyWindow(g_mainHwnd);
            break;
        default:
            break;
    }
}

/** @brief 隐藏主消息/托盘宿主窗口的窗口过程。 */
static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_wmTaskbarCreated && msg == g_wmTaskbarCreated) {
        AddOrUpdateTrayIcon(NIM_ADD);
        return 0;
    }

    switch (msg) {
        case WM_HOTKEY:
            switch (wParam) {
                case HOTKEY_SNIP:
                case HOTKEY_SNIP_ALT:
                    Snip_Start();
                    break;
                case HOTKEY_PASTE:
                    if (!Snip_IsActive()) {
                        if (!Pin_CreateFromClipboard(hwnd)) {
                            App_ShowTrayBalloon(L"EZscreenshot", L"剪贴板中没有可贴图的图片、文本或颜色代码。");
                        }
                    }
                    break;
                case HOTKEY_TOGGLE_PENETRATE:
                    Pin_ToggleClickThroughGlobal();
                    break;
                case HOTKEY_HIDE_PINS:
                    Pin_ToggleHideAll();
                    break;
                default:
                    break;
            }
            return 0;

        case WM_APP_TRAY:
            switch (LOWORD(lParam)) {
                case WM_LBUTTONUP:
                    SetTimer(hwnd, TIMER_DELAYED_SNIP, 140, NULL);
                    break;
                case WM_RBUTTONUP:
                case WM_CONTEXTMENU:
                    ShowTrayContextMenu();
                    break;
                default:
                    break;
            }
            return 0;

        case WM_APP_TRIGGER_SNIP:
            Snip_Start();
            return 0;

        case WM_APP_TRIGGER_PASTE:
            Pin_CreateFromClipboard(hwnd);
            return 0;

        case WM_APP_OCR_DONE:
            Ocr_HandleMainMessage(msg, lParam);
            return 0;

        case WM_TIMER:
            if (wParam == TIMER_DELAYED_SNIP) {
                KillTimer(hwnd, TIMER_DELAYED_SNIP);
                Snip_Start();
                return 0;
            }
            if (wParam == TIMER_MAINTENANCE) {
                Ocr_CheckIdleUnload(g_cfg.ocrIdleUnloadSec);
                return 0;
            }
            break;

        case WM_DESTROY:
            KillTimer(hwnd, TIMER_DELAYED_SNIP);
            KillTimer(hwnd, TIMER_MAINTENANCE);
            App_UnregisterHotkeys();
            Snip_Cancel();
            Pin_ShutdownSystem();
            Ocr_Shutdown();
            RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/** @brief Win32 Unicode GUI 入口点，负责单实例互斥检查与主消息循环。 */
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)nCmdShow;

    InitDpiAwareness();

    HANDLE hMutex = CreateMutexW(NULL, TRUE, L"EZscreenshot_SingleInstance_Mutex");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(MAIN_WND_CLASS, NULL);
        if (existing) {
            if (lpCmdLine && wcsstr(lpCmdLine, L"--paste")) {
                PostMessageW(existing, WM_APP_TRIGGER_PASTE, 0, 0);
            } else {
                PostMessageW(existing, WM_APP_TRIGGER_SNIP, 0, 0);
            }
        }
        CloseHandle(hMutex);
        return 0;
    }

    g_hInst = hInstance;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc = {
        sizeof(icc),
        ICC_HOTKEY_CLASS | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES
    };
    InitCommonControlsEx(&icc);

    GdiplusStartupInput gdipInput;
    ZeroMemory(&gdipInput, sizeof(gdipInput));
    gdipInput.GdiplusVersion = 1;
    if (GdiplusStartup(&g_gdipToken, &gdipInput, NULL) != Ok) {
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 1;
    }

    InitPaths();
    App_LoadConfig();

    g_appIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    if (!g_appIcon) g_appIcon = LoadIconW(NULL, IDI_APPLICATION);
    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = MainWndProc;
    wc.hInstance     = hInstance;
    wc.hIcon         = g_appIcon;
    wc.lpszClassName = MAIN_WND_CLASS;
    if (!RegisterClassExW(&wc)) {
        GdiplusShutdown(g_gdipToken);
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 1;
    }

    g_mainHwnd = CreateWindowExW(
        0, MAIN_WND_CLASS, APP_NAME,
        WS_OVERLAPPEDWINDOW,
        0, 0, 0, 0,
        NULL, NULL, hInstance, NULL);

    if (!g_mainHwnd) {
        GdiplusShutdown(g_gdipToken);
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 1;
    }

    Ocr_Init();
    Pin_InitSystem();
    AddOrUpdateTrayIcon(NIM_ADD);
    App_RegisterHotkeys();
    SetTimer(g_mainHwnd, TIMER_MAINTENANCE, 5000, NULL);
    Ocr_TrimProcessMemory();

    if (lpCmdLine && wcsstr(lpCmdLine, L"--snip")) {
        PostMessageW(g_mainHwnd, WM_APP_TRIGGER_SNIP, 0, 0);
    } else if (lpCmdLine && wcsstr(lpCmdLine, L"--paste")) {
        PostMessageW(g_mainHwnd, WM_APP_TRIGGER_PASTE, 0, 0);
    } else if (lpCmdLine && (wcsstr(lpCmdLine, L"--autostart") || wcsstr(lpCmdLine, L"--tray"))) {
        /* Silent background startup */
    } else {
        wchar_t hk1[64], hk2[64], welcome[180];
        App_FormatHotkey(&g_cfg.hkSnip, hk1, 64);
        App_FormatHotkey(&g_cfg.hkPaste, hk2, 64);
        swprintf(welcome, 180, L"已在后台运行：%s 或 Ctrl+Alt+A 截屏，%s 贴图，点击托盘图标可快速截屏。", hk1, hk2);
        App_ShowTrayBalloon(L"EZscreenshot 已启动", welcome);
        SetTimer(g_mainHwnd, TIMER_DELAYED_SNIP, 150, NULL);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        HWND hSettings = Settings_GetHwnd();
        if (hSettings && IsDialogMessageW(hSettings, &msg)) {
            continue;
        }
        HWND hOcr = Ocr_GetResultHwnd();
        if (hOcr && IsDialogMessageW(hOcr, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(g_gdipToken);
    if (hMutex) CloseHandle(hMutex);
    CoUninitialize();
    return (int)msg.wParam;
}
