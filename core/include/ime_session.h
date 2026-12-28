#ifndef IME_SESSION_H
#define IME_SESSION_H

/*
 * ImeSession - 跨平台输入会话（纯 C ABI）
 *
 * 所有"输入法逻辑"都在这里：拼音缓冲/光标、已选前缀、逐字成词链、
 * 撤销历史、候选查询与排序、选词时的学词决策、退格决策。
 *
 * 平台外壳只剩系统接口：把按键喂进来、把 core 给出的文本写到输入框、
 * 把候选画出来。禁止外壳再自己判断"是不是整句简拼""要不要学词"。
 */

#include "ime_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ImeSession ImeSession;

/* 输入模式 */
#define IME_SESSION_NORMAL 0   /* 统一入口：声母整句→整句→整词→混拼 */
#define IME_SESSION_CHAR   1   /* Tab：强制首音节单字 */
#define IME_SESSION_FUZZY  2   /* `：编辑距离模糊搜索 */
#define IME_SESSION_EMOJI  3   /* :：表情检索（不学词） */

/* 选词结果类型 */
#define IME_SEL_COMPOSITION 0  /* 还有剩余拼音，preedit 继续 */
#define IME_SEL_COMMITTED   1  /* composition 结束，text 直接上屏 */

/* 退格动作：外壳照着执行，不再自己判断 */
#define IME_BACK_NONE            0
#define IME_BACK_UNDO_WORD       1  /* 删掉已上屏中文，恢复拼音；见 text/text_chars */
#define IME_BACK_DELETE_PINYIN   2  /* 删拼音缓冲里光标前一个字母 */
#define IME_BACK_DELETE_TEXT     3  /* 删输入框里 composing 前一个字符（光标在缓冲首） */
#define IME_BACK_END_COMPOSITION 4  /* composition 已结束：普通删一个字 */

typedef struct ImeSessionResult {
    int  kind;                  /* IME_SEL_* */
    char text[256];             /* UTF-8：上屏文本 或 新的 preedit 文本 */
    char pinyin[256];           /* composition 里剩余的原样拼音（撤销用） */
    int  cursor;               /* preedit 里的光标位置（字节，按 text 计） */
    int  consumed;             /* 本次选词消耗的字母数 */
    int  sentence_learn;       /* 1 = 走了整句学词（调试/测试用） */
} ImeSessionResult;

typedef struct ImeBackspaceResult {
    int  kind;                  /* IME_BACK_* */
    char text[256];             /* UNDO 时恢复的完整拼音 */
    int  text_chars;           /* UNDO 时要从输入框删掉的已上屏中文字符数 */
    int  cursor;               /* 恢复后的拼音光标（字节） */
    int  composition_active;   /* 0 = 这次回退后 composition 结束 */
} ImeBackspaceResult;

/* 生命周期 */
IME_API ImeSession* ime_session_create(ImeEngine* eng);
IME_API void        ime_session_close(ImeSession* s);
IME_API void        ime_session_reset(ImeSession* s);

/* 输入模式 */
IME_API void ime_session_set_mode(ImeSession* s, int mode);
IME_API int  ime_session_mode(const ImeSession* s);

/* 拼音缓冲：insert 把 ASCII 字母/引号插到光标处；shell 只负责转键码 */
IME_API void        ime_session_insert(ImeSession* s, const char* ascii);
IME_API void        ime_session_set_cursor(ImeSession* s, int cursor);
IME_API int         ime_session_cursor(const ImeSession* s);
IME_API const char* ime_session_pinyin(const ImeSession* s);
IME_API const char* ime_session_committed(const ImeSession* s);
IME_API int         ime_session_empty(const ImeSession* s);
IME_API int         ime_session_has_undo(const ImeSession* s);

/* 候选查询：排序、过滤、去重全部在 core 内完成 */
IME_API int ime_session_query(ImeSession* s, ImeCandidate* out, int max);

/*
 * 快照查询：只依赖引擎与传入的 (pinyin, mode)，不读写任何 ImeSession 状态。
 * 平台外壳把它放到后台串行线程：主线程每次输入保存一份拼音快照，
 * 查询结果回来后再用 ime_session_set_candidates 装回会话。
 * 线程安全约定（核心库保证）：引擎可变状态（letter_cache、user_initials、
 * user 词库、bigram 等）由内部引擎锁串行化，本调用可与主线程上的
 * insert/backspace/select（学词）并发。但注意两点：① 它不是纯函数——
 * 会写上述引擎缓存；② 锁不保护引擎对象生命周期，ime_close / 引擎释放前
 * 调用方仍须保证没有在途查询（Android 外壳用 join 最多等 150ms）。
 */
IME_API int ime_session_query_state(ImeEngine* eng, const char* pinyin,
                                    int mode, int max_results,
                                    ImeCandidate* out);

/* 安装候选表：把后台快照查询的结果交给会话，随后的 select(index) 使用它。
 * 调用方需保证这份结果与当前会话拼音/模式一致（例如代次校验通过）。 */
IME_API void ime_session_set_candidates(ImeSession* s,
                                        const ImeCandidate* cands, int n);

/* 选词提交：学词、成词链、剩余拼音更新都在 core 内完成 */
IME_API int ime_session_select(ImeSession* s, int index, ImeSessionResult* out);

/* 回车：剩余拼音原样上屏 */
IME_API int ime_session_commit_raw(ImeSession* s, ImeSessionResult* out);

/* 标点上屏：选词后再接一段标点，composition 到此结束 */
IME_API int ime_session_select_with_tail(ImeSession* s, int index,
                                         const char* tail,
                                         ImeSessionResult* out);

/* 退格：core 给出唯一正确动作，外壳只执行 */
IME_API int ime_session_backspace(ImeSession* s, ImeBackspaceResult* out);

/* 测试/诊断：当前逐字成词链 */
IME_API const char* ime_session_learn_chain_word(const ImeSession* s);
IME_API const char* ime_session_learn_chain_pinyin(const ImeSession* s);

/* 纯判据：本次提交是否按"整句简拼"学。三个平台统一调用，避免再漏守卫。
 * word = UTF-8 候选词；consumed = 本次消耗字母数；total = 当前剩余输入字母总数。
 * 返回 1  ONLY WHEN 吃完整串 AND 候选至少两个字。最后一个单字必须返回 0，
 * 否则自动成词链会在最后一步断掉（dongsitong 只记住 dongsi 的 bug）。 */
IME_API int ime_is_sentence_commit(const char* word, int consumed, int total);

#ifdef __cplusplus
}
#endif

#endif  /* IME_SESSION_H */
