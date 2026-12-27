#ifndef DAPENGIME_IME_PRO_H
#define DAPENGIME_IME_PRO_H

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ime {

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
   注意：load_all / ensure_fresh / Exact 必须在引擎 api_mutex 内调用。 */
class ProDicts {
public:
    /* 记录要扫描的基础数据目录（内部各自追加 "/pro" 子目录）。 */
    void set_dirs(const std::vector<std::string>& dirs) { dirs_ = dirs; }
    const std::vector<std::string>& dirs() const { return dirs_; }

    /* 全量扫描 + 解析所有 pro_*.txt；无文件时静默清空（功能自动关）。
       返回载入的词条总数。重复的 拼音+词 保留较大权重。 */
    int load_all();

    /* 核对各目录 pro_*.txt 的签名，变化则整体重载。每次查询调一次；
       pro/ 目录不存在时只有两三次失败的 stat，开销可忽略。 */
    void ensure_fresh();

    bool ready() const { return !by_pinyin_.empty(); }
    int entry_count() const { return entry_count_; }

    /* 精确拼音命中：out 按权重降序填入该键下的词表。 */
    int Exact(const std::string& pinyin,
              std::vector<std::pair<std::string, float>>* out) const;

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
};

}  // namespace ime

#endif  // DAPENGIME_IME_PRO_H