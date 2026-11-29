/*
 * test_tsf.cpp - 不注册系统输入法，直接验证 TSF DLL 的 COM 导出
 * 用法: test_tsf.exe <ime_tsf.dll>
 */
#include <windows.h>
#include <objbase.h>
#include <msctf.h>
#include <cstdio>
#include <cwchar>

typedef HRESULT(WINAPI* PFN_DllGetClassObject)(REFCLSID, REFIID, void**);
typedef HRESULT(WINAPI* PFN_DllCanUnloadNow)();

static void PrintHr(const char* name, HRESULT hr) {
    std::printf("%-32s hr=0x%08lX %s\n", name, (unsigned long)hr,
                SUCCEEDED(hr) ? "OK" : "FAIL");
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::wprintf(L"用法: test_tsf.exe <ime_tsf.dll>\n");
        return 1;
    }
    CoInitialize(nullptr);

    HMODULE mod = LoadLibraryW(argv[1]);
    if (!mod) {
        std::printf("LoadLibrary failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }

    auto get_class = (PFN_DllGetClassObject)GetProcAddress(mod, "DllGetClassObject");
    auto can_unload = (PFN_DllCanUnloadNow)GetProcAddress(mod, "DllCanUnloadNow");
    if (!get_class || !can_unload) {
        std::printf("缺少导出函数\n");
        FreeLibrary(mod);
        return 1;
    }

    CLSID clsid = {};
    CLSIDFromString(L"{7A9E2C34-5B6D-4E8F-9A12-3C4D5E6F7081}", &clsid);

    IClassFactory* factory = nullptr;
    HRESULT hr = get_class(clsid, IID_IClassFactory, (void**)&factory);
    PrintHr("DllGetClassObject", hr);
    if (FAILED(hr) || !factory) { FreeLibrary(mod); return 1; }

    IUnknown* obj = nullptr;
    hr = factory->CreateInstance(nullptr, IID_IUnknown, (void**)&obj);
    PrintHr("CreateInstance", hr);
    factory->Release();
    if (FAILED(hr) || !obj) { FreeLibrary(mod); return 1; }

    ITfTextInputProcessor* tip = nullptr;
    hr = obj->QueryInterface(IID_ITfTextInputProcessor, (void**)&tip);
    PrintHr("QI ITfTextInputProcessor", hr);
    if (tip) tip->Release();

    ITfKeyEventSink* sink = nullptr;
    hr = obj->QueryInterface(IID_ITfKeyEventSink, (void**)&sink);
    PrintHr("QI ITfKeyEventSink", hr);
    if (sink) sink->Release();

    ITfCompositionSink* comp = nullptr;
    hr = obj->QueryInterface(IID_ITfCompositionSink, (void**)&comp);
    PrintHr("QI ITfCompositionSink", hr);
    if (comp) comp->Release();

    obj->Release();
    PrintHr("DllCanUnloadNow (expect S_OK)", can_unload());

    FreeLibrary(mod);
    CoUninitialize();
    return 0;
}
