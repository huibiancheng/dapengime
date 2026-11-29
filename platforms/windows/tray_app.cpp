/*
 * 大鹏输入法 - 托盘程序 (dapeng_tray.exe)
 *
 * 为什么需要它：
 *   Windows 8 起，任务栏的输入指示器不再显示第三方 TSF 语言栏项。
 *   ITfLangBarItemMgr::AddItem 对非系统项一律返回 E_FAIL（本项目实测
 *   在真实宿主里全部失败，见 %TEMP%\dapeng_langbar.log），微软 TSF
 *   示例之外的小狼毫、PIME、小小输入法都是自带托盘图标，原因相同。
 *
 * 它做什么：
 *   - 常驻通知区域，图标右键弹出菜单：配置 / 打开配置目录 / 开机自启 / 关于 / 退出
 *   - 左键单击直接打开配置
 *   - 被 ime_setup.exe 写入 HKCU Run 实现开机自启；TSF 层在激活时也会兜底拉起
 *
 * 命令行：
 *   dapeng_tray.exe          正常常驻（已有实例则直接退出）
 *   dapeng_tray.exe --quit   让已运行的实例退出（卸载时用）
 */

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../core/include/ime_config.h"

#ifndef NIF_SHOWTIP
#define NIF_SHOWTIP 0x00000080
#endif
#ifndef NOTIFYICON_VERSION_4
#define NOTIFYICON_VERSION_4 4
#endif

namespace {

const wchar_t* kWndClass = L"DapengTrayWnd";
const wchar_t* kMutexName = L"Local\\DapengImeTray";
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"DapengImeTray";
const wchar_t* kAppName = L"大鹏输入法";
const UINT kTrayMsg = WM_APP + 101;

enum MenuId {
    ID_OPEN_SETTINGS = 1001,
    ID_OPEN_DATADIR = 1002,
    ID_AUTOSTART = 1003,
    ID_ABOUT = 1004,
    ID_QUIT = 1005,
};

HINSTANCE g_inst = nullptr;
HWND g_hwnd = nullptr;
HICON g_icon = nullptr;
NOTIFYICONDATAW g_nid = {};
std::wstring g_exe_dir;

/* ------------------------------------------------------------------ */
/* 日志（排查"点了没反应"用）                                           */
/* ------------------------------------------------------------------ */
void Log(const char* fmt, ...) {
    wchar_t tmp[MAX_PATH] = {0};
    if (GetTempPathW(MAX_PATH, tmp) == 0) return;
    std::wstring path = std::wstring(tmp) + L"dapeng_tray.log";
    FILE* f = _wfopen(path.c_str(), L"a");
    if (!f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(f, "%02d:%02d:%02d ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
}

std::wstring ExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring path = buf;
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring() : path.substr(0, pos + 1);
}

bool FileExists(const std::wstring& p) {
    if (p.empty()) return false;
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* ------------------------------------------------------------------ */
/* 图标：运行时画一个蓝底白「大」，不依赖资源文件                        */
/* ------------------------------------------------------------------ */
HICON MakeIcon(int size) {
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi),
                                     DIB_RGB_COLORS, &bits, nullptr, 0);
    /* 掩码位图必须显式清零：CreateBitmap(...,nullptr) 的内容是未初始化的，
       全 1 时整张图标被当作透明，结果就是"注册成功但看不见"。 */
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    if (!color || !bits) {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
        ReleaseDC(nullptr, screen);
        return nullptr;
    }

    {
        HDC mdc = CreateCompatibleDC(screen);
        HGDIOBJ mo = SelectObject(mdc, mask);
        HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
        RECT mr = {0, 0, size, size};
        FillRect(mdc, &mr, black);
        DeleteObject(black);
        SelectObject(mdc, mo);
        DeleteDC(mdc);
    }

    HDC dc = CreateCompatibleDC(screen);
    HGDIOBJ old = SelectObject(dc, color);

    /* 圆角矩形底 + 白字：小尺寸下比纯方块更像"输入法"图标 */
    const int pad = size >= 24 ? 1 : 0;
    HBRUSH bg = CreateSolidBrush(RGB(0x1F, 0x5F, 0xC0));
    HGDIOBJ oldBrush = SelectObject(dc, bg);
    HPEN pen = CreatePen(PS_NULL, 0, RGB(0, 0, 0));
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, pad, pad, size - pad, size - pad,
              std::max(4, size / 4), std::max(4, size / 4));
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(bg);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    LOGFONTW lf = {};
    lf.lfHeight = -static_cast<LONG>(size * 0.74);
    lf.lfWeight = FW_BOLD;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    lstrcpyW(lf.lfFaceName, L"Microsoft YaHei");
    HFONT font = CreateFontIndirectW(&lf);
    HGDIOBJ oldFont = SelectObject(dc, font);
    RECT rc = {0, 0, size, size};
    DrawTextW(dc, L"大", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldFont);
    SelectObject(dc, old);
    DeleteObject(font);
    DeleteDC(dc);

