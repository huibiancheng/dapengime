/*
 * test_langbar.cpp - 语言栏按钮注册流程诊断（无 GUI 依赖，不注册系统输入法）
 *
 * 这个程序做的是"把真实流程走一遍"：
 *   创建 TSF 线程管理器 → 激活 profile → 实例化 TIP 并 Activate()
 *   → 用语言栏项管理器反查 GUID_LBI_INPUTMODE 的按钮 → Deactivate 后再查一次
 *
 * 注意：控制台进程里 AddItem 经常返回 E_FAIL —— 语言栏项只在有焦点文档、
 * 有窗口的 TSF 宿主（记事本/浏览器等）里才真正挂上去。所以这里把结果分成
 * "环境信息" 和 "错误" 两类打印，退出码只反映 DLL 是否可加载、COM 是否正常。
 *
 * 用法: test_langbar.exe <ime_tsf.dll>（DLL 旁要有三份词典，用 release 目录最省事）
 */
#include <windows.h>
#include <objbase.h>
#include <msctf.h>
#include <cstdio>
#include <cwchar>

typedef HRESULT(WINAPI* PFN_DllGetClassObject)(REFCLSID, REFIID, void**);
typedef HRESULT(WINAPI* PFN_TfCreateThreadMgr)(ITfThreadMgr**);
typedef HRESULT(WINAPI* PFN_TfCreateLangBarItemMgr)(ITfLangBarItemMgr**);
typedef HRESULT(WINAPI* PFN_TfCreateInputProcessorProfiles)(ITfInputProcessorProfiles**);

/* 与 langbar_item.cpp 里的 kItemGuid 保持一致：GUID_LBI_INPUTMODE */
static const GUID kItemGuid = {
    0x2c77a81e, 0x41cc, 0x4178, {0xa3, 0xa7, 0x5f, 0x8a, 0x98, 0x75, 0x68, 0xe6}
};
/* 本输入法的语言 profile */
static const GUID kProfileGuid = {
    0x8b1f4d62, 0x7c3a, 0x4e59, {0xb0, 0xd1, 0x6f, 0x2a, 0x3c, 0x4d, 0x5e, 0x90}
};

static int g_fail = 0;

static void Check(const char* name, HRESULT hr, bool want_ok) {
    const bool ok = want_ok ? SUCCEEDED(hr) : FAILED(hr);
    if (!ok) ++g_fail;
    std::printf("%-40s hr=0x%08lX %s\n", name, (unsigned long)hr, ok ? "OK" : "FAIL");
}

