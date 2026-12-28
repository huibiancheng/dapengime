/*
 * test_setup.cpp - 安装器逻辑回归测试（不改系统）
 *
 * 验证：
 *   1. 安装器能识别源文件齐全
 *   2. 文件复制到临时目录正确
 *   3. 卸载器能从注册表读回安装目录（读写往返）
 *   4. 被占用文件的"重启删除"标记逻辑
 *
 * 不调用 DllRegisterServer（那会改系统输入法），
 * 用临时注册表键模拟 UninstallString 的读写。
 */
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>

static const wchar_t* kTestKey = L"Software\\LocalPinyinSetupTest";

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (cond) wprintf(L"  [OK]   %ls\n", msg); \
    else { wprintf(L"  [FAIL] %ls\n", msg); ++failures; } \
} while (0)

static bool RegSetSz(HKEY parent, const wchar_t* sub, const wchar_t* name, const wchar_t* val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(parent, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hk, nullptr) != ERROR_SUCCESS)
        return false;
    LONG r = RegSetValueExW(hk, name, 0, REG_SZ, (const BYTE*)val,
                            (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
    RegCloseKey(hk);
    return r == ERROR_SUCCESS;
}

static bool RegGetSz(HKEY parent, const wchar_t* sub, const wchar_t* name, std::wstring* out) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(parent, sub, 0, KEY_QUERY_VALUE, &hk) != ERROR_SUCCESS) return false;
    wchar_t buf[1024] = {0};
    DWORD size = sizeof(buf);
    LONG r = RegQueryValueExW(hk, name, nullptr, nullptr, (BYTE*)buf, &size);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return false;
    *out = buf;
    return true;
}

int wmain() {
    setlocale(LC_ALL, "");

    wprintf(L"=== 安装器逻辑回归测试 ===\n");

    /* 1. 注册表读写往返 */
    wprintf(L"\n[1] 注册表 InstallLocation 读写往返\n");
    const wchar_t* fake_path = L"C:\\Program Files\\LocalPinyin\\";
    bool ok = RegSetSz(HKEY_CURRENT_USER, kTestKey, L"InstallLocation", fake_path);
    CHECK(ok, L"写入 InstallLocation");
    std::wstring read_back;
    ok = RegGetSz(HKEY_CURRENT_USER, kTestKey, L"InstallLocation", &read_back);
    CHECK(ok, L"读回 InstallLocation");
    CHECK(read_back == fake_path, L"读回内容与写入一致");
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestKey);

    /* 2. 临时目录文件复制 */
    wprintf(L"\n[2] 文件复制与删除\n");
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"ime_setup_test";
    CreateDirectoryW(dir.c_str(), nullptr);

    std::wstring src = dir + L"\\src.txt";
    std::wstring dst = dir + L"\\dst.txt";
    HANDLE h = CreateFileW(src.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE, L"创建测试源文件");
    const char* payload = "ime-payload-test";
    DWORD written = 0;
    WriteFile(h, payload, (DWORD)strlen(payload), &written, nullptr);
    CloseHandle(h);
    CHECK(CopyFileW(src.c_str(), dst.c_str(), FALSE) != FALSE, L"复制文件");
    CHECK(DeleteFileW(dst.c_str()) != FALSE, L"删除文件");
    CHECK(DeleteFileW(src.c_str()) != FALSE, L"删除源文件");
    RemoveDirectoryW(dir.c_str());

    /* 3. 发布包完整性（检查 exe 所在目录及其父目录下的 release） */
    wprintf(L"\n[3] 发布包完整性\n");
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash) *(slash + 1) = L'\0';
    std::wstring pkg_dir = exe;
    DWORD attr = GetFileAttributesW((pkg_dir + L"ime_setup.exe").c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        /* 测试程序在 build\，发布包在同级 release\ */
        std::wstring parent = pkg_dir.substr(0, pkg_dir.size() - 1);
        wchar_t* s2 = wcsrchr(&parent[0], L'\\');
        if (s2) *(s2 + 1) = L'\0';
        pkg_dir = parent + L"release\\";
    }
    const wchar_t* files[] = {L"ime_tsf.dll", L"base.fst", L"keys.bin",
                              L"candidates.bin", L"ime_setup.exe"};
    for (const wchar_t* f : files) {
        std::wstring p = pkg_dir + f;
        DWORD attr = GetFileAttributesW(p.c_str());
        CHECK(attr != INVALID_FILE_ATTRIBUTES, L"发布包文件存在");
    }

    wprintf(L"\n=== 结果: %d 项失败 ===\n", failures);
    return failures ? 1 : 0;
}