    /* GDI 在 32bpp DIB 上不写 alpha，全部补成不透明，否则图标可能整体透明 */
    unsigned char* px = static_cast<unsigned char*>(bits);
    for (int i = 0; i < size * size; ++i) px[i * 4 + 3] = 0xFF;

    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    ReleaseDC(nullptr, screen);
    return icon;
}

/* ------------------------------------------------------------------ */
/* 找配置程序                                                          */
/* ------------------------------------------------------------------ */
std::wstring FindSettingsExe() {
    std::wstring candidates[6];

    wchar_t env[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"DAPENG_SETTINGS", env, MAX_PATH) > 0) {
        candidates[0] = env;
    }
    candidates[1] = g_exe_dir + L"dapeng_settings.exe";
    candidates[2] = g_exe_dir + L"settings\\dapeng_settings.exe";
    /* 开发态：仓库 apps/settings/build/windows/x64/runner/Release/ */
    candidates[3] = g_exe_dir + L"..\\..\\apps\\settings\\build\\windows\\x64\\runner\\Release\\dapeng_settings.exe";
    candidates[4] = g_exe_dir + L"..\\apps\\settings\\build\\windows\\x64\\runner\\Release\\dapeng_settings.exe";

    wchar_t pf[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, 0, pf))) {
        candidates[5] = std::wstring(pf) + L"\\DapengIme\\dapeng_settings.exe";
    }
    for (const auto& c : candidates) {
        if (FileExists(c)) return c;
    }
    return std::wstring();
}

void OpenSettings() {
    const std::wstring exe = FindSettingsExe();
    if (exe.empty()) {
        Log("settings exe not found");
        MessageBoxW(nullptr,
                    L"没有找到配置程序 dapeng_settings.exe。\n\n"
                    L"它需要先编译：在仓库里运行 apps\\settings\\build_windows.bat\n"
                    L"（前提是已安装 Visual Studio 的「使用 C++ 的桌面开发」工作负载），\n"
                    L"然后把产物复制到输入法安装目录。\n\n"
                    L"也可以设置环境变量 DAPENG_SETTINGS 指向它的完整路径。",
                    kAppName, MB_OK | MB_ICONINFORMATION);
        return;
    }
    HINSTANCE r = ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr,
                                g_exe_dir.c_str(), SW_SHOWNORMAL);
    Log("launch settings: %ls hr=%p", exe.c_str(), r);
    if (reinterpret_cast<INT_PTR>(r) <= 32) {
        MessageBoxW(nullptr, L"配置程序启动失败。", kAppName, MB_OK | MB_ICONWARNING);
    }
}

void OpenDataDir() {
    char dir[1024] = {0};
    if (ime_config_data_dir(dir, sizeof(dir)) <= 0) {
        MessageBoxW(nullptr, L"取不到配置目录。", kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    wchar_t wdir[1024] = {0};
    MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, 1024);
    ShellExecuteW(nullptr, L"open", wdir, nullptr, nullptr, SW_SHOWNORMAL);
}

/* ------------------------------------------------------------------ */
/* 开机自启                                                            */
/* ------------------------------------------------------------------ */
bool AutoStartEnabled() {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    wchar_t buf[1024] = {0};
    DWORD cb = sizeof(buf);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(k, kRunValue, nullptr, &type,
                                     reinterpret_cast<LPBYTE>(buf), &cb);
    RegCloseKey(k);
    return rc == ERROR_SUCCESS && type == REG_SZ;
}

void SetAutoStart(bool on) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &k, nullptr) != ERROR_SUCCESS) {
        return;
    }
    if (on) {
        wchar_t self[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring val = L"\"" + std::wstring(self) + L"\"";
        RegSetValueExW(k, kRunValue, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(val.c_str()),
                       static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kRunValue);
    }
    RegCloseKey(k);
    Log("autostart -> %d", on ? 1 : 0);
}

/* Win11 22H2 起，新加的托盘图标默认落进「折叠区」（点 ^ 才看到）。
   用户抱怨"看不到图标"多半就是这个。这里在图标登记项里把自己的
   IsPromoted 置 1，下次资源管理器启动时就落到可见区。
   Win10 没有 NotifyIconSettings，找不到键就直接跳过。 */
/* 把任务栏里自己那一项标成"始终显示"（Win11 默认新图标塞进折叠区）。
   返回 true 表示已经找到并写好了，可以停止重试。
   图标登记项由 explorer 在 NIM_ADD 之后才建，刚启动时可能还读不到，
   所以调用方会隔一会儿重试几次。 */
