/*
 * langbar_item.cpp - 语言栏按钮 + 右键菜单（配置 / 打开配置目录 / 关于）
 *
 * MinGW 的 ctfutb.h 只声明了 ITfLangBarItem / ITfLangBarItemMgr，
 * 缺 ITfLangBarItemButton、ITfMenu 和 TF_LBI_* 常量，这里按 Windows SDK
 * 的 ctfutb.h 原样补齐。**vtable 顺序必须与 SDK 完全一致**，
 * 错一位就会在 explorer/ctfmon 里调用到别的函数而崩，所以不要调整方法顺序。
 */

#define INITGUID
#include <initguid.h>

#include "langbar_item.h"

#include <shellapi.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "../../core/include/ime_config.h"

/* ------------------------------------------------------------------ */
/* 补齐 MinGW 缺失的 SDK 定义                                          */
/* ------------------------------------------------------------------ */

/* SDK: ctfutb.h —— 语言栏项样式 */
#define TF_LBI_STYLE_HIDDENSTATUSCONTROL 0x00000001
#define TF_LBI_STYLE_SHOWNINTRAY         0x00000002
#define TF_LBI_STYLE_HIDEONNOOTHERITEMS  0x00000004
#define TF_LBI_STYLE_SHOWNINTRAYONLY     0x00000008
#define TF_LBI_STYLE_HIDDENBYDEFAULT     0x00000010
#define TF_LBI_STYLE_TEXTCOLORICON       0x00000020
#define TF_LBI_STYLE_BTN_BUTTON          0x00010000
#define TF_LBI_STYLE_BTN_MENU            0x00020000
#define TF_LBI_STYLE_BTN_TOGGLE          0x00040000

/* SDK: ctfutb.h —— 点击类型（右键 = 1，左键 = 2） */
typedef enum TfLBIClick {
    TF_LBI_CLK_RIGHT = 1,
    TF_LBI_CLK_LEFT  = 2
} TfLBIClick;

/* SDK: ctfutb.h —— ITfMenu */
DEFINE_GUID(IID_ITfMenu,
    0x6f8a98e4, 0xaaa0, 0x4f15, 0x8c, 0x5b, 0x07, 0xe0, 0xdf, 0x0a, 0x3d, 0xd8);

MIDL_INTERFACE("6F8A98E4-AAA0-4F15-8C5B-07E0DF0A3DD8")
ITfMenu : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE AddMenuItem(
        UINT uId,
        DWORD dwFlags,
        HBITMAP hbmp,
        HBITMAP hbmpMask,
        const WCHAR* pch,
        ULONG cch,
        ITfMenu** ppMenu) = 0;
};

/* SDK: ctfutb.h —— ITfLangBarItemButton */
DEFINE_GUID(IID_ITfLangBarItemButton,
    0x28c7f1d0, 0xde25, 0x11d2, 0xaf, 0xdd, 0x00, 0x10, 0x5a, 0x27, 0x99, 0xb5);

MIDL_INTERFACE("28C7F1D0-DE25-11D2-AFDD-00105A2799B5")
ITfLangBarItemButton : public ITfLangBarItem {
public:
    virtual HRESULT STDMETHODCALLTYPE OnClick(
        TfLBIClick click,
        POINT pt,
        const RECT* prcArea) = 0;

    virtual HRESULT STDMETHODCALLTYPE InitMenu(
        ITfMenu* pMenu) = 0;

    virtual HRESULT STDMETHODCALLTYPE OnMenuSelect(
        UINT wID) = 0;

    virtual HRESULT STDMETHODCALLTYPE GetIcon(
        HICON* phIcon) = 0;

    virtual HRESULT STDMETHODCALLTYPE GetText(
        BSTR* pbstrText) = 0;
};

