#ifndef IME_T9_H
#define IME_T9_H

/*
 * 手机九宫格（T9）拼音展开
 *
 * 九宫格只给 8 个字母键，一个键压 3~4 个字母，所以用户按下 "7464" 时
 * 并不知道要打的是 ping / qing / ring / sing 中的哪一个——输入法必须把
 * 所有合法可能都摆到候选里，再靠词频和上下文排序。
 *
 * 这里刻意不建索引文件：398 个音节表本来就编在核心里，把音节转成数字串
 * 是纯计算。实测一次展开（6 位以内）在 1ms 量级，比新增一个几 MB 的
 * t9.bin 划算得多——输入法已经 42MB，九宫格不该再让它胖一圈。
 */

#include <string>
#include <vector>

namespace ime {

/*
 * T9 标准键位：
 *   2 abc   3 def   4 ghi   5 jkl
 *   6 mno   7 pqrs  8 tuv   9 wxyz
 * 拼音的 ü 写作 v（lv / nv），跟 v 一起落在 8 键；这是手机键盘的通行做法，
 * 用户按 8 想打"绿"（lv）不会落空。
 * 返回 0 表示该字符不在字母表内。
 */
char T9LetterToDigit(char c);

/* 是否整串都是 2..9 的数字键（长度 1..24）。0 和 1 留给空格与标点。 */
bool T9IsDigitString(const char* s);

/* 音节 → 数字串（"zhong" → "94664"）。返回写出的位数，0 表示含非字母。 */
int T9DigitsOfSyllable(const char* syl, char* out, int cap);

/*
 * 数字串 → 所有"能完整切成合法音节"的拼音串。
 *
 * 一次数字串往往既是单音节也能切多音节："7426" 可以是 pian，也可以是
 * pi + an。两类都要给调用方（前者出"片/篇"，后者出"平安/偏爱"），
 * 由词频决定谁靠前，不能在这里替用户拍板。
 *
 * 输出顺序：音节数少的在前（单音节优先），同音节数保持枚举顺序，
 * 让调用方合并时天然偏好"整词"读法。
 *
 * max_out 限制返回条数，超出丢弃；数字串不合法时返回 0。
 */
int T9Expand(const char* digits, std::vector<std::string>* out, int max_out);

/* 诊断用：返回该数字串能对应的音节个数，并可选写出前 max_out 个音节。 */
int T9SyllablesOfDigits(const char* digits, const char** out, int max_out);

}  // namespace ime

#endif /* IME_T9_H */
