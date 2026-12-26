/**
 * @file settings_ui.c
 * @brief Win32 原生设置窗口，管理快捷键、贴图外观与 OCR 内存回收策略。
 */

#include "settings_ui.h"

#define SETTINGS_WND_CLASS L"EZscreenshotSettingsWnd"

enum {
    IDC_HK_SNIP = 4001,
    IDC_HK_PASTE,
    IDC_HK_PENETRATE,
    IDC_HK_HIDE,
    IDC_SLIDER_OPACITY,
    IDC_LBL_OPACITY_VAL,
    IDC_CHK_BORDER,
    IDC_CHK_AUTODETECT,
    IDC_CHK_RGB,
    IDC_CHK_STARTUP,
    IDC_CMB_OCR_UNLOAD,
    IDC_CHK_OCR_AUTOCOPY,
    IDC_BTN_RESET,
    IDC_BTN_OK,
    IDC_BTN_CANCEL
};

static HWND g_settingsHwnd = NULL;
static HFONT g_settingsFont = NULL;

static UINT ModToHotkeyf(UINT mod) {
    UINT f = 0;
    if (mod & MOD_CONTROL) f |= HOTKEYF_CONTROL;
    if (mod & MOD_SHIFT)   f |= HOTKEYF_SHIFT;
    if (mod & MOD_ALT)     f |= HOTKEYF_ALT;
    return f;
}

static UINT HotkeyfToMod(UINT f) {
    UINT mod = 0;
    if (f & HOTKEYF_CONTROL) mod |= MOD_CONTROL;
    if (f & HOTKEYF_SHIFT)   mod |= MOD_SHIFT;
    if (f & HOTKEYF_ALT)     mod |= MOD_ALT;
    return mod;
}

static void SetHotkeyCtrlValue(HWND hCtrl, HotkeyConfig hk) {
    WPARAM val = MAKEWORD((BYTE)(hk.vk & 0xFFu), (BYTE)(ModToHotkeyf(hk.modifiers) & 0xFFu));
    SendMessageW(hCtrl, HKM_SETHOTKEY, val, 0);
}

static HotkeyConfig GetHotkeyCtrlValue(HWND hCtrl) {
    LRESULT res = SendMessageW(hCtrl, HKM_GETHOTKEY, 0, 0);
    HotkeyConfig hk;
    hk.vk = LOBYTE(LOWORD(res));
    hk.modifiers = HotkeyfToMod(HIBYTE(LOWORD(res)));
    return hk;
}

static void ApplyFont(HWND hCtrl) {
    if (g_settingsFont && hCtrl) {
        SendMessageW(hCtrl, WM_SETFONT, (WPARAM)g_settingsFont, TRUE);
    }
}

static int S(int px, float scale) {
    return (int)(px * scale + 0.5f);
}

