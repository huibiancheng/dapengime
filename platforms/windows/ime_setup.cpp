/*
 * ime_setup.cpp - 大鹏输入法 (dapeng) 图形安装向导
 *
 * 双击运行 -> 图形向导（欢迎 / 路径 / 确认 / 进度 / 完成）
 * 命令行参数 -> 静默模式（供脚本使用）
 *   /install  安装   /uninstall  卸载   /dryrun  只打印不改动
 *
 * 安装目录: %ProgramFiles%\DapengIme\
 * 卸载信息: HKLM\...\Uninstall\DapengIme（出现在"设置-应用"里）
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <cstdio>
#include <cwchar>
#include <clocale>
#include <string>

/* ------------------------------------------------------------------ */
/* 常量                                                                */
/* ------------------------------------------------------------------ */

static const wchar_t* kAppName     = L"大鹏输入法";
static const wchar_t* kAppNameEn   = L"dapeng";
static const wchar_t* kAppVersion  = L"0.1.23";
static const wchar_t* kPublisher   = L"Dapeng IME Project";
static const wchar_t* kDirName     = L"DapengIme";
static const wchar_t* kUninstKey   =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DapengIme";

static const wchar_t* kPayload[] = {
    L"ime_tsf.dll", L"base.fst", L"keys.bin",
    L"candidates.bin", L"abbrev.bin", L"bigram_seed.bin",
    /* 声母整句的两张表：少了它们 decode 只能用词频，人民(411) 会输给
       人们(478)，rmjfj 就被解成「人们解放军」 */
    L"initial.bin", L"word_bigram.bin", L"word_trigram.bin",
    L"word_unigram.bin",
    L"ime_setup.exe", L"dapeng_tray.exe",
};

/* 托盘程序不是输入法的必需品：缺它就只是没有右键菜单，不影响打字。
   简拼索引同理：老安装包里没有 abbrev.bin 时只是没有简拼，全拼照常；
   字级搭配种子缺了则组句退化成纯词频，仍可用。
   种子优先发 bigram_seed.bin（预编译，mmap 直接查）；老包里只有
   bigram_seed.txt 时 core 会自己退回文本解析，所以两个都算可选 */
static bool IsOptionalPayload(const wchar_t* name) {
    return _wcsicmp(name, L"dapeng_tray.exe") == 0 ||
           _wcsicmp(name, L"abbrev.bin") == 0 ||
           _wcsicmp(name, L"bigram_seed.bin") == 0 ||
           _wcsicmp(name, L"initial.bin") == 0 ||
           _wcsicmp(name, L"word_bigram.bin") == 0 ||
           _wcsicmp(name, L"word_trigram.bin") == 0 ||
           _wcsicmp(name, L"word_unigram.bin") == 0;
}

static const wchar_t* UninstallDisplayName() {
    LANGID lang = GetUserDefaultUILanguage();
    return PRIMARYLANGID(lang) == LANG_CHINESE ? kAppName : kAppNameEn;
}

/* ------------------------------------------------------------------ */
/* 通用工具                                                            */
/* ------------------------------------------------------------------ */

static bool IsAdmin() {
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID sid = nullptr;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                  DOMAIN_ALIAS_RID_ADMINS,
                                  0, 0, 0, 0, 0, 0, &sid)) return false;
    BOOL member = FALSE;
    BOOL ok = CheckTokenMembership(nullptr, sid, &member);
    FreeSid(sid);
    return ok && member;
}

static void ElevateSelf(const wchar_t* args) {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = args;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        MessageBoxW(nullptr, L"无法获取管理员权限。请以管理员身份运行。",
                    L"大鹏输入法安装向导", MB_ICONERROR);
    }
}

static std::wstring ExeDir() {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    return std::wstring(path);
}

static std::wstring DefaultInstallDir() {
    wchar_t pf[MAX_PATH] = {0};
    SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, 0, pf);
    /* 必须带尾部反斜杠：下面所有文件名都是直接拼上去的 */
    return std::wstring(pf) + L"\\" + kDirName + L"\\";
}

static bool RegSetSz(HKEY parent, const wchar_t* subkey,
                     const wchar_t* name, const wchar_t* value) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(parent, subkey, 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hk, nullptr) != ERROR_SUCCESS)
        return false;
    LONG r = RegSetValueExW(hk, name, 0, REG_SZ, (const BYTE*)value,
                            (DWORD)((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(hk);
    return r == ERROR_SUCCESS;
}

/* 删 HKCU\...\Run 下的开机自启项（卸载时用） */
static void RegDeleteRunValue(const wchar_t* name) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hk) == ERROR_SUCCESS) {
        RegDeleteValueW(hk, name);
        RegCloseKey(hk);
    }
}

