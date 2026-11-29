#ifndef IME_CONFIG_H
#define IME_CONFIG_H

/*
 * IME Config - 用户配置（纯 C，跨平台）
 *
 * 配置文件是一份很小的 JSON，由 Flutter 设置页（apps/settings）写入，
 * 由各平台接入层在激活时读取。放在与用户词库相同的目录里：
 *
 *   Windows : %LOCALAPPDATA%\DapengIme\config.json
 *   Linux   : $XDG_DATA_HOME/dapengime/config.json  (回退 ~/.local/share/dapengime)
 *   macOS   : 同 Linux 规则（也可由调用方显式指定路径）
 *   移动端  : 由调用方把自己沙盒目录传进 ime_config_load()
 *
 * 格式（缺字段一律回落默认值，文件不存在也算正常）：
 *
 *   {
 *     "version": 1,
 *     "candidates_per_page": 9,
 *     "page_prev_keys": ["Minus"],
 *     "page_next_keys": ["Equal"],
 *     "fullwidth_punct": true
 *   }
 *
 * 键名用"中性名"而不是 VK 码，平台层自己映射，这样同一份配置能跨系统：
 *   Minus Equal LeftBracket RightBracket Comma Period Slash Semicolon Quote Backslash
 *   PageUp PageDown LeftArrow RightArrow
 */

#ifdef __cplusplus
extern "C" {
#endif

#define IME_CONFIG_MAX_KEYS 128

/* 每页候选数：下界 3，上界 9（数字键 1-9 只有九个） */
#define IME_PAGE_SIZE_MIN 3
#define IME_PAGE_SIZE_MAX 9
#define IME_PAGE_SIZE_DEFAULT 9

typedef struct ImeConfig {
    int  candidates_per_page;                  /* 每页候选数 */
    char page_prev_keys[IME_CONFIG_MAX_KEYS];  /* 逗号分隔的键名，如 "Minus" */
    char page_next_keys[IME_CONFIG_MAX_KEYS];  /* 逗号分隔的键名，如 "Equal" */
    int  fullwidth_punct;                      /* 1 = 中文模式下标点自动转全角（默认） */
} ImeConfig;

/* 填默认值：9 个候选、- / = 翻页 */
void ime_config_default(ImeConfig* c);

/*
 * 读取配置文件。
 *   path : NULL 或空串表示只取默认值
 * 返回 1 = 成功读到文件（个别字段仍可能回落默认），0 = 用默认值。
 * 文件损坏、字段类型不对都不会崩，只是回到默认。
 */
int ime_config_load(const char* path, ImeConfig* c);

/* 逗号分隔列表里是否含某个键名（大小写不敏感） */
int ime_config_has_key(const char* list, const char* name);

/*
 * 取数据目录（配置、用户词库共用），顺带创建目录。
 *   Windows: %LOCALAPPDATA%\DapengIme
 *   其他   : $XDG_DATA_HOME/dapengime 或 ~/.local/share/dapengime
 * 返回写入长度，失败返回 0。
 */
int ime_config_data_dir(char* buf, int cap);

/* <data_dir>/config.json，返回长度，失败返回 0 */
int ime_config_path(char* buf, int cap);

/* <data_dir>/user.txt，返回长度，失败返回 0 */
int ime_config_user_dict_path(char* buf, int cap);

#ifdef __cplusplus
}
#endif

#endif /* IME_CONFIG_H */