/** @brief 设置对话框窗口过程，处理控件交互与配置读写。 */
static LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            float sc = App_GetDpiScaleForWindow(hwnd);
            g_settingsFont = CreateFontW(-S(14, sc), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

            AppConfig *cfg = App_GetConfig();
            int lx = S(20, sc);
            int cx = S(165, sc);
            int cw = S(210, sc);
            int y  = S(20, sc);
            int rowH = S(34, sc);

            const struct { int id; const wchar_t *label; HotkeyConfig hk; } hkRows[4] = {
                {IDC_HK_SNIP,      L"截屏快捷键:",     cfg->hkSnip},
                {IDC_HK_PASTE,     L"贴图快捷键:",     cfg->hkPaste},
                {IDC_HK_PENETRATE, L"鼠标穿透切换:",   cfg->hkClickThrough},
                {IDC_HK_HIDE,      L"隐藏/显示贴图:",  cfg->hkHidePins}
            };

            for (int i = 0; i < 4; i++) {
                HWND lbl = CreateWindowExW(0, L"STATIC", hkRows[i].label,
                                           WS_CHILD | WS_VISIBLE,
                                           lx, y + S(4, sc), S(140, sc), S(22, sc),
                                           hwnd, NULL, App_GetInstance(), NULL);
                ApplyFont(lbl);

                HWND hkCtrl = CreateWindowExW(0, HOTKEY_CLASSW, L"",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER,
                                              cx, y, cw, S(26, sc),
                                              hwnd, (HMENU)(UINT_PTR)hkRows[i].id, App_GetInstance(), NULL);
                ApplyFont(hkCtrl);
                SetHotkeyCtrlValue(hkCtrl, hkRows[i].hk);
                y += rowH;
            }

            y += S(6, sc);
            HWND lblAlpha = CreateWindowExW(0, L"STATIC", L"默认贴图透明度:",
                                            WS_CHILD | WS_VISIBLE,
                                            lx, y + S(4, sc), S(140, sc), S(22, sc),
                                            hwnd, NULL, App_GetInstance(), NULL);
            ApplyFont(lblAlpha);

            HWND hSlider = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_AUTOTICKS,
                                           cx, y, S(160, sc), S(28, sc),
                                           hwnd, (HMENU)IDC_SLIDER_OPACITY, App_GetInstance(), NULL);
            SendMessageW(hSlider, TBM_SETRANGE, TRUE, MAKELPARAM(20, 100));
            SendMessageW(hSlider, TBM_SETTICFREQ, 20, 0);
            int pct = (cfg->defaultPinOpacity * 100 + 127) / 255;
            if (pct < 20) pct = 20;
            SendMessageW(hSlider, TBM_SETPOS, TRUE, pct);

            wchar_t pctBuf[16];
            swprintf(pctBuf, 16, L"%d%%", pct);
            HWND lblVal = CreateWindowExW(0, L"STATIC", pctBuf,
                                          WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                          cx + S(165, sc), y + S(4, sc), S(45, sc), S(22, sc),
                                          hwnd, (HMENU)IDC_LBL_OPACITY_VAL, App_GetInstance(), NULL);
            ApplyFont(lblVal);

            y += S(38, sc);
            HWND chkBorder = CreateWindowExW(0, L"BUTTON", L"贴图空闲时显示细边框",
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                             lx, y, S(340, sc), S(24, sc),
                                             hwnd, (HMENU)IDC_CHK_BORDER, App_GetInstance(), NULL);
            ApplyFont(chkBorder);
            SendMessageW(chkBorder, BM_SETCHECK, cfg->showPinBorder ? BST_CHECKED : BST_UNCHECKED, 0);

            y += S(28, sc);
            HWND chkAuto = CreateWindowExW(0, L"BUTTON", L"截屏时自动探测窗口与控件",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                           lx, y, S(340, sc), S(24, sc),
                                           hwnd, (HMENU)IDC_CHK_AUTODETECT, App_GetInstance(), NULL);
            ApplyFont(chkAuto);
            SendMessageW(chkAuto, BM_SETCHECK, cfg->autoDetectWindows ? BST_CHECKED : BST_UNCHECKED, 0);

            y += S(28, sc);
            HWND chkRgb = CreateWindowExW(0, L"BUTTON", L"取色默认使用 RGB 格式 (否则使用 #HEX)",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                          lx, y, S(355, sc), S(24, sc),
                                          hwnd, (HMENU)IDC_CHK_RGB, App_GetInstance(), NULL);
            ApplyFont(chkRgb);
            SendMessageW(chkRgb, BM_SETCHECK, cfg->colorFormatRgb ? BST_CHECKED : BST_UNCHECKED, 0);

            y += S(28, sc);
            HWND chkStart = CreateWindowExW(0, L"BUTTON", L"开机自动启动 EZscreenshot",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                            lx, y, S(340, sc), S(24, sc),
                                            hwnd, (HMENU)IDC_CHK_STARTUP, App_GetInstance(), NULL);
            ApplyFont(chkStart);
            SendMessageW(chkStart, BM_SETCHECK, cfg->launchAtStartup ? BST_CHECKED : BST_UNCHECKED, 0);

            y += S(32, sc);
            HWND lblOcrMem = CreateWindowExW(0, L"STATIC", L"OCR 内存释放策略:",
                                             WS_CHILD | WS_VISIBLE,
                                             lx, y + S(4, sc), S(140, sc), S(22, sc),
                                             hwnd, NULL, App_GetInstance(), NULL);
            ApplyFont(lblOcrMem);

            HWND cmbOcr = CreateWindowExW(0, L"COMBOBOX", L"",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                          cx, y, cw, S(120, sc),
                                          hwnd, (HMENU)IDC_CMB_OCR_UNLOAD, App_GetInstance(), NULL);
            ApplyFont(cmbOcr);
            SendMessageW(cmbOcr, CB_ADDSTRING, 0, (LPARAM)L"识别后立即释放 (最低占用)");
            SendMessageW(cmbOcr, CB_ADDSTRING, 0, (LPARAM)L"闲置 20 秒自动释放 (推荐)");
            SendMessageW(cmbOcr, CB_ADDSTRING, 0, (LPARAM)L"闲置 60 秒自动释放");
            SendMessageW(cmbOcr, CB_ADDSTRING, 0, (LPARAM)L"常驻内存 (连续识图更快)");
            int cmbIdx = 1;
            if (cfg->ocrIdleUnloadSec == 0) cmbIdx = 0;
            else if (cfg->ocrIdleUnloadSec >= 60) cmbIdx = 2;
            else if (cfg->ocrIdleUnloadSec < 0) cmbIdx = 3;
            SendMessageW(cmbOcr, CB_SETCURSEL, (WPARAM)cmbIdx, 0);

            y += S(32, sc);
            HWND chkOcrCopy = CreateWindowExW(0, L"BUTTON", L"OCR 识别完成后自动复制全部文字",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                              lx, y, S(340, sc), S(24, sc),
                                              hwnd, (HMENU)IDC_CHK_OCR_AUTOCOPY, App_GetInstance(), NULL);
            ApplyFont(chkOcrCopy);
            SendMessageW(chkOcrCopy, BM_SETCHECK, cfg->ocrAutoCopy ? BST_CHECKED : BST_UNCHECKED, 0);

            y += S(36, sc);
            HWND btnReset = CreateWindowExW(0, L"BUTTON", L"恢复默认",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                            lx, y, S(86, sc), S(30, sc),
                                            hwnd, (HMENU)IDC_BTN_RESET, App_GetInstance(), NULL);
            HWND btnOk = CreateWindowExW(0, L"BUTTON", L"确定",
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                         cx + S(32, sc), y, S(84, sc), S(30, sc),
                                         hwnd, (HMENU)IDC_BTN_OK, App_GetInstance(), NULL);
            HWND btnCancel = CreateWindowExW(0, L"BUTTON", L"取消",
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                             cx + S(126, sc), y, S(84, sc), S(30, sc),
                                             hwnd, (HMENU)IDC_BTN_CANCEL, App_GetInstance(), NULL);
            ApplyFont(btnReset);
            ApplyFont(btnOk);
            ApplyFont(btnCancel);

            /* Temporarily unregister global hotkeys while editing hotkey controls */
            App_UnregisterHotkeys();
            return 0;
        }

        case WM_HSCROLL:
            if ((HWND)lParam == GetDlgItem(hwnd, IDC_SLIDER_OPACITY)) {
                int pos = (int)SendMessageW((HWND)lParam, TBM_GETPOS, 0, 0);
                wchar_t buf[16];
                swprintf(buf, 16, L"%d%%", pos);
                SetDlgItemTextW(hwnd, IDC_LBL_OPACITY_VAL, buf);
                return 0;
            }
            break;

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (id == IDC_BTN_RESET) {
                SetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_SNIP), (HotkeyConfig){0, VK_F1});
                SetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_PASTE), (HotkeyConfig){0, VK_F3});
                SetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_PENETRATE), (HotkeyConfig){MOD_CONTROL | MOD_SHIFT, 'X'});
                SetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_HIDE), (HotkeyConfig){MOD_CONTROL | MOD_SHIFT, 'H'});
                SendDlgItemMessageW(hwnd, IDC_SLIDER_OPACITY, TBM_SETPOS, TRUE, 100);
                SetDlgItemTextW(hwnd, IDC_LBL_OPACITY_VAL, L"100%");
                CheckDlgButton(hwnd, IDC_CHK_BORDER, BST_CHECKED);
                CheckDlgButton(hwnd, IDC_CHK_AUTODETECT, BST_CHECKED);
                CheckDlgButton(hwnd, IDC_CHK_RGB, BST_UNCHECKED);
                SendDlgItemMessageW(hwnd, IDC_CMB_OCR_UNLOAD, CB_SETCURSEL, 1, 0);
                CheckDlgButton(hwnd, IDC_CHK_OCR_AUTOCOPY, BST_UNCHECKED);
                return 0;
            }
            if (id == IDC_BTN_OK) {
                AppConfig *cfg = App_GetConfig();
                cfg->hkSnip         = GetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_SNIP));
                cfg->hkPaste        = GetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_PASTE));
                cfg->hkClickThrough = GetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_PENETRATE));
                cfg->hkHidePins     = GetHotkeyCtrlValue(GetDlgItem(hwnd, IDC_HK_HIDE));

                int pct = (int)SendDlgItemMessageW(hwnd, IDC_SLIDER_OPACITY, TBM_GETPOS, 0, 0);
                cfg->defaultPinOpacity = (pct * 255 + 50) / 100;
                if (cfg->defaultPinOpacity < 38) cfg->defaultPinOpacity = 38;
                if (cfg->defaultPinOpacity > 255) cfg->defaultPinOpacity = 255;

                cfg->showPinBorder     = (IsDlgButtonChecked(hwnd, IDC_CHK_BORDER) == BST_CHECKED);
                cfg->autoDetectWindows = (IsDlgButtonChecked(hwnd, IDC_CHK_AUTODETECT) == BST_CHECKED);
                cfg->colorFormatRgb    = (IsDlgButtonChecked(hwnd, IDC_CHK_RGB) == BST_CHECKED);
                cfg->ocrAutoCopy       = (IsDlgButtonChecked(hwnd, IDC_CHK_OCR_AUTOCOPY) == BST_CHECKED);

                static const int unloadSecs[4] = {0, 20, 60, -1};
                int sel = (int)SendDlgItemMessageW(hwnd, IDC_CMB_OCR_UNLOAD, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < 4) cfg->ocrIdleUnloadSec = unloadSecs[sel];

                BOOL startup           = (IsDlgButtonChecked(hwnd, IDC_CHK_STARTUP) == BST_CHECKED);
                if (startup != cfg->launchAtStartup) {
                    cfg->launchAtStartup = startup;
                    App_SetStartupEnabled(startup);
                }

                App_SaveConfig();
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_CANCEL) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (!App_GetConfig()->hotkeysPaused) {
                App_RegisterHotkeys();
            }
            if (g_settingsFont) {
                DeleteObject(g_settingsFont);
                g_settingsFont = NULL;
            }
            g_settingsHwnd = NULL;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void Settings_ShowDialog(HWND owner) {
    if (g_settingsHwnd && IsWindow(g_settingsHwnd)) {
        ShowWindow(g_settingsHwnd, SW_RESTORE);
        SetForegroundWindow(g_settingsHwnd);
        return;
    }

    static BOOL reg = FALSE;
    if (!reg) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = SettingsWndProc;
        wc.hInstance     = App_GetInstance();
        wc.hIcon         = App_GetIcon();
        wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = SETTINGS_WND_CLASS;
        if (!RegisterClassExW(&wc)) return;
        reg = TRUE;
    }

    POINT pt = {0, 0};
    GetCursorPos(&pt);
    float sc = App_GetDpiScaleForPoint(pt);
    int winW = S(410, sc);
    int winH = S(462, sc);

    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (GetMonitorInfoW(hMon, &mi)) {
        x = (mi.rcWork.left + mi.rcWork.right - winW) / 2;
        y = (mi.rcWork.top + mi.rcWork.bottom - winH) / 2;
    }

    g_settingsHwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME, SETTINGS_WND_CLASS, L"EZscreenshot 设置",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, winW, winH, owner, NULL, App_GetInstance(), NULL);

    if (g_settingsHwnd) {
        SetForegroundWindow(g_settingsHwnd);
    }
}

HWND Settings_GetHwnd(void) {
    return g_settingsHwnd;
}