static bool RegGetSz(HKEY parent, const wchar_t* subkey,
                     const wchar_t* name, std::wstring* out) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(parent, subkey, 0, KEY_QUERY_VALUE, &hk) != ERROR_SUCCESS)
        return false;
    wchar_t buf[1024] = {0};
    DWORD size = sizeof(buf);
    LONG r = RegQueryValueExW(hk, name, nullptr, nullptr, (BYTE*)buf, &size);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return false;
    *out = buf;
    return true;
}

static std::wstring InstallDir() {
    std::wstring dir;
    if (RegGetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"InstallLocation", &dir) &&
        !dir.empty()) {
        if (dir.back() != L'\\') dir += L'\\';
        return dir;
    }
    return DefaultInstallDir();
}

static bool DirExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* 递归复制目录（设置程序是 Flutter 产物，一个 exe + data/flutter_assets 一堆文件） */
static void CopyTree(const std::wstring& src, const std::wstring& dst) {
    if (!DirExists(dst)) CreateDirectoryW(dst.c_str(), nullptr);
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((src + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        const std::wstring s = src + fd.cFileName;
        const std::wstring d = dst + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CopyTree(s + L"\\", d + L"\\");
        } else {
            SetFileAttributesW(d.c_str(), FILE_ATTRIBUTE_NORMAL);
            CopyFileW(s.c_str(), d.c_str(), FALSE);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* 递归删除目录，用于卸载时清掉 settings\ */
static void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            const std::wstring p = dir + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveTree(p + L"\\");
            } else {
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

static void DeleteFileSafe(const std::wstring& path) {
    if (!FileExists(path)) return;
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path.c_str())) return;
    MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

/* 覆盖文件：TSF DLL 被 explorer/msedge 等进程常驻加载，CopyFile 会失败。
 * Windows 允许重命名已加载的 DLL（只是不能改写其内容），
 * 所以策略是：先直接覆盖；失败则把旧文件改名 .old 再放新的，
 * 旧文件标记重启后删除。新 DLL 立即对随后启动的进程生效。 */
static bool ReplaceFileSafe(const std::wstring& src, const std::wstring& dst) {
    SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) return true;

    std::wstring old = dst + L".old";
    DeleteFileW(old.c_str());                 /* 清掉上次的残留 */
    if (MoveFileW(dst.c_str(), old.c_str())) {
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            /* 新文件就位，旧 DLL 重启后再删（此刻可能仍被占用） */
            MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            return true;
        }
        MoveFileW(old.c_str(), dst.c_str());  /* 复制失败，回滚 */
    }
    return false;
}

static bool CallDllEntry(const std::wstring& dll, const char* export_name) {
    HMODULE h = LoadLibraryW(dll.c_str());
    if (!h) return false;
    typedef HRESULT (WINAPI* RegFn)();
    RegFn fn = (RegFn)GetProcAddress(h, export_name);
    if (!fn) { FreeLibrary(h); return false; }
    HRESULT hr = fn();
    FreeLibrary(h);
    return SUCCEEDED(hr);
}

/* 清理上次路径 bug 留下的错误文件（Program Files 根目录 LocalPinyin*.xxx） */
static void CleanupLegacy() {
    wchar_t pf[MAX_PATH] = {0};
    SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, 0, pf);
    std::wstring base = std::wstring(pf) + L"\\LocalPinyin";
    const wchar_t* old[] = {L"base.fst", L"keys.bin", L"candidates.bin",
                            L"ime_tsf.dll", L"ime_setup.exe"};
    for (const wchar_t* n : old) {
        std::wstring wrong = base + n;   /* 例如 LocalPinyinbase.fst */
        if (FileExists(wrong)) DeleteFileSafe(wrong);
    }
    std::wstring olddir = base + L"\\";
    RemoveDirectoryW(olddir.c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LocalPinyin");
}

/* ------------------------------------------------------------------ */
/* 安装 / 卸载核心                                                      */
/* ------------------------------------------------------------------ */

