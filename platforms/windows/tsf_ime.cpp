/*
 * tsf_ime.cpp - 大鹏输入法 (dapeng) 的 Windows TSF 外壳
 *
 * 设计目标：
 *   - in-proc COM DLL，被加载到使用 TSF 的进程
 *   - 实现 ITfTextInputProcessor + ITfKeyEventSink + ITfCompositionSink
 *     + ITfThreadMgrEventSink（换输入框时收尾组成串）
 *   - 拼音串作为 composition 文本显示，候选窗口用 GDI 自绘
 *   - 所有词典/用户词频查询都走 core/ 的纯 C ABI，无任何网络代码
 *
 * 构建：见 build_ts.bat
 */

#define INITGUID
#include <initguid.h>
#include <windows.h>
#include <msctf.h>
#include <commctrl.h>
#include <objbase.h>
#include <shlwapi.h>

#include "ime_session.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

/* 诊断日志：写 %TEMP%\dapeng-ime-debug.log，用来定位"点候选却上屏拼音"
   这类焦点竞态。正式版默认关闭；需要排查时设 DAPENG_DEBUG_LOG=1 开启。
   诊断构建可加 -DDAPENG_LOG_DEFAULT=1 把默认值翻成开。 */
static void DbgLog(const char* fmt, ...) {
    static const bool enabled = []() {
        char v[8] = {0};
        if (GetEnvironmentVariableA("DAPENG_DEBUG_LOG", v, sizeof v) > 0) {
            return v[0] != '0';
        }
#ifdef DAPENG_LOG_DEFAULT
        return DAPENG_LOG_DEFAULT;
#else
        return false;   /* 正式版：默认关 */
#endif
    }();
    if (!enabled) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    wchar_t path[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, path);
    wcsncat_s(path, MAX_PATH, L"dapeng-ime-debug.log", _TRUNCATE);
    FILE* f = _wfopen(path, L"a");
    if (!f) return;
    SYSTEMTIME st = {};
    GetSystemTime(&st);
    fprintf(f, "%02d:%02d:%02d.%03d tid=%lu ", st.wHour, st.wMinute, st.wSecond,
            st.wMilliseconds, (unsigned long)GetCurrentThreadId());
    fputs(line, f);
    fputc('\n', f);
    fclose(f);
}

#include "../../core/include/ime_core.h"
#include "../../core/include/ime_config.h"
#include "langbar_item.h"

/* ------------------------------------------------------------------ */
/* GUID 定义                                                           */
/* ------------------------------------------------------------------ */

/* 本输入法：CLSID 与语言 profile GUID（固定，升级时不要改） */
DEFINE_GUID(CLSID_LocalPinyinIme,
    0x7a9e2c34, 0x5b6d, 0x4e8f, 0x9a, 0x12, 0x3c, 0x4d, 0x5e, 0x6f, 0x70, 0x81);
DEFINE_GUID(GUID_LocalPinyinProfile,
    0x8b1f4d62, 0x7c3a, 0x4e59, 0xb0, 0xd1, 0x6f, 0x2a, 0x3c, 0x4d, 0x5e, 0x90);

/* CLSID_TF_* 由 MinGW 的 libuuid 提供，链接 -luuid 即可 */

/* TSF 类别 GUID（Predefined Category Values） */
DEFINE_GUID(GUID_TFCAT_CATEGORY_OF_TIP_LOCAL,
    0x534c48c1, 0x0607, 0x4098, 0xa5, 0x21, 0x4f, 0xc8, 0x99, 0xc7, 0x3e, 0x90);
DEFINE_GUID(GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT_LOCAL,
    0x13a016df, 0x560b, 0x46cd, 0x94, 0x7a, 0x4c, 0x3a, 0xf1, 0xe0, 0xe3, 0x5d);
DEFINE_GUID(GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT_LOCAL,
    0x25504fb4, 0x7bab, 0x4bc1, 0x9c, 0x69, 0xcf, 0x81, 0x89, 0x0f, 0x0e, 0xf5);
DEFINE_GUID(GUID_TFCAT_TIPCAP_UIELEMENTENABLED_LOCAL,
    0x49d2f9cf, 0x1f5e, 0x11d7, 0xa6, 0xd3, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c);

/* MinGW 的 libuuid 并不保证导出全部 msctf 接口 IID（SDL 就为 IID_ITfThreadMgr
   自己定义过一份），所以这两个按 Windows SDK 里的值为准自己定义，
   免得换工具链时链接期冒缺符号。值来自 msctf.tlb。 */
static const GUID kIID_ITfSource_Local =
    {0x4EA48A35, 0x60AE, 0x446F, {0x8F, 0xD6, 0xE6, 0xA8, 0xD8, 0x24, 0x59, 0xF7}};
static const GUID kIID_ITfThreadMgrEventSink_Local =
    {0xAA80E80E, 0x2021, 0x11D2, {0x93, 0xE0, 0x00, 0x60, 0xB0, 0x67, 0xB8, 0x6E}};

static const wchar_t* kClsidString = L"{7A9E2C34-5B6D-4E8F-9A12-3C4D5E6F7081}";
static const wchar_t* kProfileString = L"{8B1F4D62-7C3A-4E59-B0D1-6F2A3C4D5E90}";

/* ------------------------------------------------------------------ */
/* 注册自愈                                                            */
/* ------------------------------------------------------------------ */

/* 若 HKCU 下某 DWORD 不等于 want 就写进去；已经正确则不碰。
   返回 true 表示这次真的写盘了。 */
static bool EnsureRegDword(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD want) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                        nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD cur = 0, sz = sizeof(cur), type = 0;
    bool need = true;
    if (RegQueryValueExW(hk, name, nullptr, &type, (BYTE*)&cur, &sz) == ERROR_SUCCESS &&
        type == REG_DWORD && cur == want) {
        need = false;
    }
    bool wrote = false;
    if (need) {
        wrote = RegSetValueExW(hk, name, 0, REG_DWORD,
                               (const BYTE*)&want, sizeof(want)) == ERROR_SUCCESS;
    }
    RegCloseKey(hk);
    return wrote;
}

/* 在"语言"设置里删除其他输入法（例如卸掉微软拼音）时，Windows 会重建用户
   输入法配置：把 HKCU\Software\Microsoft\CTF\TIP 下所有"每用户启用"记录
   清空，还会把 LangBar\ShowStatus 置 0。结果是本输入法在注册表里存在、
   但被判定为未启用，任务栏的输入法指示器就整片消失——用户表现为
   "删了微软拼音之后，大鹏输入法在任务栏里没了"。

   这里补两处，且只在状态不对时才写：
     1) 本 profile 的 Enable = 1（每用户启用标志，TSF 靠它决定是否列出）
     2) 输入指示器被关掉时重新打开（ShowStatus = 1）
   注册（安装）时调一次；每次 Activate 再兜一次，因为用户完全可能在装完
   之后才去删别的输入法。 */
static void EnsureUserProfileEnabled() {
    std::wstring prof = std::wstring(L"Software\\Microsoft\\CTF\\TIP\\") + kClsidString +
                        L"\\LanguageProfile\\0x00000804\\" + kProfileString;
    EnsureRegDword(HKEY_CURRENT_USER, prof.c_str(), L"Enable", 1);
    EnsureRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\CTF\\LangBar", L"ShowStatus", 1);
}

/* 拉起托盘程序（dapeng_tray.exe，与本 DLL 同目录）。
   Windows 8 起任务栏输入指示器不再承载第三方 TSF 语言栏项，
   AddItem 一律 E_FAIL（实测见 %TEMP%\dapeng_langbar.log），
   所以"右键图标出菜单"改由独立托盘进程提供，这也是小狼毫/PIME 的做法。
   每次进程只尝试一次，失败不重试，绝不阻塞打字。 */
static void GetModuleDir(std::wstring* dir);   /* 定义在下方 */

static void EnsureTrayProcess() {
    static bool tried = false;
    if (tried) return;
    tried = true;

    /* 已有实例在跑就直接返回；互斥体名与 tray_app.cpp 中一致 */
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\DapengImeTray");
    if (mutex) {
        CloseHandle(mutex);
        return;
    }

    std::wstring dir;
    GetModuleDir(&dir);
    std::wstring exe = dir + L"dapeng_tray.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + exe + L"\"";
    if (CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

/* 显示名：中文系统显示"大鹏输入法"，英文系统显示"dapeng" */
static const wchar_t* DisplayName() {
    LANGID lang = GetUserDefaultUILanguage();
    return PRIMARYLANGID(lang) == LANG_CHINESE ? L"大鹏输入法" : L"dapeng";
}

/* ------------------------------------------------------------------ */
/* 全局状态                                                            */
/* ------------------------------------------------------------------ */

static HINSTANCE g_hinst = nullptr;
static volatile LONG g_lock_count = 0;
static ATOM g_candidate_class = 0;

static bool IsEqualGuidSafe(REFIID a, REFIID b) {
    return IsEqualIID(a, b) != FALSE;
}

/* UTF-8 串是否为单个字符（只数首字节） */
static bool IsSingleCharUtf8(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n == 1;
}

/* UTF-8 串的字符数（只数首字节） */
static int Utf8Count(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

/* 是否可能是简拼（只打了声母）：纯小写字母、2~12 个。
   单字母不查——一个字母当声母能对上成千上万个词，只会污染首屏。 */
static bool IsAbbrevInput(const std::string& s) {
    if (s.size() < 2 || s.size() > 12) return false;
    for (char c : s) {
        if (c < 'a' || c > 'z') return false;
    }
    return true;
}

static std::wstring Utf8ToWide(const char* s) {
    if (!s || !*s) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &out[0], n);
    return out;
}

static std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n,
                        nullptr, nullptr);
    return out;
}