bool PromoteSelf() {
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings",
                      0, KEY_READ | KEY_WRITE, &root) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);

    DWORD idx = 0;
    wchar_t sub[256];
    DWORD sub_len = 0;
    while (true) {
        sub_len = 256;
        const LONG rc = RegEnumKeyExW(root, idx++, sub, &sub_len, nullptr,
                                      nullptr, nullptr, nullptr);
        if (rc != ERROR_SUCCESS) break;

        HKEY item = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WRITE, &item) != ERROR_SUCCESS) continue;

        wchar_t path[MAX_PATH * 2] = {0};
        DWORD cb = sizeof(path);
        DWORD type = 0;
        bool match = false;
        if (RegQueryValueExW(item, L"ExecutablePath", nullptr, &type,
                             reinterpret_cast<LPBYTE>(path), &cb) == ERROR_SUCCESS &&
            type == REG_SZ) {
            match = _wcsicmp(path, self) == 0;
        }
        if (match) {
            DWORD on = 1;
            RegSetValueExW(item, L"IsPromoted", 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&on), sizeof(on));
            Log("promoted: %ls", sub);
        }
        RegCloseKey(item);
        if (match) {
            RegCloseKey(root);
            return true;
        }
    }
    RegCloseKey(root);
    return false;
}

void ShowAbout() {
    MessageBoxW(nullptr,
                L"大鹏输入法（Windows TSF）\n\n"
                L"右键/左键这个托盘图标可以打开配置。\n"
                L"在任意文本框里用 Ctrl+Space 或 Win+Space 切换输入法。\n\n"
                L"配置文件：%LOCALAPPDATA%\\DapengIme\\config.json\n"
                L"用户词库：%LOCALAPPDATA%\\DapengIme\\user.txt",
                kAppName, MB_OK | MB_ICONINFORMATION);
}

bool AddTrayIcon(HWND hwnd);   /* 定义在后面，WndProc 里 TaskbarCreated 要用 */

void ShowMenu(HWND hwnd) {
    POINT pt;
    GetCursorPos(&pt);

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_OPEN_SETTINGS, L"配置(&S)...");
    AppendMenuW(menu, MF_STRING, ID_OPEN_DATADIR, L"打开配置目录(&D)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (AutoStartEnabled() ? MF_CHECKED : 0),
                ID_AUTOSTART, L"开机自动启动(&A)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_ABOUT, L"关于大鹏输入法(&H)");
    AppendMenuW(menu, MF_STRING, ID_QUIT, L"退出(&X)");

    /* 托盘菜单必须先把窗口设为前台，否则点菜单外部不会消失 */
    SetForegroundWindow(hwnd);
    const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                   pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case ID_OPEN_SETTINGS: OpenSettings(); break;
        case ID_OPEN_DATADIR: OpenDataDir(); break;
        case ID_AUTOSTART: SetAutoStart(!AutoStartEnabled()); break;
        case ID_ABOUT: ShowAbout(); break;
        case ID_QUIT: DestroyWindow(hwnd); break;
        default: break;
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    /* explorer 重启（崩溃、注销重登）后会广播这个，必须重新加图标 */
    static const UINT kTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == kTaskbarCreated) {
        Log("TaskbarCreated -> re-add icon");
        AddTrayIcon(hwnd);
        return 0;
    }
    switch (msg) {
        case kTrayMsg:
            switch (LOWORD(lp)) {
                case WM_RBUTTONUP:
                case WM_CONTEXTMENU:
                    ShowMenu(hwnd);
                    return 0;
                case WM_LBUTTONUP:
                    OpenSettings();
                    return 0;
                default:
                    return 0;
            }
        case WM_COMMAND:
            /* 菜单走 TPM_RETURNCMD，这里只兜底键盘唤起的情况 */
            if (LOWORD(wp) == ID_QUIT) DestroyWindow(hwnd);
            return 0;
        case WM_TIMER:
            /* 图标登记项由 explorer 在 NIM_ADD 之后才建立，可能要等几秒；
               最多试 10 次（约 15 秒），成功后停表。 */
            if (wp == 1) {
                static int tries = 0;
                if (PromoteSelf() || ++tries >= 10) {
                    KillTimer(hwnd, 1);
                    tries = 0;
                }
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (g_nid.cbSize) {
                g_nid.uFlags = 0;
                Shell_NotifyIconW(NIM_DELETE, &g_nid);
                g_nid.cbSize = 0;
            }
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* 把生成的图标渲染成 BMP（DAPENG_TRAY_DUMP_ICON=路径），
   用来确认图标不是全透明——托盘图标"注册成功但看不见"多半是这个问题。 */
void DumpIcon(HICON icon, const char* path) {
    const int S = 64;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof(bi);
    bi.biWidth = S;
    bi.biHeight = -S;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);

    /* 背景画成洋红，一眼能看出哪些像素是透明的 */
    RECT r = {0, 0, S, S};
    HBRUSH bg = CreateSolidBrush(RGB(255, 0, 255));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    if (icon) DrawIconEx(dc, 8, 8, icon, 48, 48, 0, nullptr, DI_NORMAL);

    BITMAPFILEHEADER fh = {};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(bi);
    fh.bfSize = fh.bfOffBits + S * S * 3;
    if (FILE* f = std::fopen(path, "wb")) {
        std::fwrite(&fh, sizeof(fh), 1, f);
        std::fwrite(&bi, sizeof(bi), 1, f);
        std::fwrite(bits, S * S * 3, 1, f);
        std::fclose(f);
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
}

/* 图标资源 ID，和 dapeng.rc 里的一致 */
#define IDI_DAPENG 101

/* 优先用编译进 exe 的大鹏鸟图标；资源缺失时退回运行时画的「大」，
   保证极端情况下仍有可见图标，而不是空白。 */
HICON LoadAppIcon(int size) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    HICON ic = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_DAPENG), IMAGE_ICON,
                                 size, size, LR_DEFAULTCOLOR);
    if (!ic) ic = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_DAPENG), IMAGE_ICON,
                                    0, 0, LR_DEFAULTSIZE | LR_DEFAULTCOLOR);
    return ic;
}