namespace {

/* 菜单项 ID（OnMenuSelect 里用） */
enum : UINT {
    kCmdSettings   = 1,
    kCmdOpenFolder = 2,
    kCmdAbout      = 3,
};

/* 语言栏项的 GUID。必须是 GUID_LBI_INPUTMODE：从 Windows 8 起，语言栏只显示
   GetInfo 返回这个 GUID 的项（见 TF_LANGBARITEMINFO 文档 / 兼容性指南
   "Third-party input method editors"），换别的 GUID 会被直接忽略、AddItem 返回 E_FAIL。
   这个 GUID 就是任务栏右下角那个"中/英"输入法图标的身份。 */
const GUID kItemGuid = {
    0x2c77a81e, 0x41cc, 0x4178, {0xa3, 0xa7, 0x5f, 0x8a, 0x98, 0x75, 0x68, 0xe6}
};

const wchar_t* const kVersion = L"0.1";
const wchar_t* const kDisplayName = L"大鹏输入法";

/* ---------------- 小工具 ---------------- */

std::wstring ModuleDir() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDir), &mod) || !mod) {
        return std::wstring();
    }
    wchar_t buf[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::wstring();
    wchar_t* slash = wcsrchr(buf, L'\\');
    if (slash) *slash = L'\0';
    return std::wstring(buf);
}

std::wstring DataDir() {
    char buf[512] = {0};
    if (ime_config_data_dir(buf, (int)sizeof buf) <= 0) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, buf, -1, nullptr, 0);
    if (n <= 1) return std::wstring();
    std::wstring w((size_t)n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, buf, -1, &w[0], n);
    return w;
}

bool FileExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* 语言栏注册过程写进 %TEMP%\dapeng_langbar.log（超过 64KB 自动重来）。
   右键没有菜单时，这个文件就是第一手证据：AddItem 的 HRESULT 全在里面。
   调试环境变量：
     DAPENG_LANGBAR_LOG=0     关闭写盘
     DAPENG_LANGBAR_STYLE=... 覆盖按钮样式（定位样式相关问题用） */
void LogHr(const char* what, HRESULT hr) {
    const char* off = std::getenv("DAPENG_LANGBAR_LOG");
    if (off && *off == '0') return;
    char path[MAX_PATH] = {0};
    if (GetTempPathA(MAX_PATH, path) == 0) return;
    std::strcat(path, "dapeng_langbar.log");

    WIN32_FILE_ATTRIBUTE_DATA attr = {};
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &attr) &&
        attr.nFileSizeHigh == 0 && attr.nFileSizeLow > 64 * 1024) {
        DeleteFileA(path);
    }
    if (FILE* f = std::fopen(path, "a")) {
        SYSTEMTIME st = {};
        GetLocalTime(&st);
        std::fprintf(f, "%02u:%02u:%02u pid=%lu %-26s hr=0x%08lX %s\n",
                     st.wHour, st.wMinute, st.wSecond, (unsigned long)GetCurrentProcessId(),
                     what, (unsigned long)hr,
                     FAILED(hr) ? "FAIL" : (hr == S_FALSE ? "S_FALSE" : "OK"));
        std::fclose(f);
    }
}

std::vector<std::wstring> SettingsCandidates() {
    std::vector<std::wstring> list;
    const wchar_t* env = _wgetenv(L"DAPENG_SETTINGS_EXE");
    if (env && *env) list.emplace_back(env);

    const std::wstring dir = ModuleDir();
    if (!dir.empty()) {
        list.push_back(dir + L"\\dapeng_settings.exe");
        list.push_back(dir + L"\\settings\\dapeng_settings.exe");
        /* 开发态：DLL 在 platforms\windows\build\ 下，设置页在 apps\settings\build 下 */
        list.push_back(dir +
            L"\\..\\..\\..\\apps\\settings\\build\\windows\\x64\\runner\\Release\\dapeng_settings.exe");
    }
    list.emplace_back(L"C:\\Program Files\\DapengIme\\dapeng_settings.exe");
    return list;
}

}  // namespace

/* ------------------------------------------------------------------ */
/* 语言栏按钮的实现                                                    */
/* ------------------------------------------------------------------ */

namespace {

class CLangBarButton : public ITfLangBarItemButton {
public:
    CLangBarButton(REFCLSID clsid, const wchar_t* description) : ref_(1), clsid_(clsid) {
        wcsncpy(desc_, description && *description ? description : kDisplayName,
                TF_LBI_DESC_MAXLEN - 1);
        desc_[TF_LBI_DESC_MAXLEN - 1] = L'\0';
    }