static void GetModuleDir(std::wstring* dir) {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(g_hinst, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    *dir = path;
}

/* ------------------------------------------------------------------ */
/* 候选窗口                                                            */
/* ------------------------------------------------------------------ */

class CTsfTextService;

static LRESULT CALLBACK CandidateWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static void EnsureCandidateClass() {
    if (g_candidate_class) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = CandidateWndProc;
    wc.hInstance = g_hinst;
    wc.lpszClassName = L"LocalPinyinImeCandidate";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    g_candidate_class = RegisterClassExW(&wc);
}

/* ------------------------------------------------------------------ */
/* 编辑会话                                                            */
/* ------------------------------------------------------------------ */

enum EditOp {
    OP_START = 1,
    OP_UPDATE,
    OP_COMMIT,
    OP_CANCEL,
    OP_INSERT,     /* 没有组成、直接往光标处插文本（全角标点用） */
    OP_UNDO_CHARS, /* 撤销已上屏中文：caret = 要删的 UTF-16 字符数 */
    OP_SYNC_CURSOR /* 只读：查询光标在 composition 中的字符偏移 */
};

class CEditSession : public ITfEditSession {
public:
    CEditSession(CTsfTextService* svc, EditOp op, const std::wstring& text,
                 int caret = -1)
        : ref_(1), svc_(svc), op_(op), text_(text), caret_(caret) {}
    virtual ~CEditSession() {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualGuidSafe(riid, IID_IUnknown) ||
            IsEqualGuidSafe(riid, IID_ITfEditSession)) {
            *ppv = static_cast<ITfEditSession*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP DoEditSession(TfEditCookie ec) override;

private:
    volatile LONG ref_;
    CTsfTextService* svc_;
    EditOp op_;
    std::wstring text_;
    /** composition 内光标位置（宽字符偏移）；-1 表示放到末尾 */
    int caret_;
};

/* ------------------------------------------------------------------ */
/* 文本服务                                                            */
/* ------------------------------------------------------------------ */

class CTsfTextService
    : public ITfTextInputProcessor
    , public ITfKeyEventSink
    , public ITfCompositionSink
    , public ITfThreadMgrEventSink
{
public:
    CTsfTextService();
    virtual ~CTsfTextService();

    /* IUnknown */
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    /* ITfTextInputProcessor */
    STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override;
    STDMETHODIMP Deactivate() override;

    /* ITfKeyEventSink */
    STDMETHODIMP OnSetFocus(BOOL fForeground) override;
    STDMETHODIMP OnTestKeyDown(ITfContext* pic, WPARAM wp, LPARAM lp, BOOL* pfEaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext* pic, WPARAM wp, LPARAM lp, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyDown(ITfContext* pic, WPARAM wp, LPARAM lp, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyUp(ITfContext* pic, WPARAM wp, LPARAM lp, BOOL* pfEaten) override;
    STDMETHODIMP OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* pfEaten) override;

    /* ITfCompositionSink */
    STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite, ITfComposition* pComposition) override;

    /* ITfThreadMgrEventSink：线程内换了文档/控件时我们才知道。
       注意 OnSetFocus(ITfDocumentMgr*, ITfDocumentMgr*) 与
       ITfKeyEventSink::OnSetFocus(BOOL) 是两个不同的接口方法，
       语义也不同（后者只看整线程焦点进出）。 */
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr* pdim) override;
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* pdim) override;
    STDMETHODIMP OnSetFocus(ITfDocumentMgr* pdimFocus,
                            ITfDocumentMgr* pdimPrevFocus) override;
    STDMETHODIMP OnPushContext(ITfContext* pic) override;
    STDMETHODIMP OnPopContext(ITfContext* pic) override;

    /* 供 CEditSession 调用 */
    HRESULT DoEditSessionInternal(TfEditCookie ec, EditOp op, const std::wstring& text,
                                  int caret);

    /* 供候选窗口绘制/点击（横排分页：页码 + 每页候选数） */
    /* 每页候选数来自配置文件（默认 9，范围 3-9，受数字键 1-9 限制） */
    int PageSize() const { return page_size_; }
    /* 右侧页码导航区宽度（‹ 3/10 ›），绘制与点击命中共用 */
    static const int kPageNavWidth = 82;
    int CandidateCount() const { return (int)candidates_.size(); }
    int PageCount() const {
        const int ps = page_size_ > 0 ? page_size_ : IME_PAGE_SIZE_DEFAULT;
        return candidates_.empty() ? 1 : ((int)candidates_.size() + ps - 1) / ps;
    }
    int PageIndex() const { return page_; }
    std::wstring CandidateText(int i) const {
        if (i < 0 || i >= (int)candidates_.size()) return std::wstring();
        return Utf8ToWide(candidates_[i].word);
    }
    int SelectedIndex() const { return selected_; }
    int CellWidth() const { return cell_width_; }
    /* 把屏幕格子序号(0..PageSize()-1)换算成候选数组下标 */
    int CellToIndex(int cell) const { return page_ * page_size_ + cell; }
    void OnCandidateClicked(int index);
    /* 候选窗页码区点击翻页：delta = -1 上一页 / +1 下一页 */
    void OnPageNavClicked(int delta);

private:
    HRESULT RequestEdit(EditOp op, const std::wstring& text, int caret = -1);
    void RefreshCandidates();
    void ShowCandidate();
    void HideCandidate();
    void RepositionCandidate();
    void UpdateCaretRect(TfEditCookie ec);
    bool ShouldEatKey(WPARAM wp) const;
    /* 配置：读取 config.json（候选数、翻页键），激活与重新获得焦点时刷新 */
    void ReloadConfig();
    bool IsPagePrevKey(WPARAM wp) const;
    bool IsPageNextKey(WPARAM wp) const;
    void CommitCurrent();
    /* 提交当前候选，并把 tail（全角标点）紧跟其后一起上屏 */
    void CommitCurrentWithTail(const std::wstring& tail);
    void EnterCharStage();
    void CancelComposition();
    /* 结束当前组成串：先尽力在旧上下文里撤掉，再无条件把本地状态归零 */
    void AbandonComposition();
    /* 只清本地状态（放弃 composition_ 引用、复位会话、隐藏候选窗），不碰文档 */
    void DropComposition();
    void ResetCompositionState();
    /* 把 core 会话里的缓冲/光标/模式镜像回外壳显示字段（判断仍全在 core） */
    void SyncFromCore();
    /* 拼音光标：从输入框当前选区同步，退格删光标前、字母插光标处 */
    void SyncPinyinCursor();
    /* 把 committed_prefix_ + pinyin_ 写回 composition，并把光标放回 pinyin_cursor_ */
    void UpdateCompositionText();
    int PrefixChars() const;

private:
    volatile LONG ref_;
    ITfThreadMgr* thread_mgr_;
    ITfContext* context_;
    ITfComposition* composition_;
    TfClientId client_id_;
    DWORD thread_cookie_;
    /* ITfThreadMgrEventSink 的 cookie（TF_INVALID_COOKIE 表示没挂上） */
    DWORD thread_sink_cookie_;
    bool activated_;
    bool composing_;

    /* STAGE_PHRASE = 默认：最长完美匹配前缀的词优先；STAGE_CHAR = Tab 强制首音节单字 */
    enum Stage { STAGE_PHRASE = 0, STAGE_CHAR = 1 };
    Stage stage_;
    /* 模糊模式：按 ` 切换，用编辑距离 <=3 在整本词典里找只差几个字母的词，
       用于"手滑打错键"（nihap → 你好）。选完一个词后自动退出。 */
    bool fuzzy_mode_;
    /* 引号成对交替：true = 下一次出左引号 */
    bool dquote_open_;
    bool squote_open_;
    std::string committed_prefix_;         /* 已选字，core 会话的镜像，仅供显示 */

    ImeEngine* engine_;
    /* 唯一持有输入法逻辑的对象：缓冲、排序、学词、成词链、回退决策 */
    ImeSession* session_;
    std::string pinyin_;
    /** 光标在 pinyin_ 中的字节位置（拼音是 ASCII，等同字符数） */
    int pinyin_cursor_;
    /** OP_SYNC_CURSOR 的查询结果（composition 内宽字符偏移），-1 未知 */
    int cursor_query_result_;
    std::vector<ImeCandidate> candidates_;
    int selected_;
    int page_;                 /* 当前页码（0 起） */
    int page_size_;            /* 每页候选数，来自配置文件（默认 9） */
    ImeConfig cfg_;            /* 用户配置：候选数 + 翻页键 */
    std::string config_path_;  /* config.json 完整路径，Activate 时解析一次 */

    HWND candidate_hwnd_;
    RECT caret_rect_;
    int cell_width_;           /* 横排每格宽度，Reposition 计算后供绘制/点击复用 */

    /* 语言栏按钮（任务栏图标右键菜单：配置/打开配置目录/关于）。
       语言栏项按线程注册，所以跟着本实例 Activate/Deactivate 生死。 */
    LangBarItem* langbar_;
};

CTsfTextService::CTsfTextService()
    : ref_(1), thread_mgr_(nullptr), context_(nullptr), composition_(nullptr),
      client_id_(0), thread_cookie_(TF_INVALID_COOKIE),
      thread_sink_cookie_(TF_INVALID_COOKIE),
      activated_(false), composing_(false), engine_(nullptr), session_(nullptr),
      pinyin_cursor_(0),
      cursor_query_result_(-1), selected_(0), page_(0),
      page_size_(IME_PAGE_SIZE_DEFAULT),
      stage_(STAGE_PHRASE), fuzzy_mode_(false),
      dquote_open_(false), squote_open_(false),
      candidate_hwnd_(nullptr), cell_width_(60), langbar_(nullptr) {
    caret_rect_ = {0, 0, 0, 0};
    InterlockedIncrement(&g_lock_count);
}

CTsfTextService::~CTsfTextService() {
    if (langbar_) { LangBar_Destroy(langbar_); langbar_ = nullptr; }
    if (session_) { ime_session_close(session_); session_ = nullptr; }
    if (engine_) { ime_close(engine_); engine_ = nullptr; }
    InterlockedDecrement(&g_lock_count);
}

STDMETHODIMP CTsfTextService::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (IsEqualGuidSafe(riid, IID_IUnknown) ||
        IsEqualGuidSafe(riid, IID_ITfTextInputProcessor)) {
        *ppv = static_cast<ITfTextInputProcessor*>(this);
    } else if (IsEqualGuidSafe(riid, IID_ITfKeyEventSink)) {
        *ppv = static_cast<ITfKeyEventSink*>(this);
    } else if (IsEqualGuidSafe(riid, IID_ITfCompositionSink)) {
        *ppv = static_cast<ITfCompositionSink*>(this);
    } else if (IsEqualGuidSafe(riid, kIID_ITfThreadMgrEventSink_Local)) {
        *ppv = static_cast<ITfThreadMgrEventSink*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) CTsfTextService::AddRef() {
    return (ULONG)InterlockedIncrement(&ref_);
}

