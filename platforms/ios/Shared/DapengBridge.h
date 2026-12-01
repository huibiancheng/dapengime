#import <Foundation/Foundation.h>

/*
 * ObjC++ 桥：把纯 C 的 ime_core 包成 Swift 可调用的对象。
 * 键盘扩展（Swift）只依赖本头文件，不直接接触 C ABI。
 */

NS_ASSUME_NONNULL_BEGIN

/* 一条候选词 */
@interface DapengCandidate : NSObject

@property (nonatomic, copy, readonly) NSString *text;
/* 选中该候选应消耗的拼音字符数；负数表示拼音不是该词的完整拼音（只上屏、不学词） */
@property (nonatomic, assign, readonly) NSInteger pinyinLength;
/* 1 = 用户词频里已经有的词 */
@property (nonatomic, assign, readonly) BOOL isUser;
/* YES = 这条候选来自"声母整句"解码，上屏时走逐词学 bigram 的专用接口 */
@property (nonatomic, assign) BOOL fromAbbrevSentence;

- (instancetype)initWithText:(NSString *)text
                pinyinLength:(NSInteger)pinyinLength
                      isUser:(BOOL)isUser;

@end

@interface DapengEngine : NSObject

+ (instancetype)sharedEngine;

@property (nonatomic, assign, readonly, getter=isReady) BOOL ready;

/*
 * 打开引擎。directory 为包含 Data/base.fst 的目录（扩展 bundle 的 resourcePath），
 * userPath 为用户词库文件路径（可选，传 nil 表示不启用用户词频）。
 * 重复调用不会重复打开，返回当前是否可用。
 */
- (BOOL)openWithResourceDirectory:(NSString *)directory
               userDictionaryPath:(nullable NSString *)userPath;

/* 文字候选：内部已把整句候选去重后置顶 */
- (NSArray<DapengCandidate *> *)candidatesForPinyin:(NSString *)pinyin
                                         maxResults:(NSInteger)maxResults;

/* 表情候选：query 为拼音 / 英文 / 中文关键词 */
- (NSArray<DapengCandidate *> *)emojiCandidatesForQuery:(NSString *)query
                                             maxResults:(NSInteger)maxResults;

/* 学词：pinyin 为已消耗的那段输入 */
- (void)learnPinyin:(NSString *)pinyin word:(NSString *)word;

/* 声母整句上屏：initials 为整串声母，sentence 为选中的整句 */
- (void)learnAbbrevSentence:(NSString *)initials sentence:(NSString *)sentence;

/* 断开 bigram 上下文（键盘收起 / 切换焦点时调用） */
- (void)breakContext;

- (void)close;

@end

NS_ASSUME_NONNULL_END
