/* 配置模块自检：默认值、正常解析、缺字段、坏文件、越界夹取、键名匹配。
 * 构建：g++ -O2 -std=c++17 -I core/include tools/test_config.cpp core/src/ime_config.cpp
 */
#include "ime_config.h"

#include <cstdio>
#include <cstring>
#include <string>

static int g_fail = 0;

static void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

static std::string TempPath(const char* name) {
#if defined(_WIN32)
    const char* base = std::getenv("TEMP");
#else
    const char* base = std::getenv("TMPDIR");
#endif
    if (!base || !*base) base = ".";
    std::string p = base;
    p +=
#if defined(_WIN32)
        "\\";
#else
        "/";
#endif
    p += name;
    return p;
}

static bool WriteFile(const std::string& path, const char* text) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fputs(text, f);
    std::fclose(f);
    return true;
}

int main() {
    std::printf("=== 配置模块自检 ===\n");

    /* 1. 默认值：9 个候选、- / = 翻页 */
    {
        ImeConfig c;
        ime_config_default(&c);
        Check(c.candidates_per_page == 9, "默认每页 9 个候选");
        Check(std::strcmp(c.page_prev_keys, "Minus") == 0, "默认上一页键 = Minus");
        Check(std::strcmp(c.page_next_keys, "Equal") == 0, "默认下一页键 = Equal");
    }

    /* 2. 正常文件 */
    const std::string p1 = TempPath("dapeng_cfg_ok.json");
    WriteFile(p1,
              "{\n"
              "  \"version\": 1,\n"
              "  \"candidates_per_page\": 7,\n"
              "  \"page_prev_keys\": [\"LeftBracket\", \"PageUp\"],\n"
              "  \"page_next_keys\": [\"RightBracket\"]\n"
              "}\n");
    {
        ImeConfig c;
        const int r = ime_config_load(p1.c_str(), &c);
        Check(r == 1, "读到文件返回 1");
        Check(c.candidates_per_page == 7, "candidates_per_page = 7");
        Check(ime_config_has_key(c.page_prev_keys, "LeftBracket"), "上一页含 LeftBracket");
        Check(ime_config_has_key(c.page_prev_keys, "PageUp"), "上一页含 PageUp");
        Check(!ime_config_has_key(c.page_prev_keys, "RightBracket"), "上一页不含 RightBracket");
        Check(ime_config_has_key(c.page_next_keys, "RightBracket"), "下一页含 RightBracket");
        Check(std::strcmp(c.page_prev_keys, "LeftBracket,PageUp") == 0, "多个键规范化为逗号串");
    }

    /* 3. 缺字段：只写一个，其余回落默认 */
    const std::string p2 = TempPath("dapeng_cfg_partial.json");
    WriteFile(p2, "{\"candidates_per_page\": 4}");
    {
        ImeConfig c;
        ime_config_load(p2.c_str(), &c);
        Check(c.candidates_per_page == 4, "只给候选数时生效");
        Check(std::strcmp(c.page_prev_keys, "Minus") == 0, "缺翻页键时回落默认");
    }

    /* 4. 越界夹取 */
    const std::string p3 = TempPath("dapeng_cfg_clamp.json");
    WriteFile(p3, "{\"candidates_per_page\": 42, \"page_prev_keys\": \"Comma\"}");
    {
        ImeConfig c;
        ime_config_load(p3.c_str(), &c);
        Check(c.candidates_per_page == 9, "候选数 42 夹到 9");
        Check(ime_config_has_key(c.page_prev_keys, "Comma"), "字符串形式也接受");
    }
    const std::string p4 = TempPath("dapeng_cfg_clamp2.json");
    WriteFile(p4, "{\"candidates_per_page\": 0}");
    {
        ImeConfig c;
        ime_config_load(p4.c_str(), &c);
        Check(c.candidates_per_page == 3, "候选数 0 夹到 3");
    }

    /* 5. 坏文件 / 不存在 / 未知字段 */
    const std::string p5 = TempPath("dapeng_cfg_bad.json");
    WriteFile(p5, "{\"candidates_per_page\": ");
    {
        ImeConfig c;
        ime_config_load(p5.c_str(), &c);
        Check(c.candidates_per_page == 9, "截断文件回落默认");
    }
    {
        ImeConfig c;
        const int r = ime_config_load("Z:/definitely/not/here.json", &c);
        Check(r == 0 && c.candidates_per_page == 9, "文件不存在返回 0 且用默认");
    }
    const std::string p6 = TempPath("dapeng_cfg_unknown.json");
    WriteFile(p6,
              "{\"candidates_per_page\": 6, \"theme\": {\"name\": \"dark\", \"size\": [1, 2, 3]},"
              " \"page_next_keys\": [\"Period\"]}");
    {
        ImeConfig c;
        ime_config_load(p6.c_str(), &c);
        Check(c.candidates_per_page == 6, "跳过嵌套未知字段后继续解析");
        Check(ime_config_has_key(c.page_next_keys, "Period"), "未知字段之后的键仍然生效");
    }

    /* 6. BOM 容错 */
    const std::string p7 = TempPath("dapeng_cfg_bom.json");
    WriteFile(p7, "\xEF\xBB\xBF{\"candidates_per_page\": 5}");
    {
        ImeConfig c;
        ime_config_load(p7.c_str(), &c);
        Check(c.candidates_per_page == 5, "带 UTF-8 BOM 也能读");
    }

    /* 7. 路径推导 */
    {
        char dir[512] = {0};
        char cfg[512] = {0};
        char usr[512] = {0};
        const int n1 = ime_config_data_dir(dir, (int)sizeof dir);
        const int n2 = ime_config_path(cfg, (int)sizeof cfg);
        const int n3 = ime_config_user_dict_path(usr, (int)sizeof usr);
        Check(n1 > 0 && n2 > 0 && n3 > 0, "数据目录/配置/用户词库路径都能拿到");
        std::printf("      data_dir  = %s\n", dir);
        std::printf("      config    = %s\n", cfg);
        std::printf("      user_dict = %s\n", usr);
        Check(std::strstr(cfg, "config.json") != nullptr, "配置路径以 config.json 结尾");
        Check(std::strstr(usr, "user.txt") != nullptr, "用户词库路径以 user.txt 结尾");
    }

    std::printf("\n%s (%d 个失败)\n", g_fail ? "有失败项" : "全部通过", g_fail);
    std::remove(p1.c_str());
    std::remove(p2.c_str());
    std::remove(p3.c_str());
    std::remove(p4.c_str());
    std::remove(p5.c_str());
    std::remove(p6.c_str());
    std::remove(p7.c_str());
    return g_fail ? 1 : 0;
}