bool AddTrayIcon(HWND hwnd) {
    if (g_icon) {
        DestroyIcon(g_icon);
        g_icon = nullptr;
    }
    g_icon = LoadAppIcon(32);
    if (!g_icon) g_icon = LoadAppIcon(16);
    if (!g_icon) g_icon = MakeIcon(32);
    if (!g_icon) g_icon = MakeIcon(16);

    char dump[MAX_PATH] = {0};
    if (GetEnvironmentVariableA("DAPENG_TRAY_DUMP_ICON", dump, MAX_PATH) > 0) {
        DumpIcon(g_icon, dump);
        Log("icon dumped to %s", dump);
    }

    g_nid = {};
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    g_nid.uCallbackMessage = kTrayMsg;
    g_nid.hIcon = g_icon ? g_icon : LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpynW(g_nid.szTip, L"大鹏输入法 - 右键打开配置", ARRAYSIZE(g_nid.szTip));

    /* 诊断：确认我们和任务栏在同一个桌面/会话（沙箱里跑会露馅） */
    {
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        DWORD tray_pid = 0;
        if (tray) GetWindowThreadProcessId(tray, &tray_pid);
        wchar_t desk[128] = {0};
        HDESK d = GetThreadDesktop(GetCurrentThreadId());
        DWORD need = 0;
        GetUserObjectInformationW(d, UOI_NAME, desk, sizeof(desk), &need);
        Log("tray_hwnd=%p tray_pid=%lu me_pid=%lu desk=%ls",
            tray, tray_pid, GetCurrentProcessId(), desk);
    }
    BOOL ok = Shell_NotifyIconW(NIM_ADD, &g_nid);
    Log("NIM_ADD ok=%d err=%lu", ok ? 1 : 0, GetLastError());
    if (ok) {
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
    }
    return ok != FALSE;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmdline, int) {
    g_inst = inst;
    g_exe_dir = ExeDir();

    /* --quit：卸载时用来关掉已运行的实例 */
    if (cmdline && wcsstr(cmdline, L"--quit")) {
        if (HWND w = FindWindowW(kWndClass, nullptr)) {
            PostMessageW(w, WM_CLOSE, 0, 0);
            Log("quit requested");
            return 0;
        }
        return 1;
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        /* 已有实例常驻，直接退出即可（TSF 层每次激活都会尝试拉起） */
        CloseHandle(mutex);
        return 0;
    }

    Log("start pid=%lu dir=%ls", GetCurrentProcessId(), g_exe_dir.c_str());

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kWndClass;
    if (!RegisterClassExW(&wc)) {
        Log("RegisterClass failed err=%lu", GetLastError());
        CloseHandle(mutex);
        return 0;
    }

    /* 用普通隐藏窗口而不是 HWND_MESSAGE：只收消息的窗口收不到
       TaskbarCreated 广播，explorer 重启后图标就再也回不来；
       某些 Windows 版本上托盘也不认这种窗口。 */
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kWndClass, L"大鹏输入法",
                             0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) {
        Log("CreateWindow failed err=%lu", GetLastError());
        CloseHandle(mutex);
        return 0;
    }
    AddTrayIcon(g_hwnd);
    SetTimer(g_hwnd, 1, 1500, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_icon) DestroyIcon(g_icon);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    Log("exit");
    return 0;
}
