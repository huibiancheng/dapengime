#import "DapengBridge.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "ime_core.h"

static const int kMaxCandidates = 64;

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

    [_lock lock];
    if (!_engine) {
        [_lock unlock];
        return @[];
    }
    /* 统一入口：声母整句 → 整句 → 整词 → 混拼，优先级写在 core，
       各平台外壳只调这一个函数。 */
    std::vector<ImeCandidate> merged((size_t)limit);
    const int n = ime_query_unified(_engine, pinyin.UTF8String, limit,
                                    merged.data());
    merged.resize((size_t)std::max(0, n));

    /* 整串字母被一条候选吃完的，标记为"来自声母整句"，学词走整句路径 */
    bool allLetters = pinyin.length > 0;
    for (NSUInteger i = 0; i < pinyin.length && allLetters; ++i) {
        const unichar c = [pinyin characterAtIndex:i];
        if (c < 'a' || c > 'z') allLetters = false;
    }

    NSMutableArray<DapengCandidate *> *result =
        [NSMutableArray arrayWithCapacity:merged.size()];
    for (const ImeCandidate &c : merged) {
        NSString *text = [NSString stringWithUTF8String:c.word] ?: @"";
        DapengCandidate *cand =
            [[DapengCandidate alloc] initWithText:text
                                     pinyinLength:c.pinyin_len
                                           isUser:c.is_user != 0];
        cand.fromAbbrevSentence = allLetters && c.pinyin_len == (int)pinyin.length;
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