STDMETHODIMP_(ULONG) CTsfTextService::Release() {
    ULONG r = (ULONG)InterlockedDecrement(&ref_);
    if (!r) delete this;
    return r;
}

STDMETHODIMP CTsfTextService::Activate(ITfThreadMgr* ptim, TfClientId tid) {
    if (!ptim) return E_INVALIDARG;
    if (activated_) return S_OK;

    /* 每次激活都自查一次启用状态。用户可能在安装之后才去删别的输入法，
       那种操作会把这里的 Enable 一起清掉，下次切回来就再也切不进来。 */
    EnsureUserProfileEnabled();

    thread_mgr_ = ptim;
    thread_mgr_->AddRef();
    client_id_ = tid;

    /* 词典是只读资源，放 DLL 同目录；用户词库要可写，
       放 %LOCALAPPDATA%\DapengIme（Program Files 下普通用户没有写权限） */
    std::wstring dir;
    GetModuleDir(&dir);
    std::wstring fst = dir + L"base.fst";
    std::wstring keys = dir + L"keys.bin";
    std::wstring cand = dir + L"candidates.bin";

    /* 用户词库要可写，放 %LOCALAPPDATA%\DapengIme（Program Files 下普通用户没有写权限）。
       路径规则与配置文件共用 core 的 ime_config_* 助手，
       保证 Flutter 设置页写配置的目录，和这里读写词库的目录是同一个。 */
    char user_a[512] = {0};
    if (ime_config_user_dict_path(user_a, (int)sizeof user_a) <= 0) {
        /* 环境变量异常时退回 DLL 同目录：只读目录下学不到词，但不影响打字 */
        const int n = WideCharToMultiByte(CP_ACP, 0, (dir + L"user.txt").c_str(), -1,
                                          user_a, (int)sizeof user_a, nullptr, nullptr);
        if (n <= 0) user_a[0] = '\0';
    }

    int wlen = WideCharToMultiByte(CP_ACP, 0, fst.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string fst_a((size_t)wlen, '\0');
    WideCharToMultiByte(CP_ACP, 0, fst.c_str(), -1, &fst_a[0], wlen, nullptr, nullptr);
    wlen = WideCharToMultiByte(CP_ACP, 0, keys.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string keys_a((size_t)wlen, '\0');
    WideCharToMultiByte(CP_ACP, 0, keys.c_str(), -1, &keys_a[0], wlen, nullptr, nullptr);
    wlen = WideCharToMultiByte(CP_ACP, 0, cand.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string cand_a((size_t)wlen, '\0');
    WideCharToMultiByte(CP_ACP, 0, cand.c_str(), -1, &cand_a[0], wlen, nullptr, nullptr);

    /* WideCharToMultiByte 会把结尾 '\0' 也写进去，去掉它 */
    if (!fst_a.empty() && fst_a.back() == '\0') fst_a.pop_back();
    if (!keys_a.empty() && keys_a.back() == '\0') keys_a.pop_back();
    if (!cand_a.empty() && cand_a.back() == '\0') cand_a.pop_back();

    engine_ = ime_open(fst_a.c_str(), keys_a.c_str(), cand_a.c_str(), user_a);
    if (!engine_) {
        /* 词典缺失时仍然激活键盘拦截没有意义，直接失败 */
        const char* err = ime_last_error();
        OutputDebugStringA("[LocalPinyinIME] ime_open failed: ");
        OutputDebugStringA(err ? err : "unknown");
        OutputDebugStringA("\n");
        return E_FAIL;
    }
    if (session_) { ime_session_close(session_); session_ = nullptr; }
    session_ = ime_session_create(engine_);

    /* 读用户配置：每页候选数 + 翻页键。文件不存在就用默认值（9 个 / - =） */
    ReloadConfig();

    /* 注册键盘事件接收器 */
    ITfKeystrokeMgr* kmgr = nullptr;
    HRESULT hr = thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, (void**)&kmgr);
    if (SUCCEEDED(hr) && kmgr) {
        hr = kmgr->AdviseKeyEventSink(tid, static_cast<ITfKeyEventSink*>(this), TRUE);
        if (SUCCEEDED(hr)) thread_cookie_ = 1;
        kmgr->Release();
    }

    /* 注册线程事件接收器：同一个进程里用户点另一个输入框时，
       OnSetFocus(BOOL) 不会触发，只有这里能知道焦点换了控件。
       不挂它的话，旧组成串和候选窗会一直挂在不属于它的文档上。 */
    ITfSource* src = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(kIID_ITfSource_Local, (void**)&src)) && src) {
        if (FAILED(src->AdviseSink(kIID_ITfThreadMgrEventSink_Local,
                                   static_cast<ITfThreadMgrEventSink*>(this),
                                   &thread_sink_cookie_))) {
            thread_sink_cookie_ = TF_INVALID_COOKIE;
        }
        src->Release();
    }

    EnsureCandidateClass();

    /* 任务栏图标 + 右键菜单：交给独立托盘进程。
       （Win8+ 语言栏已不接受第三方 TSF 项，AddItem 必失败，详见 EnsureTrayProcess）
       设 DAPENG_TRY_LANGBAR=1 时仍会尝试注册语言栏项，仅用于日后排查系统行为变化。 */
    EnsureTrayProcess();
    {
        char env[8] = {0};
        if (GetEnvironmentVariableA("DAPENG_TRY_LANGBAR", env, (DWORD)sizeof env) > 0) {
            langbar_ = LangBar_Create(CLSID_LocalPinyinIme, L"大鹏输入法", thread_mgr_);
        }
    }
    activated_ = true;
    return S_OK;
}

STDMETHODIMP CTsfTextService::Deactivate() {
    if (!activated_) return S_OK;

    if (langbar_) { LangBar_Destroy(langbar_); langbar_ = nullptr; }
    /* 停用前把组成串真正结束掉，不能让它在文档里留着 */
    AbandonComposition();
    HideCandidate();
    if (candidate_hwnd_) {
        DestroyWindow(candidate_hwnd_);
        candidate_hwnd_ = nullptr;
    }

    ITfSource* src = nullptr;
    if (thread_mgr_ && SUCCEEDED(thread_mgr_->QueryInterface(kIID_ITfSource_Local, (void**)&src)) && src) {
        if (thread_sink_cookie_ != TF_INVALID_COOKIE) {
            src->UnadviseSink(thread_sink_cookie_);
            thread_sink_cookie_ = TF_INVALID_COOKIE;
        }
        src->Release();
    }

    ITfKeystrokeMgr* kmgr = nullptr;
    if (thread_mgr_ && SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, (void**)&kmgr)) && kmgr) {
        kmgr->UnadviseKeyEventSink(client_id_);
        kmgr->Release();
    }
    thread_cookie_ = 0;

    if (composition_) { composition_->Release(); composition_ = nullptr; }
    if (context_) { context_->Release(); context_ = nullptr; }
    if (thread_mgr_) { thread_mgr_->Release(); thread_mgr_ = nullptr; }
    if (session_) { ime_session_close(session_); session_ = nullptr; }
    if (engine_) { ime_close(engine_); engine_ = nullptr; }

    activated_ = false;
    composing_ = false;
    ResetCompositionState();
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnSetFocus(BOOL fForeground) {
    DbgLog("keysink focus fg=%d composing=%d comp=%p cand=%zu", fForeground ? 1 : 0,
           composing_ ? 1 : 0, (void*)composition_, candidates_.size());
    if (!fForeground) {
        /* 失焦必须当场结束 composition。以前这里只隐藏候选窗，
           组成串留在输入框里、状态机停在"正在组字"，
           回来再打字就全落在失效的编辑会话上——候选照出，却怎么选都不上屏 */
        AbandonComposition();
        /* 换应用就断上下文：上一个上屏词属于别的窗口，
           拿它去算 bigram 只会教坏组句 */
        if (engine_) ime_break_context(engine_);
    } else {
        /* 回到前台时重读配置：用户在设置页改完保存，切回编辑器立刻生效，
           不用重启进程或重新切换输入法。文件很小，开销可忽略。 */
        const int old_size = page_size_;
        ReloadConfig();
        if (page_size_ != old_size && composing_) {
            RefreshCandidates();
            ShowCandidate();
        }
        /* 语言栏按钮在 Activate 时可能挂不上（那一刻线程还没有焦点文档），
           这里只补一次托盘进程；语言栏项在 Win8+ 已被系统废弃，不再重试 */
        EnsureTrayProcess();
    }
    return S_OK;
}

/* 同一个线程里换了文档/控件（用户点了另一个输入框）。
   这时旧 composition 归属旧控件，必须在这里结束；
   只换 context_ 指针的话，后面的 OP_UPDATE/OP_COMMIT 都会打在做错的
   上下文上失败，表现就是候选能出、选中却上不了屏。 */
