#import "DapengBridge.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

#include "ime_core.h"

static const int kMaxCandidates = 64;

/* UTF-8 字数：声母整句的触发条件之一（候选是不是单字） */
static int Utf8CharCount(const std::string &s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

@implementation DapengCandidate

- (instancetype)initWithText:(NSString *)text
                pinyinLength:(NSInteger)pinyinLength
                      isUser:(BOOL)isUser {
    if ((self = [super init])) {
        _text = [text copy];
        _pinyinLength = pinyinLength;
        _isUser = isUser;
    }
    return self;
}

@end

@implementation DapengEngine {
    ImeEngine *_engine;
    NSLock *_lock;
}

+ (instancetype)sharedEngine {
    static DapengEngine *shared = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        shared = [[DapengEngine alloc] init];
    });
    return shared;
}

- (instancetype)init {
    if ((self = [super init])) {
        _lock = [[NSLock alloc] init];
    }
    return self;
}

- (BOOL)isReady {
    [_lock lock];
    const BOOL ready = _engine != nullptr;
    [_lock unlock];
    return ready;
}

- (BOOL)openWithResourceDirectory:(NSString *)directory
               userDictionaryPath:(NSString *)userPath {
    [_lock lock];
    if (_engine) {
        [_lock unlock];
        return YES;
    }

    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *dataDir = [directory stringByAppendingPathComponent:@"Data"];
    if (![fm fileExistsAtPath:[dataDir stringByAppendingPathComponent:@"base.fst"]]) {
        /* 兼容把数据平铺到 bundle 根目录的打包方式 */
        dataDir = directory;
    }
    if (![fm fileExistsAtPath:[dataDir stringByAppendingPathComponent:@"base.fst"]]) {
        NSLog(@"[dapeng] 找不到词库：%@/base.fst", dataDir);
        [_lock unlock];
        return NO;
    }

    std::string dir(dataDir.fileSystemRepresentation);
    std::string user;
    if (userPath.length > 0) {
        NSString *userDir = [userPath stringByDeletingLastPathComponent];
        if (userDir.length > 0) {
            [fm createDirectoryAtPath:userDir
          withIntermediateDirectories:YES
                           attributes:nil
                                error:nil];
        }
        user.assign(userPath.fileSystemRepresentation);
    }

    _engine = ime_open((dir + "/base.fst").c_str(),
                       (dir + "/keys.bin").c_str(),
                       (dir + "/candidates.bin").c_str(),
                       user.empty() ? nullptr : user.c_str());
    if (!_engine) {
        NSLog(@"[dapeng] ime_open 失败：%s", ime_last_error());
    }
    const BOOL ok = _engine != nullptr;
    [_lock unlock];
    return ok;
}

