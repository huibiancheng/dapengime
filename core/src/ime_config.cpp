#include "ime_config.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#endif

namespace {

#if defined(_WIN32)
const char kSep = '\\';
#else
const char kSep = '/';
#endif

void CopyStr(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = std::strlen(src);
    if (n >= cap) n = cap - 1;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

bool IsSep(char c) {
#if defined(_WIN32)
    return c == '\\' || c == '/';
#else
    return c == '/';
#endif
}

bool MakeOneDir(const std::string& p) {
#if defined(_WIN32)
    if (CreateDirectoryA(p.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
#else
    if (::mkdir(p.c_str(), 0755) == 0) return true;
    return errno == EEXIST;
#endif
}

/* 逐级创建目录，已存在的层级跳过；失败不报错（上层只关心路径字符串） */
void MakeDirRecursive(const std::string& path) {
    std::string cur;
    cur.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        cur.push_back(c);
        const bool last = (i + 1 == path.size());
        if (!IsSep(c) && !last) continue;

        std::string probe = cur;
        while (!probe.empty() && IsSep(probe.back())) probe.pop_back();
        if (probe.empty()) continue;
        if (probe.size() == 2 && probe[1] == ':') continue;   /* 只到盘符，别建 */
        MakeOneDir(probe);
    }
}

/* ---------------------------------------------------------------- */
/* 极简 JSON 游标：只够读这份小配置，不追求完整实现                    */
/* ---------------------------------------------------------------- */

struct Cursor {
    const char* p;
    const char* e;

    void Ws() {
        while (p < e) {
            const char c = *p;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ++p; continue; }
            if (c == '/' && p + 1 < e && p[1] == '/') {          /* 容忍 // 注释 */
                while (p < e && *p != '\n') ++p;
                continue;
            }
            break;
        }
    }
    bool Peek(char c) { Ws(); return p < e && *p == c; }
    bool Eat(char c) { Ws(); if (p < e && *p == c) { ++p; return true; } return false; }

    static int HexVal(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    static void AppendUtf8(unsigned cp, std::string* out) {
        if (cp < 0x80) {
            out->push_back((char)cp);
        } else if (cp < 0x800) {
            out->push_back((char)(0xC0 | (cp >> 6)));
            out->push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out->push_back((char)(0xE0 | (cp >> 12)));
            out->push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back((char)(0x80 | (cp & 0x3F)));
        }
    }
    bool Str(std::string* out) {
        Ws();
        if (p >= e || *p != '"') return false;
        ++p;
        out->clear();
        while (p < e) {
            const char c = *p++;
            if (c == '"') return true;
            if (c != '\\') { out->push_back(c); continue; }
            if (p >= e) return false;
            const char esc = *p++;
            switch (esc) {
            case 'n': out->push_back('\n'); break;
            case 't': out->push_back('\t'); break;
            case 'r': out->push_back('\r'); break;
            case 'b': out->push_back('\b'); break;
            case 'f': out->push_back('\f'); break;
            case 'u': {
                if (p + 4 > e) return false;
                unsigned cp = 0;
                for (int i = 0; i < 4; ++i) {
                    const int h = HexVal(p[i]);
                    if (h < 0) return false;
                    cp = cp * 16 + (unsigned)h;
                }
                p += 4;
                AppendUtf8(cp, out);
                break;
            }
            default: out->push_back(esc); break;
            }
        }
        return false;
    }
    bool Num(double* out) {
        Ws();
        const char* s = p;
        while (p < e) {
            const char c = *p;
            if (std::isdigit((unsigned char)c) || c == '-' || c == '+' ||
                c == '.' || c == 'e' || c == 'E') {
                ++p;
            } else {
                break;
            }
        }
        if (p == s) return false;
        const std::string tmp(s, (size_t)(p - s));
        char* endp = nullptr;
        const double v = std::strtod(tmp.c_str(), &endp);
        if (endp == tmp.c_str()) return false;
        *out = v;
        return true;
    }
    bool Skip(int depth) {
        if (depth > 8) return false;
        Ws();
        if (p >= e) return false;
        const char c = *p;
        if (c == '"') { std::string tmp; return Str(&tmp); }
        if (c == '{' || c == '[') {
            const bool obj = (c == '{');
            const char close = obj ? '}' : ']';
            ++p;
            if (Eat(close)) return true;
            for (;;) {
                if (obj) {
                    std::string k;
                    if (!Str(&k)) return false;
                    if (!Eat(':')) return false;
                }
                if (!Skip(depth + 1)) return false;
                if (Eat(',')) continue;
                return Eat(close);
            }
        }
        if (c == '-' || std::isdigit((unsigned char)c)) { double d; return Num(&d); }
        static const char* kLits[] = { "true", "false", "null" };
        for (const char* lit : kLits) {
            const size_t n = std::strlen(lit);
            if ((size_t)(e - p) >= n && std::strncmp(p, lit, n) == 0) { p += n; return true; }
        }
        return false;
    }
};

/* 键名白名单化：只留字母数字，多个键用逗号连接；全空则保留原默认值 */
void SanitizeKeyList(const std::string& in, char* out, size_t cap) {
    std::string acc;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        if (!acc.empty()) acc.push_back(',');
        acc += cur;
        cur.clear();
    };
    for (char c : in) {
        if (c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r') { flush(); continue; }
        if (std::isalnum((unsigned char)c)) cur.push_back(c);
    }
    flush();
    if (acc.empty()) return;            /* 空列表：保持默认，不让翻页键"悄悄失效" */
    CopyStr(out, cap, acc.c_str());
}

}  // namespace

void ime_config_default(ImeConfig* c) {
    if (!c) return;
    c->candidates_per_page = IME_PAGE_SIZE_DEFAULT;
    CopyStr(c->page_prev_keys, sizeof(c->page_prev_keys), "Minus");
    CopyStr(c->page_next_keys, sizeof(c->page_next_keys), "Equal");
    c->fullwidth_punct = 1;
}

int ime_config_load(const char* path, ImeConfig* c) {
    if (!c) return 0;
    ime_config_default(c);
    if (!path || !*path) return 0;

    FILE* f = std::fopen(path, "rb");
    if (!f) return 0;
    std::string data;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, n);
    std::fclose(f);
    if (data.size() < 2) return 0;

    size_t off = 0;
    if (data.size() >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) {
        off = 3;                                        /* 去 UTF-8 BOM */
    }
    Cursor cur{ data.data() + off, data.data() + data.size() };
    if (!cur.Eat('{')) return 0;
    if (cur.Eat('}')) return 1;

    for (;;) {
        std::string key;
        if (!cur.Str(&key)) break;
        if (!cur.Eat(':')) break;

        if (key == "candidates_per_page") {
            double v = 0;
            if (cur.Num(&v)) {
                int iv = (int)(v >= 0 ? v + 0.5 : v - 0.5);
                if (iv < IME_PAGE_SIZE_MIN) iv = IME_PAGE_SIZE_MIN;
                if (iv > IME_PAGE_SIZE_MAX) iv = IME_PAGE_SIZE_MAX;
                c->candidates_per_page = iv;
            } else {
                cur.Skip(0);
            }
        } else if (key == "page_prev_keys" || key == "page_next_keys") {
            std::string raw;
            if (cur.Peek('[')) {
                cur.Eat('[');
                if (!cur.Eat(']')) {
                    for (;;) {
                        std::string one;
                        if (!cur.Str(&one)) break;
                        if (!raw.empty()) raw.push_back(',');
                        raw += one;
                        if (cur.Eat(',')) continue;
                        cur.Eat(']');
                        break;
                    }
                }
            } else if (!cur.Str(&raw)) {
                cur.Skip(0);
                raw.clear();
            }
            char* slot = (key == "page_prev_keys") ? c->page_prev_keys : c->page_next_keys;
            SanitizeKeyList(raw, slot, IME_CONFIG_MAX_KEYS);
        } else if (key == "fullwidth_punct") {
            if (cur.Peek('t')) {
                cur.Skip(0);
                c->fullwidth_punct = 1;
            } else if (cur.Peek('f')) {
                cur.Skip(0);
                c->fullwidth_punct = 0;
            } else {
                double v = 0;
                if (cur.Num(&v)) c->fullwidth_punct = (v != 0) ? 1 : 0;
                else cur.Skip(0);
            }
        } else {
            if (!cur.Skip(0)) break;
        }

        if (cur.Eat(',')) continue;
        cur.Eat('}');
        break;
    }
    return 1;
}

int ime_config_has_key(const char* list, const char* name) {
    if (!list || !name || !*name) return 0;
    const size_t want = std::strlen(name);
    const char* p = list;
    while (*p) {
        while (*p == ',' || *p == ' ') ++p;
        if (!*p) break;
        const char* s = p;
        while (*p && *p != ',') ++p;
        size_t len = (size_t)(p - s);
        while (len > 0 && s[len - 1] == ' ') --len;
        if (len == want) {
            size_t i = 0;
            for (; i < len; ++i) {
                char a = s[i];
                char b = name[i];
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
                if (a != b) break;
            }
            if (i == len) return 1;
        }
    }
    return 0;
}

int ime_config_data_dir(char* buf, int cap) {
    if (!buf || cap <= 0) return 0;
    buf[0] = '\0';

    std::string dir;
#if defined(_WIN32)
    const char* base = std::getenv("LOCALAPPDATA");
    if (base && *base) {
        dir = base;
        dir += kSep;
        dir += "DapengIme";
    }
#else
    const char* xdg = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    if (xdg && *xdg) {
        dir = xdg;
        dir += kSep;
        dir += "dapengime";
    } else if (home && *home) {
        dir = home;
        dir += kSep;
        dir += ".local";
        dir += kSep;
        dir += "share";
        dir += kSep;
        dir += "dapengime";
    }
#endif
    if (dir.empty()) return 0;

    MakeDirRecursive(dir);
    CopyStr(buf, (size_t)cap, dir.c_str());
    return (int)std::strlen(buf);
}

int ime_config_path(char* buf, int cap) {
    char dir[512];
    if (ime_config_data_dir(dir, (int)sizeof dir) <= 0) return 0;
    std::string p = dir;
    p += kSep;
    p += "config.json";
    if ((int)p.size() >= cap) return 0;
    CopyStr(buf, (size_t)cap, p.c_str());
    return (int)p.size();
}

int ime_config_user_dict_path(char* buf, int cap) {
    char dir[512];
    if (ime_config_data_dir(dir, (int)sizeof dir) <= 0) return 0;
    std::string p = dir;
    p += kSep;
    p += "user.txt";
    if ((int)p.size() >= cap) return 0;
    CopyStr(buf, (size_t)cap, p.c_str());
    return (int)p.size();
}