STDMETHODIMP CTsfTextService::OnSetFocus(ITfDocumentMgr* pdimFocus,
                                         ITfDocumentMgr* pdimPrevFocus) {
    DbgLog("doc focus composing=%d comp=%p focus=%p", composing_ ? 1 : 0,
           (void*)composition_, (void*)pdimFocus);
    (void)pdimPrevFocus;
    if (!composing_ && !composition_) return S_OK;

    bool same_context = false;
    if (context_ && pdimFocus) {
        ITfContext* top = nullptr;
        if (SUCCEEDED(pdimFocus->GetTop(&top)) && top) {
            same_context = (top == context_);
            top->Release();
        }
    }
    if (!same_context) AbandonComposition();
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnInitDocumentMgr(ITfDocumentMgr*) { return S_OK; }
STDMETHODIMP CTsfTextService::OnUninitDocumentMgr(ITfDocumentMgr*) { return S_OK; }
STDMETHODIMP CTsfTextService::OnPushContext(ITfContext*) { return S_OK; }
STDMETHODIMP CTsfTextService::OnPopContext(ITfContext*) { return S_OK; }

static bool CtrlOrAltDown() {
    return (GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
           (GetKeyState(VK_MENU) & 0x8000) != 0;
}

static bool IsLetterKey(WPARAM wp) {
    return wp >= 'A' && wp <= 'Z';
}

/* 单引号：汉语拼音的音节分隔符（xi'an = 西安，qi'e = 企鹅）。
   没有它的时候，"xian" 只当一个音节（先/线/现），"qie" 只当「切」——
   这是输入法的通行约定，也是组句能给对"我要先"的前提。
   只在拼写过程中生效，且必须紧跟字母、不能连着两个。 */
static bool IsApostropheKey(WPARAM wp) {
    return wp == VK_OEM_7;
}

/* 字母键该不该大写：Shift 与 CapsLock 异或，和系统行为一致。
   大鹏没有中英模式，Shift 只影响大小写，不切换语言。 */
static bool UpperLetter() {
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool caps = (GetKeyState(VK_CAPITAL) & 1) != 0;
    return shift != caps;
}

static char LetterChar(WPARAM wp, bool upper) {
    return upper ? (char)wp : (char)(wp - 'A' + 'a');
}

/* 引擎只认小写 a-z：查询/学习用这份，显示与上屏保留用户输入的原样大小写 */
static std::string LowerAscii(const std::string& s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return out;
}

/* 去掉音节分隔符：词典键里没有 '（xi'an 查的键就是 xian），学词时也不能带 */
static std::string NoApostrophe(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c != '\'') out.push_back(c);
    }
    return out;
}

/* 引擎给出的 pinyin_len 数的是字母，pinyin_ 里却可能夹着 '。
   按字母数定位到原串下标，并顺手吃掉紧跟的分隔符（留在串首没有意义）。 */
static size_t CutAfterLetters(const std::string& s, int letters) {
    size_t i = 0;
    int seen = 0;
    while (i < s.size() && seen < letters) {
        if (s[i] != '\'') ++seen;
        ++i;
    }
    if (i < s.size() && s[i] == '\'') ++i;
    return i;
}

/* 中性键名（配置文件里存的）→ Windows 虚拟键码。
   配置存名字而不是 VK，同一份 config.json 才能在 Linux/macOS/Android 上复用。 */
