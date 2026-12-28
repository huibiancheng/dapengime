#ifndef DAPENGIME_IME_PRO_H
#define DAPENGIME_IME_PRO_H

#include <chrono>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ime {

/* 已启用专业词库的运行时权重加成：用户主动勾选了某个领域词库，
   该词库的词就该明显压过普通词典的前缀命中（100~700 量级），但
   仍低于词典精确命中（≥10000）和用户词（>100000）——层级不乱。
   与构建期的 1.2× 领域加成叠加，实际约 1.8× 抬升。
   在查询注入处（ime_query.cpp）相乘，ProDicts 本身保持纯数据。 */
constexpr float kQueryWeightBoost = 1.5f;

/* 专业领域词库（按需下载）：THUOCL 等开源词表经 tools/build_pro_dicts.py
   转成的 TSV，每行 "拼音\t词\t权重"。
   - 拼音 = 无声调、无空格的全拼串联（"zi fu chuan" → "zifuchuan"），
     与用户词库的键同一套规范化；
   - 权重 = 1.2 × 100 × log10(词频+1)，已含领域加成（dicts.json 的
     pro weight），查询端不再二次缩放；
   - 文件按 pro_<id>.txt 命名，放在各数据目录的 pro/ 子目录里
     （系统词典目录、用户数据目录），设置页下载的就是这份。

   可选文件：一个都没有时 ready() 恒 false，查询自动跳过。
   ensure_fresh 每次查询核对文件签名（size+mtime），新下载的即时生效，
   不用重启输入法。

   启用清单：各数据目录的 pro/enabled.txt 一行一个词库 id（即
   pro_<id>.txt 的 <id>），按目录反序扫描、找到的第一份为准。
   哪份都不存在 = 全部已下载词库都启用（默认）；存在 = 只加载列出
   的。设置页的勾选框写的就是这份文件（落在配置目录），取消勾选
   下次查询即停用，不用重启。
   注意：load_all / ensure_fresh / Exact 必须在引擎 api_mutex 内调用。 */
class ProDicts {
public:
    /* 记录要扫描的基础数据目录（内部各自追加 "/pro" 子目录）。
       启用清单 pro/enabled.txt 也按目录反序扫描（配置/用户目录在前，
       系统词典目录在后），找到的第一份为准——设置页下载和写清单都
       在配置目录，这样两边天然对齐。 */
    void set_dirs(const std::vector<std::string>& dirs) { dirs_ = dirs; }
    const std::vector<std::string>& dirs() const { return dirs_; }

    /* 全量扫描 + 解析 pro_*.txt（按启用清单过滤）；无文件时静默清空
       （功能自动关）。返回载入的词条总数。重复的 拼音+词 保留较大权重。 */
    int load_all();

    /* 核对各目录 pro_*.txt 与启用清单的签名，变化则整体重载。每次查询
       调一次；pro/ 目录不存在时只有两三次失败的 stat，开销可忽略。 */
    void ensure_fresh();

    /* 热路径节流版：整句 DP 每条边都会经 ime_query 调一次，挂上专业词库后
       每次都是 opendir+readdir+逐文件 stat 的风暴，移动端 syscall 贵，累积成
       毫秒级延迟。这里把两件事拆开：
         - 启用清单 enabled.txt：用户常在设置页勾选/取消，检查便宜（每目录
           一次 stat），每次都查，变化立即重载——即时性不打折；
         - pro 文件目录扫描：贵，且只在下载新词库时才变，放进窗口节流
           （默认 150ms，DAPENG_PRO_FRESH_MS 可调，0=关），下载最多晚一拍生效。
       测试直接调 ensure_fresh()，不走节流。 */
    void ensure_fresh_throttled();

    bool ready() const { return !by_pinyin_.empty(); }
    int entry_count() const { return entry_count_; }

    /* 精确拼音命中：out 按权重降序填入该键下的词表。 */
    int Exact(const std::string& pinyin,
              std::vector<std::pair<std::string, float>>* out) const;

    /* 词库 id 是否处于启用状态（清单文件不存在时恒 true）。 */
    bool IsEnabled(const std::string& id) const;

private:
    struct Entry {
        std::string word;
        float weight = 0.0f;
    };

    std::vector<std::string> dirs_;
    std::unordered_map<std::string, std::vector<Entry>> by_pinyin_;
    int entry_count_ = 0;

    /* 已载入文件的签名（路径 → (size, mtime)），ensure_fresh 比对用 */
    std::vector<std::pair<std::string, std::pair<long long, long long>>> sigs_;

    /* 仅启用清单（pro/enabled.txt）的签名：ensure_fresh_throttled 每次
       廉价比对它，判断勾选是否变化；与 sigs_ 里的清单部分一致。 */
    std::vector<std::pair<std::string, std::pair<long long, long long>>> enabled_sigs_;

    /* ensure_fresh_throttled 的节流状态：上次 pro 扫描的时刻 */
    std::chrono::steady_clock::time_point last_fresh_check_{};
    bool fresh_checked_ = false;

    /* 启用清单（pro/enabled.txt）：false = 文件不存在，全部启用 */
    bool enabled_file_exists_ = false;
    std::unordered_map<std::string, bool> enabled_;

    /* 解析启用清单：按 dirs_ 反序找第一份 pro/enabled.txt。
       一份都没有 = 文件不存在，全部启用。 */
    bool LoadEnabledList();

    /* 收集各目录 pro/enabled.txt 的签名（排序后）；一个都不存在时记固定
       哨兵。load_all 与 ensure_fresh_throttled 共用，保证比对口径一致。 */
    std::vector<std::pair<std::string, std::pair<long long, long long>>>
    CollectEnabledSigs() const;
};

}  // namespace ime

#endif  // DAPENGIME_IME_PRO_H