- (NSArray<DapengCandidate *> *)candidatesForPinyin:(NSString *)pinyin
                                         maxResults:(NSInteger)maxResults {
    if (pinyin.length == 0) return @[];
    const int limit = (int)std::max<NSInteger>(1, std::min<NSInteger>(maxResults, kMaxCandidates));
    std::vector<ImeCandidate> phrase((size_t)limit);

    [_lock lock];
    if (!_engine) {
        [_lock unlock];
        return @[];
    }
    int n = ime_query_phrase(_engine, pinyin.UTF8String, limit, phrase.data());
    if (n < 0) n = 0;

    std::vector<ImeCandidate> merged;
    /* 整句候选置顶，和 Windows TSF / Linux IBus / macOS 的行为保持一致 */
    if (pinyin.length >= 4) {
        ImeCandidate sent[4];
        const int sn = ime_query_sentence(_engine, pinyin.UTF8String, 4, sent);
        for (int i = 0; i < sn; ++i) {
            bool dup = false;
            for (int j = 0; j < n; ++j) {
                if (std::strcmp(sent[i].word, phrase[j].word) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup) merged.push_back(sent[i]);
        }
    }
    for (int i = 0; i < n; ++i) merged.push_back(phrase[i]);

    /* 声母整句：纯小写字母，且词组候选为空或只有单字时，按首字母解一句话 */
    std::unordered_set<std::string> abbrevWords;
    if (pinyin.length >= 3 && pinyin.length <= 24) {
        bool letters = true;
        for (NSUInteger i = 0; i < pinyin.length; ++i) {
            const unichar c = [pinyin characterAtIndex:i];
            if (c < 'a' || c > 'z') { letters = false; break; }
        }
        bool headsSingle = true;
        const size_t heads = std::min<size_t>(3, merged.size());
        for (size_t i = 0; i < heads; ++i) {
            if (Utf8CharCount(merged[i].word) != 1) { headsSingle = false; break; }
        }
        if (letters && (merged.empty() || headsSingle)) {
            ImeCandidate ab[3];
            const int an = ime_query_abbrev_sentence(
                _engine, pinyin.UTF8String, 3, ab);
            std::vector<ImeCandidate> head;
            std::unordered_set<std::string> seen;
            for (const auto &c : merged) seen.insert(c.word);
            for (int i = 0; i < an; ++i) {
                std::string w(ab[i].word);
                if (!seen.insert(w).second) continue;
                head.push_back(ab[i]);
                abbrevWords.insert(w);
            }
            if (!head.empty()) {
                head.insert(head.end(), merged.begin(), merged.end());
                merged.swap(head);
            }
        }
    }
    if ((int)merged.size() > limit) merged.resize((size_t)limit);

    NSMutableArray<DapengCandidate *> *result =
        [NSMutableArray arrayWithCapacity:merged.size()];
    for (const ImeCandidate &c : merged) {
        NSString *text = [NSString stringWithUTF8String:c.word] ?: @"";
        DapengCandidate *cand =
            [[DapengCandidate alloc] initWithText:text
                                     pinyinLength:c.pinyin_len
                                           isUser:c.is_user != 0];
        cand.fromAbbrevSentence = abbrevWords.count(std::string(c.word)) > 0;
        [result addObject:cand];
    }
    [_lock unlock];
    return result;
}

- (NSArray<DapengCandidate *> *)emojiCandidatesForQuery:(NSString *)query
                                             maxResults:(NSInteger)maxResults {
    const int limit = (int)std::max<NSInteger>(1, std::min<NSInteger>(maxResults, kMaxCandidates));
    std::vector<ImeCandidate> buf((size_t)limit);

    [_lock lock];
    if (!_engine) {
        [_lock unlock];
        return @[];
    }
    const int n = ime_query_emoji(_engine, query.UTF8String, limit, buf.data());
    NSMutableArray<DapengCandidate *> *result = [NSMutableArray array];
    for (int i = 0; i < n; ++i) {
        NSString *text = [NSString stringWithUTF8String:buf[i].word] ?: @"";
        [result addObject:[[DapengCandidate alloc] initWithText:text
                                                   pinyinLength:0
                                                         isUser:NO]];
    }
    [_lock unlock];
    return result;
}

- (void)learnPinyin:(NSString *)pinyin word:(NSString *)word {
    if (pinyin.length == 0 || word.length == 0) return;
    [_lock lock];
    if (_engine) {
        ime_learn(_engine, pinyin.UTF8String, word.UTF8String, 1.0f);
    }
    [_lock unlock];
}

- (void)learnAbbrevSentence:(NSString *)initials sentence:(NSString *)sentence {
    if (initials.length == 0 || sentence.length == 0) return;
    [_lock lock];
    if (_engine) {
        ime_learn_abbrev_sentence(_engine, initials.UTF8String,
                                  sentence.UTF8String, 1.0f);
    }
    [_lock unlock];
}

- (void)breakContext {
    [_lock lock];
    if (_engine) ime_break_context(_engine);
    [_lock unlock];
}

- (void)close {
    [_lock lock];
    if (_engine) {
        ime_close(_engine);
        _engine = nullptr;
    }
    [_lock unlock];
}

@end