    /* IUnknown */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) ||
            IsEqualIID(riid, IID_ITfLangBarItem) ||
            IsEqualIID(riid, IID_ITfLangBarItemButton)) {
            *ppv = static_cast<ITfLangBarItemButton*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return (ULONG)InterlockedIncrement(&ref_);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }

    /* ITfLangBarItem */
    HRESULT STDMETHODCALLTYPE GetInfo(TF_LANGBARITEMINFO* info) override {
        if (!info) return E_INVALIDARG;
        info->clsidService = clsid_;
        info->guidItem = kItemGuid;
        /* BTN_BUTTON：可点击的按钮；SHOWNINTRAY：语言栏最小化后也留在托盘区域。
           调试时可用 DAPENG_LANGBAR_STYLE=0x10000 之类的值覆盖，定位样式相关的问题 */
        info->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY;
        if (const char* over = std::getenv("DAPENG_LANGBAR_STYLE")) {
            info->dwStyle = (DWORD)std::strtoul(over, nullptr, 0);
        }
        info->ulSort = 0;
        wcsncpy(info->szDescription, desc_, TF_LBI_DESC_MAXLEN - 1);
        info->szDescription[TF_LBI_DESC_MAXLEN - 1] = L'\0';
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetStatus(DWORD* status) override {
        if (!status) return E_INVALIDARG;
        *status = 0;  /* 可见、可用、不按下 */
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Show(WINBOOL /*show*/) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE GetTooltipString(BSTR* tooltip) override {
        if (!tooltip) return E_INVALIDARG;
        const wchar_t* text = L"大鹏输入法 · 右键打开配置";
        *tooltip = SysAllocString(text);
        return *tooltip ? S_OK : E_OUTOFMEMORY;
    }

    /* ITfLangBarItemButton */
    HRESULT STDMETHODCALLTYPE OnClick(TfLBIClick click, POINT, const RECT*) override {
        /* 左键直接打开配置；右键由系统回调 InitMenu 弹菜单 */
        if (click == TF_LBI_CLK_LEFT) LangBar_OpenSettings();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE InitMenu(ITfMenu* menu) override {
        if (!menu) return E_INVALIDARG;

        struct Entry {
            UINT id;
            const wchar_t* text;
        };
        const Entry entries[] = {
            {kCmdSettings,   L"配置(&S)…"},
            {kCmdOpenFolder, L"打开配置目录(&O)"},
            {kCmdAbout,      L"关于大鹏输入法(&A)"},
        };
        for (const Entry& e : entries) {
            const ULONG cch = (ULONG)wcslen(e.text);
            /* dwFlags=0：普通菜单项；hbmp/hbmpMask=nullptr：不带图标；ppMenu=nullptr：不是子菜单 */
            menu->AddMenuItem(e.id, 0, nullptr, nullptr, e.text, cch, nullptr);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnMenuSelect(UINT id) override {
        switch (id) {
        case kCmdSettings:
            LangBar_OpenSettings();
            break;
        case kCmdOpenFolder: {
            const std::wstring dir = DataDir();
            if (!dir.empty()) {
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
        }
        case kCmdAbout: {
            std::wstring msg = kDisplayName;
            msg += L" ";
            msg += kVersion;
            msg += L"\n\n本地词典 + 本地词频：无网络、无账号、无遥测。\n"
                   L"配置文件：%LOCALAPPDATA%\\DapengIme\\config.json\n"
                   L"帮助：右键图标 → 配置";
            MessageBoxW(nullptr, msg.c_str(), L"关于大鹏输入法",
                        MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
            break;
        }
        default:
            break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetIcon(HICON* icon) override {
        if (!icon) return E_INVALIDARG;
        *icon = nullptr;    /* 不给图标，语言栏就用 GetText 的"中"字 */
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetText(BSTR* text) override {
        if (!text) return E_INVALIDARG;
        *text = SysAllocString(L"中");
        return *text ? S_OK : E_OUTOFMEMORY;
    }

private:
    ~CLangBarButton() = default;

    volatile LONG ref_;
    CLSID clsid_;
    WCHAR desc_[TF_LBI_DESC_MAXLEN];
};

}  // namespace

/* ------------------------------------------------------------------ */
/* 对外接口                                                            */
/* ------------------------------------------------------------------ */

struct LangBarItem {
    CLangBarButton* button = nullptr;
    ITfLangBarItemMgr* mgr = nullptr;   /* 自己持有一份，Destroy 时用它 RemoveItem */
};

void LangBar_OpenSettings() {
    const std::vector<std::wstring> candidates = SettingsCandidates();
    for (const std::wstring& path : candidates) {
        if (!FileExists(path)) continue;
        const std::wstring dir = ModuleDir();
        HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr,
                                    dir.empty() ? nullptr : dir.c_str(), SW_SHOWNORMAL);
        if ((INT_PTR)r > 32) return;
    }

    std::wstring msg = L"没有找到配置程序 dapeng_settings.exe。\n\n已查找：\n";
    for (const std::wstring& path : candidates) {
        msg += L"  ";
        msg += path;
        msg += L"\n";
    }
    msg += L"\n请先编译设置页（需要 Visual Studio 的「使用 C++ 的桌面开发」工作负载）：\n"
           L"  apps\\settings\\build_windows.bat\n\n"
           L"编译产物 dapeng_settings.exe 放到安装目录（默认 C:\\Program Files\\DapengIme\\）后，\n"
           L"菜单即可直接打开。";
    MessageBoxW(nullptr, msg.c_str(), L"大鹏输入法 · 配置",
                MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

LangBarItem* LangBar_Create(REFCLSID clsid_service, const wchar_t* description,
                            ITfThreadMgr* thread_mgr) {
    LangBarItem* item = new (std::nothrow) LangBarItem();
    if (!item) return nullptr;

    item->button = new (std::nothrow) CLangBarButton(clsid_service, description);
    if (!item->button) {
        delete item;
        return nullptr;
    }

    /* 取语言栏项管理器。两条路都试：
       1) TSF 导出的工厂函数 TF_CreateLangBarItemMgr
       2) 线程管理器的 QI（IID_ITfLangBarItemMgr）
       某些宿主只支持其中一条，AddItem 失败就换另一条再试。 */
    ITfLangBarItemMgr* mgrs[2] = {nullptr, nullptr};
    const char* names[2] = {"factory mgr", "thread mgr"};
    int count = 0;

    HMODULE msctf = GetModuleHandleW(L"msctf.dll");
    if (!msctf) msctf = LoadLibraryW(L"msctf.dll");
    if (msctf) {
        typedef HRESULT(WINAPI* CreateFn)(ITfLangBarItemMgr**);
        CreateFn create = (CreateFn)GetProcAddress(msctf, "TF_CreateLangBarItemMgr");
        if (create) {
            const HRESULT hr = create(&mgrs[count]);
            LogHr("TF_CreateLangBarItemMgr", hr);
            if (mgrs[count]) ++count;
        }
    }
    if (thread_mgr) {
        ITfLangBarItemMgr* m = nullptr;
        const HRESULT hr = thread_mgr->QueryInterface(IID_ITfLangBarItemMgr, (void**)&m);
        LogHr("QI(thread_mgr)ItemMgr", hr);
        if (m && (count == 0 || m != mgrs[0])) mgrs[count++] = m;
        else if (m) m->Release();
    }

    for (int i = 0; i < count; ++i) {
        const HRESULT hr = mgrs[i]->AddItem(static_cast<ITfLangBarItem*>(item->button));
        LogHr(i == 0 ? "AddItem(factory mgr)" : "AddItem(thread mgr)", hr);
        if (SUCCEEDED(hr)) {
            item->mgr = mgrs[i];
            break;
        }
        mgrs[i]->Release();
        mgrs[i] = nullptr;
    }

    if (!item->mgr) {
        OutputDebugStringA("[DapengIME] langbar: no item manager / AddItem failed\n");
        item->button->Release();
        delete item;
        return nullptr;
    }
    OutputDebugStringA("[DapengIME] langbar: item added\n");
    return item;
}

void LangBar_Destroy(LangBarItem* item) {
    if (!item) return;
    if (item->mgr && item->button) {
        item->mgr->RemoveItem(static_cast<ITfLangBarItem*>(item->button));
    }
    if (item->mgr) item->mgr->Release();
    if (item->button) item->button->Release();
    delete item;
}