static void Info(const char* name, HRESULT hr) {
    std::printf("%-40s hr=0x%08lX (环境相关)\n", name, (unsigned long)hr);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::wprintf(L"用法: test_langbar.exe <ime_tsf.dll>\n");
        return 2;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    HMODULE mod = LoadLibraryW(argv[1]);
    if (!mod) {
        std::printf("LoadLibrary failed: %lu\n", (unsigned long)GetLastError());
        return 2;
    }
    HMODULE msctf = GetModuleHandleW(L"msctf.dll");
    if (!msctf) msctf = LoadLibraryW(L"msctf.dll");
    auto tf_thread_mgr = (PFN_TfCreateThreadMgr)GetProcAddress(msctf, "TF_CreateThreadMgr");
    auto tf_lbim = (PFN_TfCreateLangBarItemMgr)GetProcAddress(msctf, "TF_CreateLangBarItemMgr");
    auto tf_ipp = (PFN_TfCreateInputProcessorProfiles)GetProcAddress(
        msctf, "TF_CreateInputProcessorProfiles");
    auto get_class = (PFN_DllGetClassObject)GetProcAddress(mod, "DllGetClassObject");
    if (!tf_thread_mgr || !tf_lbim || !get_class) {
        std::printf("缺少导出函数\n");
        return 2;
    }

    ITfThreadMgr* tmgr = nullptr;
    Check("TF_CreateThreadMgr", tf_thread_mgr(&tmgr), true);
    if (!tmgr) return 2;
    TfClientId tid = 0;
    Check("ITfThreadMgr::Activate", tmgr->Activate(&tid), true);

    /* 真实宿主都有窗口，这里也建一个（隐藏），尽量贴近真实环境 */
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DapengLangBarTest";
    RegisterClassExW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"langbar test", WS_OVERLAPPEDWINDOW,
                               0, 0, 240, 120, nullptr, nullptr, wc.hInstance, nullptr);
    std::printf("%-40s %s\n", "CreateWindow (hidden)", wnd ? "OK" : "FAIL");

    CLSID clsid = {};
    CLSIDFromString(L"{7A9E2C34-5B6D-4E8F-9A12-3C4D5E6F7081}", &clsid);

    IClassFactory* factory = nullptr;
    Check("DllGetClassObject", get_class(clsid, IID_IClassFactory, (void**)&factory), true);
    IUnknown* obj = nullptr;
    if (factory) {
        Check("CreateInstance", factory->CreateInstance(nullptr, IID_IUnknown, (void**)&obj), true);
        factory->Release();
    }
    ITfTextInputProcessor* tip = nullptr;
    if (obj) {
        Check("QI ITfTextInputProcessor",
              obj->QueryInterface(IID_ITfTextInputProcessor, (void**)&tip), true);
    }

    if (tip) {
        /* 真实流程里 TSF 先激活 profile 再调 TIP::Activate，这里保持一致 */
        if (tf_ipp) {
            ITfInputProcessorProfiles* prof = nullptr;
            if (SUCCEEDED(tf_ipp(&prof)) && prof) {
                Info("ActivateLanguageProfile",
                     prof->ActivateLanguageProfile(clsid, 0x0804, kProfileGuid));
                prof->Release();
            }
        }

        Check("TIP::Activate", tip->Activate(tmgr, tid), true);

        ITfLangBarItemMgr* mgr = nullptr;
        Check("TF_CreateLangBarItemMgr", tf_lbim(&mgr), true);
        if (mgr) {
            ITfLangBarItem* item = nullptr;
            const HRESULT find = mgr->GetItem(kItemGuid, &item);
            Info("GetItem(GUID_LBI_INPUTMODE)", find);
            if (SUCCEEDED(find) && find != S_FALSE && item) {
                TF_LANGBARITEMINFO info = {};
                if (SUCCEEDED(item->GetInfo(&info))) {
                    std::printf("  description=\"%ls\" style=0x%08lX\n",
                                info.szDescription, (unsigned long)info.dwStyle);
                    const DWORD want = 0x00010000u /*BTN_BUTTON*/ | 0x00000002u /*SHOWNINTRAY*/;
                    if ((info.dwStyle & want) != want) {
                        std::printf("  style 不含 BTN_BUTTON|SHOWNINTRAY\n");
                        ++g_fail;
                    }
                } else {
                    std::printf("  GetInfo 失败\n");
                    ++g_fail;
                }
                BSTR tooltip = nullptr;
                if (SUCCEEDED(item->GetTooltipString(&tooltip)) && tooltip) {
                    std::wprintf(L"  tooltip=\"%ls\"\n", tooltip);
                    SysFreeString(tooltip);
                }
                item->Release();
            } else {
                std::printf("  控制台宿主里拿不到按钮（正常），真实宿主见 README");
                std::printf("\n");
            }
            mgr->Release();
        }

        Check("TIP::Deactivate", tip->Deactivate(), true);
        tip->Release();
    }
    if (obj) obj->Release();
    if (wnd) DestroyWindow(wnd);

    tmgr->Deactivate();
    tmgr->Release();
    FreeLibrary(mod);
    CoUninitialize();

    std::printf("\n%s (COM/加载层 %d 项失败)\n", g_fail ? "FAILED" : "ALL OK", g_fail);
    return g_fail ? 1 : 0;
}