static bool KeyNameEq(const char* a, const char* b) {
    while (*a && *b) {
        char x = *a++;
        char y = *b++;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

static WPARAM VkOfKeyName(const char* name) {
    struct Pair { const char* name; WPARAM vk; };
    static const Pair kMap[] = {
        { "Minus",        VK_OEM_MINUS  },   /* - */
        { "Equal",        VK_OEM_PLUS   },   /* = */
        { "LeftBracket",  VK_OEM_4      },   /* [ */
        { "RightBracket", VK_OEM_6      },   /* ] */
        { "Comma",        VK_OEM_COMMA  },   /* , */
        { "Period",       VK_OEM_PERIOD },   /* . */
        { "Slash",        VK_OEM_2      },   /* / */
        { "Semicolon",    VK_OEM_1      },   /* ; */
        { "Quote",        VK_OEM_7      },   /* ' */
        { "Backslash",    VK_OEM_5      },   /* \ */
        { "PageUp",       VK_PRIOR      },
        { "PageDown",     VK_NEXT       },
        { "LeftArrow",    VK_LEFT       },
        { "RightArrow",   VK_RIGHT      },
    };
    for (const Pair& p : kMap) {
        if (KeyNameEq(name, p.name)) return p.vk;
    }
    return 0;
}

/* 逗号分隔的键名列表里有没有映射到 wp 的键 */
static bool ListHasVk(const char* list, WPARAM wp) {
    if (!list || !*list || wp == 0) return false;
    char token[32];
    const char* p = list;
    while (*p) {
        while (*p == ',' || *p == ' ') ++p;
        if (!*p) break;
        size_t n = 0;
        while (*p && *p != ',' && n + 1 < sizeof token) token[n++] = *p++;
        token[n] = '\0';
        while (*p && *p != ',') ++p;
        if (VkOfKeyName(token) == wp) return true;
    }
    return false;
}

void CTsfTextService::ReloadConfig() {
    if (config_path_.empty()) {
        char buf[512] = {0};
        if (ime_config_path(buf, (int)sizeof buf) <= 0) return;
        config_path_ = buf;
    }

    ime_config_load(config_path_.c_str(), &cfg_);

    /* 设置页「清空用户词库」：设置页删词库文件并写 .clear-user 标记，
       引擎在这里真正清内存（ime_user_wipe）并删标记。ReloadConfig 在
       激活/焦点变化时调用，清空后切回打字窗口即生效。 */
    {
        const size_t sep = config_path_.find_last_of("\\/");
        if (sep != std::string::npos) {
            const std::string marker = config_path_.substr(0, sep + 1) + ".clear-user";
            if (GetFileAttributesA(marker.c_str()) != INVALID_FILE_ATTRIBUTES) {
                ime_user_wipe(engine_);
                DeleteFileA(marker.c_str());
            }
        }
    }

    int ps = cfg_.candidates_per_page;
    if (ps < IME_PAGE_SIZE_MIN) ps = IME_PAGE_SIZE_MIN;
    if (ps > IME_PAGE_SIZE_MAX) ps = IME_PAGE_SIZE_MAX;

    if (ps != page_size_) {
        const int old = page_size_;
        page_size_ = ps;
        /* 每页数变了：把高亮/页码夹回合法范围，别停在不存在的页上 */
        if (!candidates_.empty()) {
            const int pages = PageCount();
            if (page_ >= pages) page_ = pages - 1;
            if (page_ < 0) page_ = 0;
            const int base = page_ * page_size_;
            if (selected_ < base || selected_ >= base + page_size_) selected_ = base;
            if (old == 0) selected_ = 0;
        }
    }

    OutputDebugStringA("[LocalPinyinIME] config: page_size=");
    {
        char num[8];
        std::snprintf(num, sizeof num, "%d", page_size_);
        OutputDebugStringA(num);
    }
    OutputDebugStringA(" prev=");
    OutputDebugStringA(cfg_.page_prev_keys);
    OutputDebugStringA(" next=");
    OutputDebugStringA(cfg_.page_next_keys);
    OutputDebugStringA("\n");
}

bool CTsfTextService::IsPagePrevKey(WPARAM wp) const {
    if (wp == VK_PRIOR) return true;        /* PageUp 永远保留，不受配置影响 */
    return ListHasVk(cfg_.page_prev_keys, wp);
}

bool CTsfTextService::IsPageNextKey(WPARAM wp) const {
    if (wp == VK_NEXT) return true;         /* PageDown 同理 */
    return ListHasVk(cfg_.page_next_keys, wp);
}

/* ------------------------------------------------------------------ */
/* 中文标点：中文模式下按 , . ; : ? ! 等直接出全角                      */
/* ------------------------------------------------------------------ */

static bool ShiftDown() {
    return (GetKeyState(VK_SHIFT) & 0x8000) != 0;
}

/* 需要转全角的键（VK_OEM_3 ` 无 Shift 时留给模糊搜索，不在此列） */
static bool IsPunctVk(WPARAM wp) {
    switch (wp) {
    case VK_OEM_COMMA: case VK_OEM_PERIOD: case VK_OEM_2:
    case VK_OEM_1: case VK_OEM_4: case VK_OEM_6: case VK_OEM_5:
    case VK_OEM_MINUS: case VK_OEM_PLUS: case VK_OEM_7:
        return true;
    default:
        return false;
    }
}

/* 键 -> 全角标点；空串表示这个键不转。
   引号成对出现，用 dq / sq 记录下一次该出左还是右。 */
static std::wstring PunctText(WPARAM wp, bool shift, bool* dq, bool* sq) {
    if (!shift) {
        switch (wp) {
        case VK_OEM_COMMA:  return L"，";
        case VK_OEM_PERIOD: return L"。";
        case VK_OEM_2:      return L"、";
        case VK_OEM_1:      return L"；";
        case VK_OEM_4:      return L"【";
        case VK_OEM_6:      return L"】";
        case VK_OEM_5:      return L"、";
        case VK_OEM_MINUS:  return L"－";
        case VK_OEM_PLUS:   return L"＝";
        case VK_OEM_7:
            if (!sq) return L"‘";
            *sq = !*sq;
            return *sq ? L"‘" : L"’";
        default:            return std::wstring();
        }
    }
    switch (wp) {
    case '1': return L"！";
    case '2': return L"＠";
    case '3': return L"＃";
    case '4': return L"￥";
    case '5': return L"％";
    case '6': return L"……";
    case '7': return L"＆";
    case '8': return L"＊";
    case '9': return L"（";
    case '0': return L"）";
    case VK_OEM_MINUS:  return L"——";
    case VK_OEM_PLUS:   return L"＋";
    case VK_OEM_4:      return L"｛";
    case VK_OEM_6:      return L"｝";
    case VK_OEM_5:      return L"｜";
    case VK_OEM_1:      return L"：";
    case VK_OEM_COMMA:  return L"《";
    case VK_OEM_PERIOD: return L"》";
    case VK_OEM_2:      return L"？";
    case VK_OEM_3:      return L"～";
    case VK_OEM_7:
        if (!dq) return L"“";
        *dq = !*dq;
        return *dq ? L"“" : L"”";
    default:            return std::wstring();
    }
}

bool CTsfTextService::ShouldEatKey(WPARAM wp) const {
    if (CtrlOrAltDown()) return false;
    if (IsLetterKey(wp)) return true;          /* 未组成时开始拼音，组成时追加 */
    if (cfg_.fullwidth_punct) {
        if (IsPunctVk(wp)) return true;                 /* 中文标点：直接吃掉并输出全角 */
        if (ShiftDown() && wp >= '0' && wp <= '9') return true;   /* Shift+数字 -> ！＠＃… */
    }
    if (!composing_) return false;
    /* 拼写中的单引号是音节分隔符（xi'an），要吃掉；没在拼写时交给标点逻辑 */
    if (IsApostropheKey(wp)) return true;
    if (wp == VK_BACK || wp == VK_RETURN || wp == VK_ESCAPE ||
        wp == VK_SPACE || wp == VK_TAB ||             /* Tab 进逐字阶段 */
        wp == VK_OEM_3 ||                            /* ` 切换模糊搜索 */
        wp == VK_UP || wp == VK_DOWN ||
        IsPagePrevKey(wp) || IsPageNextKey(wp) ||    /* 配置的翻页键 + PageUp/PageDown */
        (wp >= '0' && wp <= '9')) {
        return true;
    }
    return false;
}

STDMETHODIMP CTsfTextService::OnTestKeyDown(ITfContext*, WPARAM wp, LPARAM, BOOL* pfEaten) {
    if (!pfEaten) return E_POINTER;
    *pfEaten = ShouldEatKey(wp) ? TRUE : FALSE;
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnTestKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* pfEaten) {
    if (!pfEaten) return E_POINTER;
    *pfEaten = FALSE;
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnKeyDown(ITfContext* pic, WPARAM wp, LPARAM, BOOL* pfEaten) {
    if (!pfEaten) return E_POINTER;
    *pfEaten = FALSE;
    if (!ShouldEatKey(wp)) return S_OK;

    *pfEaten = TRUE;
    if (pic && context_ != pic) {
        /* 换输入框：先结束上一个框里的组成串，再换 context_。
           顺序反了就会留下归属旧文档的 composition_ */
        AbandonComposition();
        if (context_) context_->Release();
        context_ = pic;
        context_->AddRef();
    }

    if (!composing_) {
        if (!IsLetterKey(wp)) {
            /* 中文模式下的标点：不组成也直接出全角 */
            std::wstring pt = PunctText(wp, ShiftDown(), &dquote_open_, &squote_open_);
            if (!pt.empty()) RequestEdit(OP_INSERT, pt);
            return S_OK;
        }
        ResetCompositionState();
        {
            const char c = LetterChar(wp, UpperLetter());
            ime_session_insert(session_, std::string(1, c).c_str());
            SyncFromCore();
        }
        composing_ = true;
        RequestEdit(OP_START, Utf8ToWide(pinyin_.c_str()));
        RefreshCandidates();
        return S_OK;
    }

    /* 用户可能用鼠标点进了拼音中间：按输入框当前选区同步光标位置 */
    if (IsLetterKey(wp) || IsApostropheKey(wp) || wp == VK_BACK) {
        SyncPinyinCursor();
    }

    if (IsLetterKey(wp)) {
        /* 继续输入剩余拼音；composition 文本 = 已选字 + 剩余拼音 */
        if (pinyin_.size() < 32) {
            ime_session_set_cursor(session_, pinyin_cursor_);
            {
                const char c = LetterChar(wp, UpperLetter());
                ime_session_insert(session_, std::string(1, c).c_str());
            }
            SyncFromCore();
            UpdateCompositionText();
            RefreshCandidates();
        }
        return S_OK;
    }

    /* 单引号：显式音节边界。连着两个、或者打头都没意义，直接吃掉不作数 */
    if (IsApostropheKey(wp)) {
        if (pinyin_cursor_ > 0 && pinyin_cursor_ <= (int)pinyin_.size() &&
            pinyin_[pinyin_cursor_ - 1] != '\'' && pinyin_.size() < 32) {
            ime_session_set_cursor(session_, pinyin_cursor_);
            ime_session_insert(session_, "'");
            SyncFromCore();
            UpdateCompositionText();
            RefreshCandidates();
        }
        return S_OK;
    }

    /* 翻页：键位来自配置（默认 - / =），PageUp/PageDown 始终保留。
       放在 switch 之前，这样把翻页键配成 ←/→ 时也不会先走到"移动选中"分支。 */
    if (IsPagePrevKey(wp)) {
        if (page_ > 0) { --page_; selected_ = page_ * page_size_; ShowCandidate(); }
        return S_OK;
    }
    if (IsPageNextKey(wp)) {
        if (page_ + 1 < PageCount()) { ++page_; selected_ = page_ * page_size_; ShowCandidate(); }
        return S_OK;
    }

    /* 正在打字时按标点：先上屏当前候选，紧跟全角标点（与主流输入法一致） */
    {
        std::wstring pt = PunctText(wp, ShiftDown(), &dquote_open_, &squote_open_);
        if (!pt.empty()) {
            CommitCurrentWithTail(pt);
            return S_OK;
        }
    }

    switch (wp) {
    case VK_BACK: {
        /* 回退决策全在 core：删拼音 / 撤销已选词 / composition 结束后删字 */
        ime_session_set_cursor(session_, pinyin_cursor_);
        ImeBackspaceResult b;
        const int kind = ime_session_backspace(session_, &b);
        if (kind == IME_BACK_UNDO_WORD) {
            /* TSF 里已选词一直在 composition 中，core 还原拼音后
               直接刷新 preedit 即可，不能再去删应用文本 */
            (void)b;
            SyncFromCore();
            selected_ = 0;
            page_ = 0;
            UpdateCompositionText();
            RefreshCandidates();
        } else if (kind == IME_BACK_DELETE_PINYIN) {
            SyncFromCore();
            if (b.composition_active) {
                UpdateCompositionText();
                RefreshCandidates();
            } else {
                CancelComposition();
            }
        } else {
            CancelComposition();
        }
        break;
    }
    case VK_UP:
        if (!candidates_.empty()) {
            selected_ = (selected_ - 1 + (int)candidates_.size()) % (int)candidates_.size();
            page_ = selected_ / page_size_;   /* 跟随选中项翻页 */
            ShowCandidate();
        }
        break;
    case VK_DOWN:
        if (!candidates_.empty()) {
            selected_ = (selected_ + 1) % (int)candidates_.size();
            page_ = selected_ / page_size_;
            ShowCandidate();
        }
        break;
    case VK_TAB:
        /* Tab 强制首音节单字列表；选完一个字后自动回到词组优先流程 */
        if (!pinyin_.empty()) EnterCharStage();
        break;
    case VK_OEM_3:              /* ` 切换模糊搜索（编辑距离 <= 3） */
        if (!pinyin_.empty()) {
            if (session_) {
                ime_session_set_mode(session_, fuzzy_mode_ ? IME_SESSION_NORMAL
                                                         : IME_SESSION_FUZZY);
                SyncFromCore();
            }
            selected_ = 0;
            page_ = 0;
            RefreshCandidates();
        }
        break;
    case VK_SPACE:
        /* 空格：提交当前高亮的候选。翻页会把高亮重置到本页首格，
           所以"翻到第 N 页 + 空格"提交的是该页第一个，不会被拉回第一页；
           没翻页时高亮就是全局第一个，语义不变。
           想逐字选择请按 Tab，空格不用于进入逐字阶段。 */
        CommitCurrent();
        break;
    case VK_RETURN: {
        /* 回车：把"已选中文 + 剩余拼音"原样上屏。
           例：选中"有"后输入 wenti，回车输出"有wenti"，方便直接打英文。 */
        {
            ImeSessionResult r;
            if (ime_session_commit_raw(session_, &r) && r.text[0]) {
                RequestEdit(OP_COMMIT, Utf8ToWide(r.text));
            }
        }
        break;
    }
    case VK_ESCAPE:
        CancelComposition();
        break;
    default:
        if (wp >= '1' && wp <= '9') {
            int idx = CellToIndex(wp - '1');
            if (idx < (int)candidates_.size()) {
                selected_ = idx;
                CommitCurrent();
            }
        }
        break;
    }
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* pfEaten) {
    if (!pfEaten) return E_POINTER;
    *pfEaten = FALSE;
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnPreservedKey(ITfContext*, REFGUID, BOOL* pfEaten) {
    if (!pfEaten) return E_POINTER;
    *pfEaten = FALSE;
    return S_OK;
}

STDMETHODIMP CTsfTextService::OnCompositionTerminated(TfEditCookie ecWrite,
                                                       ITfComposition* pComposition) {
    /* 系统/应用自己 EndComposition 时不会走我们的 OP_COMMIT/OP_CANCEL，
       composition 文本（拼音）会被当作普通文本留在文档里。
       这里是我们最后能撤掉它的机会——用回调给的 ecWrite 直接清空 range。
       注意：正常的 OP_COMMIT/OP_CANCEL 已先把 composition_ 置空并 Release，
       所以那些路径不会重复进来清文本。 */
    DbgLog("composition terminated composing=%d comp_match=%d", composing_ ? 1 : 0,
           composition_ && pComposition == composition_ ? 1 : 0);
    if (composition_ && pComposition == composition_) {
        ITfRange* range = nullptr;
        if (SUCCEEDED(pComposition->GetRange(&range)) && range) {
            range->SetText(ecWrite, 0, L"", 0);
            range->Release();
        }
        composition_->Release();
        composition_ = nullptr;
    }
    composing_ = false;
    ResetCompositionState();
    HideCandidate();
    return S_OK;
}

HRESULT CTsfTextService::RequestEdit(EditOp op, const std::wstring& text, int caret) {
    if (!context_) {
        DropComposition();
        return E_FAIL;
    }
    CEditSession* session = new (std::nothrow) CEditSession(this, op, text, caret);
    if (!session) return E_OUTOFMEMORY;
    AddRef();  /* 会话同步执行，但保底防止异步回调时对象析构 */
    /* 注意：RequestEditSession 的返回值和会话自身的返回值是两个东西，
       以前把同一个变量同时当入参和返回值，会话失败被静默吞掉了 */
    HRESULT hr_session = S_OK;
    HRESULT hr = context_->RequestEditSession(
        client_id_, session, TF_ES_SYNC | TF_ES_READWRITE, &hr_session);
    session->Release();
    Release();
    if (SUCCEEDED(hr) && FAILED(hr_session)) hr = hr_session;
    /* 编辑会话失败说明上下文/文档已经不是我们以为的那个了：
       本地状态必须归零，否则后续按键全打在空气里，永远上不了屏 */
    if (FAILED(hr)) DropComposition();
    return hr;
}

HRESULT CTsfTextService::DoEditSessionInternal(TfEditCookie ec, EditOp op,
                                              const std::wstring& text, int caret) {
    if (!context_) return E_FAIL;

    switch (op) {
    case OP_START: {
        if (!composition_) {
            ITfContextComposition* cc = nullptr;
            HRESULT hr = context_->QueryInterface(IID_ITfContextComposition, (void**)&cc);
            if (FAILED(hr) || !cc) return E_FAIL;
            TF_SELECTION sel = {};
            ULONG fetched = 0;
            hr = context_->GetSelection(ec, 0, 1, &sel, &fetched);
            if (FAILED(hr) || fetched == 0 || !sel.range) {
                cc->Release();
                return E_FAIL;
            }
            hr = cc->StartComposition(ec, sel.range,
                                      static_cast<ITfCompositionSink*>(this), &composition_);
            sel.range->Release();
            cc->Release();
            if (FAILED(hr) || !composition_) return E_FAIL;
        }
        /* fall through */
    }
    case OP_UPDATE: {
        if (!composition_) return E_FAIL;
        ITfRange* range = nullptr;
        HRESULT hr = composition_->GetRange(&range);
        if (FAILED(hr) || !range) return E_FAIL;
        hr = range->SetText(ec, 0, text.c_str(), (LONG)text.size());
        range->Release();
        if (FAILED(hr)) return hr;
        /* 把光标放回组成串里：caret < 0 表示末尾，否则按字符偏移定位 */
        ITfRange* caretRange = nullptr;
        if (SUCCEEDED(composition_->GetRange(&caretRange)) && caretRange) {
            LONG pos = caret >= 0 ? caret : (LONG)text.size();
            if (pos < 0) pos = 0;
            if (pos > (LONG)text.size()) pos = (LONG)text.size();
            caretRange->Collapse(ec, TF_ANCHOR_START);
            LONG moved = 0;
            caretRange->ShiftEnd(ec, pos, &moved, nullptr);
            caretRange->Collapse(ec, TF_ANCHOR_END);
            TF_SELECTION sel = {};
            sel.range = caretRange;
            context_->SetSelection(ec, 1, &sel);
            caretRange->Release();
        }
        UpdateCaretRect(ec);
        return S_OK;
    }
    case OP_SYNC_CURSOR: {
        /* 只读：量出光标在 composition 文本里的字符偏移，供组字区中间编辑用 */
        cursor_query_result_ = -1;
        if (!composition_) return S_OK;
        ITfRange* compRange = nullptr;
        if (FAILED(composition_->GetRange(&compRange)) || !compRange) return S_OK;
        TF_SELECTION sel = {};
        ULONG fetched = 0;
        if (SUCCEEDED(context_->GetSelection(ec, 0, 1, &sel, &fetched)) &&
            fetched != 0 && sel.range) {
            ITfRange* upto = nullptr;
            if (SUCCEEDED(compRange->Clone(&upto)) && upto) {
                if (SUCCEEDED(upto->ShiftEndToRange(ec, sel.range, TF_ANCHOR_START))) {
                    wchar_t buf[512];
                    ULONG got = 0;
                    if (SUCCEEDED(upto->GetText(ec, 0, buf, 511, &got)) && got < 511) {
                        cursor_query_result_ = (int)got;
                    }
                }
                upto->Release();
            }
            sel.range->Release();
        }
        compRange->Release();
        return S_OK;
    }
    case OP_COMMIT: {
        DbgLog("op commit composing=%d comp=%p text='%s'", composing_ ? 1 : 0,
               (void*)composition_, text.c_str());
        if (!composition_) return E_FAIL;
        ITfRange* range = nullptr;
        HRESULT hr = composition_->GetRange(&range);
        if (SUCCEEDED(hr) && range) {
            range->SetText(ec, 0, text.c_str(), (LONG)text.size());
            TF_SELECTION sel = {};
            sel.range = range;
            context_->SetSelection(ec, 1, &sel);
            range->Release();
        }
        ITfComposition* comp = composition_;
        composition_ = nullptr;
        comp->EndComposition(ec);
        comp->Release();
        composing_ = false;
        ResetCompositionState();
        HideCandidate();
        return S_OK;
    }
    case OP_UNDO_CHARS: {
        /* 删除已上屏的中文（core 已把拼音还原到缓冲，这里只动系统文本） */
        if (caret <= 0) return S_OK;
        TF_SELECTION sel = {};
        ULONG fetched = 0;
        if (FAILED(context_->GetSelection(ec, 0, 1, &sel, &fetched)) ||
            fetched == 0 || !sel.range) return E_FAIL;
        sel.range->Collapse(ec, TF_ANCHOR_END);
        LONG moved = 0;
        sel.range->ShiftStart(ec, -caret, &moved, nullptr);
        sel.range->SetText(ec, 0, L"", 0);
        TF_SELECTION after = {};
        after.range = sel.range;
        context_->SetSelection(ec, 1, &after);
        sel.range->Release();
        return S_OK;
    }
    case OP_CANCEL: {
        if (!composition_) return S_OK;
        ITfRange* range = nullptr;
        if (SUCCEEDED(composition_->GetRange(&range)) && range) {
            range->SetText(ec, 0, L"", 0);
            range->Release();
        }
        ITfComposition* comp = composition_;
        composition_ = nullptr;
        comp->EndComposition(ec);
        comp->Release();
        composing_ = false;
        ResetCompositionState();
        HideCandidate();
        return S_OK;
    }
    case OP_INSERT: {
        /* 没有组成时直接插文本：全角标点走这里，不建 composition，
           所以不会在输入框里留下"虚线组成串"。 */
        TF_SELECTION sel = {};
        ULONG fetched = 0;
        if (FAILED(context_->GetSelection(ec, 0, 1, &sel, &fetched)) ||
            fetched == 0 || !sel.range) {
            return E_FAIL;
        }
        HRESULT hr = sel.range->SetText(ec, 0, text.c_str(), (LONG)text.size());
        if (SUCCEEDED(hr)) {
            sel.range->Collapse(ec, TF_ANCHOR_END);
            context_->SetSelection(ec, 1, &sel);
        }
        sel.range->Release();
        return hr;
    }
    }
    return E_INVALIDARG;
}

void CTsfTextService::UpdateCaretRect(TfEditCookie ec) {
    TF_SELECTION sel = {};
    ULONG fetched = 0;
    ITfRange* range = nullptr;
    ITfContextView* view = nullptr;
    if (FAILED(context_->GetSelection(ec, 0, 1, &sel, &fetched)) || fetched == 0 || !sel.range) {
        return;
    }
    if (SUCCEEDED(context_->GetActiveView(&view)) && view) {
        BOOL clipped = FALSE;
        RECT rc = {0, 0, 0, 0};
        if (SUCCEEDED(view->GetTextExt(ec, sel.range, &rc, &clipped))) {
            caret_rect_ = rc;
        }
        view->Release();
    }
    sel.range->Release();
}

void CTsfTextService::RefreshCandidates() {
    candidates_.clear();
    selected_ = 0;
    page_ = 0;
    if (!session_ || ime_session_empty(session_)) { HideCandidate(); return; }

    /* 查询、排序、过滤、去重全在 core；外壳只把结果画出来 */
    ImeCandidate buf[256];
    const int n = ime_session_query(session_, buf, 256);
    if (n > 0) candidates_.assign(buf, buf + n);
    SyncFromCore();

    if (candidates_.empty()) { HideCandidate(); return; }
    ShowCandidate();
}

void CTsfTextService::CommitCurrent() {
    if (!session_ || candidates_.empty()) return;
    ime_session_set_cursor(session_, pinyin_cursor_);

    ImeSessionResult r;
    if (!ime_session_select(session_, selected_, &r)) return;
    DbgLog("select kind=%d text='%s' composing=%d comp=%p", (int)r.kind, r.text,
           composing_ ? 1 : 0, (void*)composition_);
    SyncFromCore();
    selected_ = 0;
    page_ = 0;

    if (r.kind == IME_SEL_COMMITTED) {
        RequestEdit(OP_COMMIT, Utf8ToWide(r.text));
    } else {
        UpdateCompositionText();
        RefreshCandidates();
    }
}

void CTsfTextService::CommitCurrentWithTail(const std::wstring& tail) {
    if (!composing_) {
        if (!tail.empty()) RequestEdit(OP_INSERT, tail);
        return;
    }
    ImeSessionResult r;
    if (candidates_.empty()) {
        /* 没候选：已选前缀 + 剩余拼音原样上屏，再接标点 */
        if (!ime_session_commit_raw(session_, &r)) return;
    } else {
        ime_session_set_cursor(session_, pinyin_cursor_);
        if (!ime_session_select_with_tail(session_, selected_,
                                          WideToUtf8(tail).c_str(), &r)) return;
    }
    SyncFromCore();
    RequestEdit(OP_COMMIT, Utf8ToWide(r.text));
}

void CTsfTextService::EnterCharStage() {
    /* Tab：只显示首音节单字；选完一个字后 CommitCurrent 会回到词组优先 */
    char syl[32][32];
    int n = ime_split_syllables(LowerAscii(pinyin_).c_str(), syl, 32);
    if (n <= 0) return;
    if (session_) ime_session_set_mode(session_, IME_SESSION_CHAR);
    stage_ = STAGE_CHAR;
    selected_ = 0;
    page_ = 0;
    RefreshCandidates();
}

void CTsfTextService::CancelComposition() {
    RequestEdit(OP_CANCEL, std::wstring());
    /* 编辑会话里发现"没有 composition"时会直接成功返回，
       但 composing_ 可能还是 true——这里无条件再收一次尾 */
    DropComposition();
}

/* 结束组成串：先在原上下文里撤掉（清空文本 + EndComposition），
   再无条件把本地状态归零。旧文档失焦时 TSF 也会自己终止 composition，
   那条路上的 OnCompositionTerminated 只清指针；这里负责兜住它没被调到的情形。 */
void CTsfTextService::AbandonComposition() {
    if (!composing_ && !composition_) return;
    if (composition_) RequestEdit(OP_CANCEL, std::wstring());
    DropComposition();
}

void CTsfTextService::DropComposition() {
    if (composition_) {
        /* 编辑会话没跑成（上下文已失效）：放弃引用。
           旧文档上的组成串由 TSF 在失焦时终止，我们不再指向它 */
        composition_->Release();
        composition_ = nullptr;
    }
    composing_ = false;
    ResetCompositionState();
    HideCandidate();
}

void CTsfTextService::ResetCompositionState() {
    if (session_) ime_session_reset(session_);
    stage_ = STAGE_PHRASE;
    fuzzy_mode_ = false;
    committed_prefix_.clear();
    pinyin_.clear();
    pinyin_cursor_ = 0;
    cursor_query_result_ = -1;
    candidates_.clear();
    selected_ = 0;
    page_ = 0;
}

void CTsfTextService::SyncFromCore() {
    if (!session_) return;
    pinyin_ = ime_session_pinyin(session_);
    committed_prefix_ = ime_session_committed(session_);
    pinyin_cursor_ = ime_session_cursor(session_);
    const int m = ime_session_mode(session_);
    stage_ = (m == IME_SESSION_CHAR) ? STAGE_CHAR : STAGE_PHRASE;
    fuzzy_mode_ = (m == IME_SESSION_FUZZY);
}

int CTsfTextService::PrefixChars() const {
    return (int)Utf8ToWide(committed_prefix_.c_str()).size();
}

void CTsfTextService::SyncPinyinCursor() {
    cursor_query_result_ = -1;
    RequestEdit(OP_SYNC_CURSOR, std::wstring());
    int cur = (int)pinyin_.size();
    if (cursor_query_result_ >= 0) {
        cur = cursor_query_result_ - PrefixChars();
        if (cur < 0) cur = 0;
        if (cur > (int)pinyin_.size()) cur = (int)pinyin_.size();
    }
    pinyin_cursor_ = cur;
}

void CTsfTextService::UpdateCompositionText() {
    const std::string raw = committed_prefix_ + pinyin_;
    RequestEdit(OP_UPDATE, Utf8ToWide(raw.c_str()),
                PrefixChars() + pinyin_cursor_);
}

/* 横排候选窗尺寸：一行显示当前页最多 page_size 个候选。
 * 每格宽度按当前页最长候选自适应，但限制在 48~160px，
 * 总宽超出显示器可用宽度时整体收缩。 */
static void CalcCandidateLayout(const std::vector<ImeCandidate>& cand, int page, int page_size,
                                int* out_cell_w, int* out_width, int* out_height,
                                HDC dc, HFONT font) {
    if (page_size <= 0) page_size = IME_PAGE_SIZE_DEFAULT;
    int count = 0;
    for (int i = 0; i < page_size; ++i) {
        if (page * page_size + i < (int)cand.size()) ++count;
    }
    if (count == 0) count = 1;

    HFONT old = (HFONT)SelectObject(dc, font);
    int max_w = 40;   /* "1." 前缀 + 边距 */
    for (int i = 0; i < count; ++i) {
        int idx = page * page_size + i;
        if (idx >= (int)cand.size()) break;
        std::wstring w = Utf8ToWide(cand[idx].word);
        SIZE sz = {};
        if (GetTextExtentPoint32W(dc, w.c_str(), (int)w.size(), &sz)) {
            max_w = std::max(max_w, (int)sz.cx + 40);
        }
    }
    SelectObject(dc, old);
    int cell_w = std::min(std::max(max_w, 48), 160);
    *out_cell_w = cell_w;
    /* 为右侧页码预留独立空间，避免与最后一个候选格子重叠 */
    int pages = cand.empty() ? 1 : ((int)cand.size() + page_size - 1) / page_size;
    int page_w = pages > 1 ? CTsfTextService::kPageNavWidth : 0;
    *out_width = cell_w * count + 16 + page_w;
    *out_height = 46;   /* 单行高度 */
}

void CTsfTextService::RepositionCandidate() {
    if (!candidate_hwnd_) return;

    /* 用窗口 DC 计算横排布局 */
    HDC dc = GetDC(candidate_hwnd_);
    HFONT font = CreateFontW(20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
    int cell_w = 60, width = 360, height = 46;
    CalcCandidateLayout(candidates_, page_, PageSize(), &cell_w, &width, &height, dc, font);
    DeleteObject(font);
    ReleaseDC(candidate_hwnd_, dc);

    /* 若超出屏幕可用宽度，按屏幕宽度收缩 */
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromRect(&caret_rect_, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(mon, &mi)) {
        int avail = mi.rcWork.right - mi.rcWork.left - 16;
        if (width > avail) {
            width = avail;
            int pages = PageCount();
            int page_w = pages > 1 ? kPageNavWidth : 0;
            int visible = std::max(1, std::min(PageSize(), (int)candidates_.size() - page_ * PageSize()));
            cell_w = (width - 16 - page_w) / visible;
            if (cell_w < 24) cell_w = 24;
        }
    }

    int x = caret_rect_.left;
    int y = caret_rect_.bottom + 4;
    if (GetMonitorInfoW(mon, &mi)) {
        if (x + width > mi.rcWork.right) x = mi.rcWork.right - width;
        if (y + height > mi.rcWork.bottom) y = caret_rect_.top - height - 4;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    }
    cell_width_ = cell_w;
    SetWindowPos(candidate_hwnd_, HWND_TOPMOST, x, y, width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void CTsfTextService::ShowCandidate() {
    if (candidates_.empty()) { HideCandidate(); return; }
    EnsureCandidateClass();
    if (!candidate_hwnd_) {
        candidate_hwnd_ = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"LocalPinyinImeCandidate", L"",
            WS_POPUP, 0, 0, 360, 46,
            nullptr, nullptr, g_hinst, this);
        if (!candidate_hwnd_) return;
    }
    SetWindowLongPtrW(candidate_hwnd_, GWLP_USERDATA, (LONG_PTR)this);
    RepositionCandidate();
    InvalidateRect(candidate_hwnd_, nullptr, TRUE);
    UpdateWindow(candidate_hwnd_);
    ShowWindow(candidate_hwnd_, SW_SHOWNOACTIVATE);
}

void CTsfTextService::HideCandidate() {
    if (candidate_hwnd_) ShowWindow(candidate_hwnd_, SW_HIDE);
}

void CTsfTextService::OnCandidateClicked(int index) {
    DbgLog("click idx=%d cand=%zu composing=%d comp=%p pinyin='%s' sel=%d page=%d",
           index, candidates_.size(), composing_ ? 1 : 0, (void*)composition_,
           pinyin_.c_str(), selected_, page_);
    if (index < 0 || index >= (int)candidates_.size()) return;
    selected_ = index;
    CommitCurrent();
}

void CTsfTextService::OnPageNavClicked(int delta) {
    if (delta < 0) {
        if (page_ > 0) { --page_; selected_ = page_ * PageSize(); ShowCandidate(); }
    } else if (delta > 0) {
        if (page_ + 1 < PageCount()) { ++page_; selected_ = page_ * PageSize(); ShowCandidate(); }
    }
}

/* ------------------------------------------------------------------ */
/* 候选窗口过程                                                        */
/* ------------------------------------------------------------------ */

static LRESULT CALLBACK CandidateWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    CTsfTextService* svc = (CTsfTextService*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE:
        return 0;
    /* 点击候选窗时绝不能把焦点从宿主输入框挪走：一旦宿主失焦，
       TSF 会终止 composition，拼音就作为普通文本留在文档里，
       表现就是"鼠标点候选，上屏的却是拼音"。 */
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, (HBRUSH)(COLOR_WINDOW + 1));

        HPEN border = CreatePen(PS_SOLID, 1, RGB(120, 140, 170));
        HPEN oldpen = (HPEN)SelectObject(dc, border);
        Rectangle(dc, 0, 0, rc.right - 1, rc.bottom - 1);
        SelectObject(dc, oldpen);
        DeleteObject(border);

        if (svc) {
            HFONT font = CreateFontW(20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                     CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                                     DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
            HFONT oldfont = (HFONT)SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);

            int cell_w = svc->CellWidth();
            int page = svc->PageIndex();
            /* 一排横排格子：每格画序号 + 候选词，选中格高亮 */
            for (int cell = 0; cell < svc->PageSize(); ++cell) {
                int idx = svc->CellToIndex(cell);
                if (idx >= svc->CandidateCount()) break;
                RECT box = {8 + cell * cell_w, 6, 8 + (cell + 1) * cell_w, 40};
                if (idx == svc->SelectedIndex()) {
                    HBRUSH hl = CreateSolidBrush(RGB(200, 220, 245));
                    FillRect(dc, &box, hl);
                    DeleteObject(hl);
                }
                SetTextColor(dc, RGB(120, 120, 120));
                wchar_t prefix[8];
                swprintf(prefix, 8, L"%d.", cell + 1);
                TextOutW(dc, box.left + 4, box.top + 6, prefix, (int)wcslen(prefix));
                SetTextColor(dc, RGB(30, 30, 30));
                std::wstring word = svc->CandidateText(idx);
                TextOutW(dc, box.left + 26, box.top + 6, word.c_str(), (int)word.size());
            }
            /* 右侧页码导航区：◀ 3/10 ▶（箭头可点击，也可用 ←/→、PageUp/PageDown 翻页） */
            int pages = svc->PageCount();
            if (pages > 1) {
                int nav = CTsfTextService::kPageNavWidth;
                int nav_x = rc.right - nav;
                /* 画一条竖线分隔候选区与页码导航区 */
                HPEN sep = CreatePen(PS_SOLID, 1, RGB(210, 215, 225));
                HPEN oldsep = (HPEN)SelectObject(dc, sep);
                MoveToEx(dc, nav_x, 4, nullptr);
                LineTo(dc, nav_x, rc.bottom - 4);
                SelectObject(dc, oldsep);
                DeleteObject(sep);

                /* 左右箭头：到边界时灰显，提示还能不能翻 */
                SetTextColor(dc, page > 0 ? RGB(56, 112, 196) : RGB(198, 198, 198));
                TextOutW(dc, nav_x + 8, 12, L"\u25C0", 1);
                SetTextColor(dc, page + 1 < pages ? RGB(56, 112, 196) : RGB(198, 198, 198));
                TextOutW(dc, rc.right - 22, 12, L"\u25B6", 1);

                /* 页码居中画在左右箭头之间 */
                wchar_t pg[32];
                swprintf(pg, 32, L"%d/%d", page + 1, pages);
                SIZE psz = {};
                GetTextExtentPoint32W(dc, pg, (int)wcslen(pg), &psz);
                int mid_l = nav_x + 26;
                int mid_r = rc.right - 24;
                int px = mid_l + ((mid_r - mid_l) - (int)psz.cx) / 2;
                if (px < mid_l) px = mid_l;
                SetTextColor(dc, RGB(90, 100, 120));
                TextOutW(dc, px, 12, pg, (int)wcslen(pg));
            }
            SelectObject(dc, oldfont);
            DeleteObject(font);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (!svc) return 0;
        int x = (int)(short)LOWORD(lp);
        /* 右侧页码导航区：◀ 上一页 / ▶ 下一页（与绘制布局保持一致） */
        if (svc->PageCount() > 1) {
            RECT rcv;
            GetClientRect(hwnd, &rcv);
            int nav_x = rcv.right - CTsfTextService::kPageNavWidth;
            if (x >= nav_x) {
                if (x < nav_x + 30) svc->OnPageNavClicked(-1);
                else if (x >= rcv.right - 30) svc->OnPageNavClicked(1);
                return 0;
            }
        }
        int cell_w = svc->CellWidth();
        if (cell_w <= 0) return 0;
        int cell = (x - 8) / cell_w;   /* 横排：按 x 坐标命中格子 */
        if (cell < 0 || cell >= svc->PageSize()) return 0;
        int idx = svc->CellToIndex(cell);
        if (idx < svc->CandidateCount()) svc->OnCandidateClicked(idx);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */
/* COM 类工厂                                                          */
/* ------------------------------------------------------------------ */

class CClassFactory : public IClassFactory {
public:
    CClassFactory() : ref_(1) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualGuidSafe(riid, IID_IUnknown) || IsEqualGuidSafe(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        CTsfTextService* obj = new (std::nothrow) CTsfTextService();
        if (!obj) return E_OUTOFMEMORY;
        HRESULT hr = obj->QueryInterface(riid, ppv);
        obj->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) InterlockedIncrement(&g_lock_count);
        else InterlockedDecrement(&g_lock_count);
        return S_OK;
    }

private:
    volatile LONG ref_;
};

/* ------------------------------------------------------------------ */
/* DLL 导出                                                            */
/* ------------------------------------------------------------------ */

extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualGuidSafe(rclsid, CLSID_LocalPinyinIme)) return CLASS_E_CLASSNOTAVAILABLE;
    CClassFactory* factory = new (std::nothrow) CClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

extern "C" HRESULT WINAPI DllCanUnloadNow() {
    return g_lock_count == 0 ? S_OK : S_FALSE;
}

static HRESULT RegSetString(HKEY parent, const wchar_t* subkey, const wchar_t* value, const wchar_t* data) {
    HKEY hk = nullptr;
    LONG r = RegCreateKeyExW(parent, subkey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hk, nullptr);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    r = RegSetValueExW(hk, value, 0, REG_SZ, (const BYTE*)data,
                       (DWORD)((wcslen(data) + 1) * sizeof(wchar_t)));
    RegCloseKey(hk);
    return HRESULT_FROM_WIN32(r);
}

static HRESULT RegisterTsf() {
    CoInitialize(nullptr);

    wchar_t dll_path[MAX_PATH] = {0};
    GetModuleFileNameW(g_hinst, dll_path, MAX_PATH);

    /* COM 类注册。
     * 注意：MinGW 的 swprintf 里 %s 按窄字符串处理，传 wchar_t* 会被截断成
     * "CLSID\{"，导致 COM 类注册缺失——TSF 能列出输入法却无法激活/打字。
     * 这里直接用 std::wstring 拼接，彻底避开格式化说明符的坑。 */
    std::wstring clsid_key = std::wstring(L"CLSID\\") + kClsidString;
    std::wstring inproc_key = clsid_key + L"\\InprocServer32";
    RegSetString(HKEY_CLASSES_ROOT, clsid_key.c_str(), nullptr, DisplayName());
    RegSetString(HKEY_CLASSES_ROOT, inproc_key.c_str(), nullptr, dll_path);
    RegSetString(HKEY_CLASSES_ROOT, inproc_key.c_str(), L"ThreadingModel", L"Apartment");

    HRESULT hr = S_OK;
    ITfInputProcessorProfiles* profiles = nullptr;
    hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                          IID_ITfInputProcessorProfiles, (void**)&profiles);
    if (FAILED(hr) || !profiles) { CoUninitialize(); return hr; }

    hr = profiles->Register(CLSID_LocalPinyinIme);
    if (SUCCEEDED(hr)) {
        const wchar_t* name = DisplayName();
        hr = profiles->AddLanguageProfile(CLSID_LocalPinyinIme, 0x0804,
                                          GUID_LocalPinyinProfile,
                                          name, (ULONG)wcslen(name),
                                          nullptr, 0, 0);
    }
    if (SUCCEEDED(hr)) {
        hr = profiles->EnableLanguageProfile(CLSID_LocalPinyinIme, 0x0804,
                                             GUID_LocalPinyinProfile, TRUE);
    }
    profiles->Release();

    ITfCategoryMgr* catmgr = nullptr;
    if (SUCCEEDED(hr)) {
        hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                              IID_ITfCategoryMgr, (void**)&catmgr);
    }
    if (SUCCEEDED(hr) && catmgr) {
        catmgr->RegisterCategory(CLSID_LocalPinyinIme, GUID_TFCAT_TIP_KEYBOARD, CLSID_LocalPinyinIme);
        catmgr->RegisterCategory(CLSID_LocalPinyinIme, GUID_TFCAT_CATEGORY_OF_TIP_LOCAL, CLSID_LocalPinyinIme);
        catmgr->RegisterCategory(CLSID_LocalPinyinIme, GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT_LOCAL, CLSID_LocalPinyinIme);
        catmgr->RegisterCategory(CLSID_LocalPinyinIme, GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT_LOCAL, CLSID_LocalPinyinIme);
        catmgr->RegisterCategory(CLSID_LocalPinyinIme, GUID_TFCAT_TIPCAP_UIELEMENTENABLED_LOCAL, CLSID_LocalPinyinIme);
        catmgr->Release();
    }

    CoUninitialize();

    /* 注册完再自查一遍：有些机器上 AddLanguageProfile 只写了 HKLM，
       每用户的 Enable 需要单独落盘，否则装完任务栏仍不显示。 */
    EnsureUserProfileEnabled();
    return hr;
}

static HRESULT UnregisterTsf() {
    /* 卸载要"干净"：注册时写过的每一处都要在这里清掉。
     * 注册时写了 4 类东西：
     *   1) HKCR\CLSID\{...}      COM 组件
     *   2) InputProcessorProfiles 的 Register + AddLanguageProfile
     *   3) CategoryMgr 的 5 个 RegisterCategory
     *   4) 每个用户 profile 的启用状态（在 HKCU 下）
     * 顺序：先断 TSF 关联，再删 COM 注册，最后删 HKCU 残留。 */
    CoInitialize(nullptr);

    /* 1) 语言 profile + 输入法注册 */
    ITfInputProcessorProfiles* profiles = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITfInputProcessorProfiles, (void**)&profiles);
    if (SUCCEEDED(hr) && profiles) {
        profiles->EnableLanguageProfile(CLSID_LocalPinyinIme, 0x0804,
                                        GUID_LocalPinyinProfile, FALSE);
        profiles->RemoveLanguageProfile(CLSID_LocalPinyinIme, 0x0804, GUID_LocalPinyinProfile);
        profiles->Unregister(CLSID_LocalPinyinIme);
        profiles->Release();
    }

    /* 2) 类别注册——注册时 RegisterCategory 了 5 个，这里逐个 Unregister */
    ITfCategoryMgr* catmgr = nullptr;
    hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                          IID_ITfCategoryMgr, (void**)&catmgr);
    if (SUCCEEDED(hr) && catmgr) {
        const GUID* cats[] = {
            &GUID_TFCAT_TIP_KEYBOARD,
            &GUID_TFCAT_CATEGORY_OF_TIP_LOCAL,
            &GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT_LOCAL,
            &GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT_LOCAL,
            &GUID_TFCAT_TIPCAP_UIELEMENTENABLED_LOCAL,
        };
        for (const GUID* cat : cats) {
            catmgr->UnregisterCategory(CLSID_LocalPinyinIme, *cat, CLSID_LocalPinyinIme);
        }
        catmgr->Release();
    }

    CoUninitialize();

    /* 3) COM 注册表项（同样用 wstring 拼接，避免 %s 截断） */
    std::wstring clsid_key = std::wstring(L"CLSID\\") + kClsidString;
    RegDeleteTreeW(HKEY_CLASSES_ROOT, clsid_key.c_str());

    /* 4) HKCU 下的 TSF 残留（启用状态、提示缓存等）。
     * TSF 会在 HKCU\Software\Microsoft\CTF 下按 CLSID 缓存 profile 状态，
     * 逐个删除已知位置；不存在的键忽略即可。 */
    const wchar_t* hkcu_prefixes[] = {
        L"Software\\Microsoft\\CTF\\TIP\\",
        L"Software\\Microsoft\\CTF\\Associations\\",
        L"Software\\Microsoft\\CTF\\InputProcessorProfiles\\",
        L"Software\\Classes\\CLSID\\",
    };
    for (const wchar_t* prefix : hkcu_prefixes) {
        std::wstring path = std::wstring(prefix) + kClsidString;
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    }

    return S_OK;
}

extern "C" HRESULT WINAPI DllRegisterServer() { return RegisterTsf(); }
extern "C" HRESULT WINAPI DllUnregisterServer() { return UnregisterTsf(); }

extern "C" BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}

/* 供 CEditSession 调用（定义在类之后） */
HRESULT CEditSession::DoEditSession(TfEditCookie ec) {
    if (!svc_) return E_FAIL;
    return svc_->DoEditSessionInternal(ec, op_, text_, caret_);
}
