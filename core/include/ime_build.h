#ifndef DAPENGIME_IME_BUILD_H
#define DAPENGIME_IME_BUILD_H

/*
 * ime_build.h —— 构建变体开关的唯一来源
 *
 * 默认（未定义 DAPENGIME_LITE）= 常规构建：神经重排 + 全量 ngram 表。
 *
 * -DDAPENGIME_LITE=1 = 精简构建，面向嵌入式 / 低配终端 / 小体积安装包：
 *   - 不编入端侧神经重排，也就不再依赖 onnxruntime 的头与运行库；
 *   - 不加载词级 bigram / trigram / unigram 与字级搭配种子；
 *   - 只带基础词库（base.fst + keys.bin + candidates.bin）也能正常打字：
 *     全拼 / 简拼 / 整句解码照常工作，整句排序退化为词典 unigram +
 *     用户 bigram，候选仍然可用，只是歧义消解弱于常规版。
 *
 * 宏只从编译命令行传入，不在运行时配置里出现；源码里所有条件编译都读
 * 下面两个派生宏，不要直接判断 DAPENGIME_LITE。
 */
#ifndef DAPENGIME_LITE
#  define DAPENGIME_LITE 0
#endif

#if DAPENGIME_LITE
#  define DAPENGIME_HAVE_RERANK 0
#  define DAPENGIME_HAVE_NGRAM  0
#else
#  define DAPENGIME_HAVE_RERANK 1
#  define DAPENGIME_HAVE_NGRAM  1
#endif

#endif  // DAPENGIME_IME_BUILD_H