static bool DoInstall(const std::wstring& src_dir, const std::wstring& dst_dir) {
    CleanupLegacy();

    for (const wchar_t* name : kPayload) {
        /* 托盘程序允许缺失（老安装包只有 DLL + 词库） */
        if (IsOptionalPayload(name) && !FileExists(src_dir + name)) continue;
        if (!FileExists(src_dir + name)) return false;
    }
    if (!DirExists(dst_dir) && !CreateDirectoryW(dst_dir.c_str(), nullptr)) {
        return false;
    }
    for (const wchar_t* name : kPayload) {
        std::wstring src = src_dir + name;
        std::wstring dst = dst_dir + name;
        if (_wcsicmp(src.c_str(), dst.c_str()) == 0) continue;
        if (IsOptionalPayload(name) && !FileExists(src)) continue;
        if (!ReplaceFileSafe(src, dst)) return false;
    }

    /* 旧版发的是 bigram_seed.txt（2.4 MB 文本，解析要 42 ms）。种子换成预编译
       .bin 之后，安装目录里的旧 .txt 没人再读，白占空间，装新包时顺手清掉。
       只在 .bin 已经就位时才删，否则老包升级上来会把唯一可用的种子删没。 */
    if (FileExists(dst_dir + L"bigram_seed.bin")) {
        DeleteFileSafe(dst_dir + L"bigram_seed.txt");
    }

    std::wstring dll = dst_dir + L"ime_tsf.dll";
    if (!CallDllEntry(dll, "DllRegisterServer")) return false;

    /* 设置程序（Flutter）整目录复制：托盘的「配置」菜单靠它，
       缺了只是打不开设置，不影响打字，所以失败不致命。 */
    {
        const std::wstring src_settings = src_dir + L"settings\\";
        if (DirExists(src_settings)) {
            CopyTree(src_settings, dst_dir + L"settings\\");
        }
    }

    std::wstring uninst = L"\"" + dst_dir + L"ime_setup.exe\" /uninstall";
    bool ok = true;
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"DisplayName", UninstallDisplayName());
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"DisplayVersion", kAppVersion);
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"Publisher", kPublisher);
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"InstallLocation", dst_dir.c_str());
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"UninstallString", uninst.c_str());
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"NoModify", L"1");
    ok &= RegSetSz(HKEY_LOCAL_MACHINE, kUninstKey, L"NoRepair", L"1");

    /* 托盘程序：写 HKCU Run 实现开机自启，然后立即拉起一份，
       这样装完不用注销就能看到图标（TSF 层激活时也会兜底拉起）。 */
    std::wstring tray = dst_dir + L"dapeng_tray.exe";
    if (FileExists(tray)) {
        std::wstring run_val = L"\"" + tray + L"\"";
        RegSetSz(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                 L"DapengImeTray", run_val.c_str());
        STARTUPINFOW si = {sizeof(si)};
        PROCESS_INFORMATION pi = {};
        std::wstring cmd = run_val;
        if (CreateProcessW(tray.c_str(), &cmd[0], nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, dst_dir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    return ok;
}

static bool DoUninstall() {
    std::wstring dst_dir = InstallDir();
    /* 先让托盘程序自己退出，否则 exe 被占用删不掉 */
    {
        std::wstring tray = dst_dir + L"dapeng_tray.exe";
        if (FileExists(tray)) {
            STARTUPINFOW si = {sizeof(si)};
            PROCESS_INFORMATION pi = {};
            std::wstring cmd = L"\"" + tray + L"\" --quit";
            if (CreateProcessW(tray.c_str(), &cmd[0], nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, dst_dir.c_str(), &si, &pi)) {
                WaitForSingleObject(pi.hProcess, 1500);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
    }
    RegDeleteRunValue(L"DapengImeTray");
    if (DirExists(dst_dir)) {
        std::wstring dll = dst_dir + L"ime_tsf.dll";
        if (FileExists(dll)) CallDllEntry(dll, "DllUnregisterServer");
        for (const wchar_t* name : kPayload) {
            DeleteFileSafe(dst_dir + name);
            DeleteFileSafe(dst_dir + name + L".old");   /* 重启替换留下的旧 DLL */
        }
        DeleteFileSafe(dst_dir + L"user.txt");
        /* 早期安装包发的种子文本，不在 kPayload 里了，单独清一次 */
        DeleteFileSafe(dst_dir + L"bigram_seed.txt");
        RemoveTree(dst_dir + L"settings\\");
        RemoveDirectoryW(dst_dir.c_str());
    }
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kUninstKey);
    /* 同时清理旧路径的残留 */
    CleanupLegacy();
    return true;
}

/* ------------------------------------------------------------------ */
/* 图形安装向导                                                        */
/* ------------------------------------------------------------------ */

enum WizardStep { STEP_WELCOME = 0, STEP_PATH, STEP_CONFIRM, STEP_PROGRESS, STEP_FINISH };

#define ID_TITLE      1001
#define ID_BODY       1002
#define ID_EDIT       1003
#define ID_BROWSE     1004
#define ID_PROGRESS   1005
#define ID_BACK       1006
#define ID_NEXT       1007
#define ID_CANCEL     1008
#define ID_BTN_INSTALL 1009
#define ID_BTN_UNINSTALL 1010
#define WM_STEP_DONE  (WM_APP + 1)

struct WizardState {
    HWND hwnd = nullptr;
    HWND hTitle = nullptr, hBody = nullptr, hEdit = nullptr, hBrowse = nullptr;
    HWND hProgress = nullptr, hBack = nullptr, hNext = nullptr, hCancel = nullptr;
    HWND hInstall = nullptr, hUninstall = nullptr;
    WizardStep step = STEP_WELCOME;
    bool uninstall = false;
    bool busy = false;
    bool success = false;
    std::wstring dir;
    HFONT hFont = nullptr, hFontTitle = nullptr;
};

static WizardState* g_wiz = nullptr;

static void SetFonts(WizardState* s) {
    s->hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    s->hFontTitle = CreateFontW(20, 0, 0, 0, FW_BOLD, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei");
}

static HWND AddControl(WizardState* s, const wchar_t* cls, const wchar_t* text,
                       int id, int x, int y, int w, int h, DWORD style) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                             x, y, w, h, s->hwnd, (HMENU)(INT_PTR)id,
                             (HINSTANCE)GetWindowLongPtrW(s->hwnd, GWLP_HINSTANCE), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)s->hFont, TRUE);
    return c;
}

static void ShowStep(WizardState* s, WizardStep step) {
    s->step = step;
    bool welcome = step == STEP_WELCOME;
    bool path = step == STEP_PATH;
    bool confirm = step == STEP_CONFIRM;
    bool progress = step == STEP_PROGRESS;
    bool finish = step == STEP_FINISH;

    ShowWindow(s->hInstall, welcome ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hUninstall, welcome ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hEdit, path ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hBrowse, path ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hProgress, progress ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hBack, (path || confirm) ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hNext, (path || confirm || finish) ? SW_SHOW : SW_HIDE);
    ShowWindow(s->hCancel, finish ? SW_HIDE : SW_SHOW);

    /* 进度页会禁用这几个按钮；每次切页先统一恢复，避免禁用状态残留。
       否则安装结束后进入"完成"页，"完成"按钮仍是灰色不可点。 */
    EnableWindow(s->hInstall, TRUE);
    EnableWindow(s->hUninstall, TRUE);
    EnableWindow(s->hBack, TRUE);
    EnableWindow(s->hNext, TRUE);
    EnableWindow(s->hCancel, TRUE);

    if (welcome) {
        SetWindowTextW(s->hTitle, s->uninstall ? L"卸载 大鹏输入法" : L"欢迎使用 大鹏输入法 安装向导");
        SetWindowTextW(s->hBody,
            L"大鹏输入法是一个纯本地、无云端的中文拼音输入法。\n\n"
            L"· 静态 FST 词典 + 用户词频，输入数据不会上传\n"
            L"· 支持拼音前缀与模糊查询\n"
            L"· 可随时干净卸载，不残留系统垃圾\n\n"
            L"请点击「安装」开始，或「卸载」移除本输入法。");
    } else if (path) {
        SetWindowTextW(s->hTitle, L"选择安装位置");
        SetWindowTextW(s->hBody, L"输入法程序与词典将安装到以下目录：");
        SetWindowTextW(s->hEdit, s->dir.c_str());
        SetWindowTextW(s->hNext, L"下一步");
    } else if (confirm) {
        SetWindowTextW(s->hTitle, L"准备安装");
        std::wstring msg = L"即将安装到：\n" + s->dir +
            L"\n将执行：\n"
            L"· 复制输入法组件与词典\n"
            L"· 注册到 Windows 文本服务框架 (TSF)\n"
            L"· 在「设置 → 应用」中添加卸载项\n\n"
            L"点击「安装」开始。";
        SetWindowTextW(s->hBody, msg.c_str());
        SetWindowTextW(s->hNext, s->uninstall ? L"卸载" : L"安装");
    } else if (progress) {
        SetWindowTextW(s->hTitle, s->uninstall ? L"正在卸载" : L"正在安装");
        SetWindowTextW(s->hBody, s->uninstall ?
            L"正在注销输入法并清理文件，请稍候..." :
            L"正在复制文件并注册输入法，请稍候...");
        EnableWindow(s->hBack, FALSE);
        EnableWindow(s->hNext, FALSE);
        EnableWindow(s->hCancel, FALSE);
        SendMessageW(s->hProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendMessageW(s->hProgress, PBM_SETPOS, 25, 0);
    } else if (finish) {
        SetWindowTextW(s->hTitle, s->success ?
            (s->uninstall ? L"卸载完成" : L"安装完成") : L"操作失败");
        SetWindowTextW(s->hBody, s->success ?
            (s->uninstall ?
                L"大鹏输入法已卸载。\n\n请注销并重新登录以刷新输入法列表。" :
                L"大鹏输入法安装成功！\n\n请注销并重新登录，然后在 Windows 语言设置中"
                L"添加「大鹏输入法 / dapeng」。") :
            L"操作未完成。请检查是否有管理员权限，或查看文件是否被占用。");
        SetWindowTextW(s->hNext, L"完成");
        SetFocus(s->hNext);   /* 焦点回到按钮，回车/空格也能关闭 */
    }
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

static DWORD WINAPI WorkThread(LPVOID param) {
    WizardState* s = (WizardState*)param;
#ifdef IME_TEST_FAKE_DONE
    /* 仅供界面回归测试：走完进度页但跳过真实安装/卸载，不碰注册表和文件 */
    s->success = true;
    PostMessageW(s->hwnd, WM_STEP_DONE, 1, 0);
    return 0;
#else
    bool ok = s->uninstall ? DoUninstall() : DoInstall(ExeDir(), s->dir);
    s->success = ok;
    PostMessageW(s->hwnd, WM_STEP_DONE, ok, 0);
    return 0;
#endif
}

static void BrowseFolder(WizardState* s) {
    wchar_t buf[1024] = {0};
    wcscpy_s(buf, s->dir.c_str());
    BROWSEINFOW bi = {};
    bi.hwndOwner = s->hwnd;
    bi.lpszTitle = L"选择安装文件夹";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.pszDisplayName = buf;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t path[MAX_PATH] = {0};
        if (SHGetPathFromIDListW(pidl, path)) {
            s->dir = path;
            if (s->dir.back() != L'\\') s->dir += L'\\';
            SetWindowTextW(s->hEdit, s->dir.c_str());
        }
        CoTaskMemFree(pidl);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WizardState* s = g_wiz;
    switch (msg) {
    case WM_CREATE: {
        s = g_wiz;
        s->hwnd = hwnd;
        SetFonts(s);
        /* 安装/卸载按钮放在正文 Static 下方，避免被正文区域遮挡 */
        s->hInstall   = AddControl(s, L"Button", L"安装 (I)", ID_BTN_INSTALL, 60, 240, 160, 40, BS_DEFPUSHBUTTON);
        s->hUninstall = AddControl(s, L"Button", L"卸载 (U)", ID_BTN_UNINSTALL, 250, 240, 160, 40, 0);
        s->hEdit      = AddControl(s, L"Edit", L"", ID_EDIT, 40, 155, 350, 24, WS_BORDER | ES_AUTOHSCROLL);
        s->hBrowse    = AddControl(s, L"Button", L"浏览...", ID_BROWSE, 400, 155, 90, 24, 0);
        s->hProgress  = CreateWindowExW(0, PROGRESS_CLASSW, nullptr,
                            WS_CHILD | PBS_SMOOTH, 40, 170, 450, 22, hwnd,
                            (HMENU)(INT_PTR)ID_PROGRESS,
                            (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), nullptr);
        s->hBack      = AddControl(s, L"Button", L"上一步", ID_BACK, 230, 245, 90, 30, 0);
        s->hNext      = AddControl(s, L"Button", L"下一步", ID_NEXT, 330, 245, 90, 30, BS_DEFPUSHBUTTON);
        s->hCancel    = AddControl(s, L"Button", L"取消", ID_CANCEL, 430, 245, 70, 30, 0);
        s->hTitle     = AddControl(s, L"Static", L"", ID_TITLE, 40, 78, 480, 32, 0);
        SendMessageW(s->hTitle, WM_SETFONT, (WPARAM)s->hFontTitle, TRUE);
        s->hBody      = AddControl(s, L"Static", L"", ID_BODY, 40, 115, 480, 115, 0);
        ShowStep(s, STEP_WELCOME);
        break;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        RECT banner = {0, 0, rc.right, 60};
        HBRUSH br = CreateSolidBrush(RGB(0, 88, 156));
        FillRect(hdc, &banner, br);
        DeleteObject(br);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        HFONT old = (HFONT)SelectObject(hdc, s->hFontTitle);
        const wchar_t* t = L"大鹏输入法  dapeng";
        TextOutW(hdc, 24, 14, t, (int)wcslen(t));
        SelectObject(hdc, old);
        EndPaint(hwnd, &ps);
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_BTN_INSTALL:
            s->uninstall = false;
            s->dir = DefaultInstallDir();
            ShowStep(s, STEP_PATH);
            break;
        case ID_BTN_UNINSTALL:
            s->uninstall = true;
            s->dir = InstallDir();
            ShowStep(s, STEP_CONFIRM);
            break;
        case ID_BROWSE:
            BrowseFolder(s);
            break;
        case ID_BACK:
            if (s->step == STEP_PATH) ShowStep(s, STEP_WELCOME);
            else if (s->step == STEP_CONFIRM) ShowStep(s, s->uninstall ? STEP_WELCOME : STEP_PATH);
            break;
        case ID_NEXT:
            if (s->step == STEP_FINISH) { PostQuitMessage(0); break; }
            if (s->step == STEP_PATH) {
                wchar_t buf[1024] = {0};
                GetWindowTextW(s->hEdit, buf, 1024);
                s->dir = buf;
                if (s->dir.empty() || s->dir.back() != L'\\') s->dir += L'\\';
                ShowStep(s, STEP_CONFIRM);
            } else if (s->step == STEP_CONFIRM) {
                ShowStep(s, STEP_PROGRESS);
                s->busy = true;
                HANDLE h = CreateThread(nullptr, 0, WorkThread, s, 0, nullptr);
                if (h) CloseHandle(h);
            }
            break;
        case ID_CANCEL:
            PostQuitMessage(0);
            break;
        }
        break;
    case WM_STEP_DONE:
        s->busy = false;
        SendMessageW(s->hProgress, PBM_SETPOS, 100, 0);
        ShowStep(s, STEP_FINISH);
        break;
    case WM_CLOSE:
        if (!s->busy) PostQuitMessage(0);
        break;
    case WM_DESTROY:
        if (s->hFontTitle) DeleteObject(s->hFontTitle);
        PostQuitMessage(0);
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int RunWizard(HINSTANCE hInst) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"DapengImeSetupWizard";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    RegisterClassExW(&wc);

    WizardState st;
    g_wiz = &st;
    st.dir = DefaultInstallDir();

    HWND hwnd = CreateWindowExW(0, L"DapengImeSetupWizard",
        L"大鹏输入法 安装向导", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 540, 320, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_wiz = nullptr;
    return st.success ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* 命令行模式                                                          */
/* ------------------------------------------------------------------ */

static int RunCli(bool install, bool uninstall, bool dryrun) {
    setlocale(LC_ALL, "");
    if (dryrun) {
        wprintf(L"[dryrun] 源目录: %ls\n", ExeDir().c_str());
        wprintf(L"[dryrun] 安装目录: %ls\n", InstallDir().c_str());
        wprintf(L"[dryrun] 管理员权限: %ls\n", IsAdmin() ? L"是" : L"否");
        return 0;
    }
    if (!IsAdmin()) return 1;
    bool ok = install ? DoInstall(ExeDir(), DefaultInstallDir()) : DoUninstall();
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* 入口                                                                */
/* ------------------------------------------------------------------ */

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool install = false, uninstall = false, dryrun = false, cli = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"/install") == 0)   { install = true; cli = true; }
            if (_wcsicmp(argv[i], L"/uninstall") == 0) { uninstall = true; cli = true; }
            if (_wcsicmp(argv[i], L"/dryrun") == 0)    { dryrun = true; cli = true; }
        }
        LocalFree(argv);
    }

    if (!cli) {
        /* 图形向导：先确保管理员权限 */
#ifndef IME_SKIP_ELEVATE
        if (!IsAdmin()) {
            ElevateSelf(nullptr);
            return 0;
        }
#endif
        return RunWizard(hInst);
    }

    /* 命令行静默模式：从控制台启动时 stdout 是继承的，直接输出即可。
     * dryrun 不需要管理员；安装/卸载在 RunCli 内部检查权限。 */
    return RunCli(install, uninstall, dryrun);
}
