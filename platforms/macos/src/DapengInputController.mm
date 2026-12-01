#import <Cocoa/Cocoa.h>
#import <InputMethodKit/InputMethodKit.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "ime_core.h"

static const int kPageSize = 9;
static const int kMaxCandidates = 45;

static ImeEngine *g_engine = nullptr;

/* 词典随 .app 打包在 Contents/Resources/data 下，用户词库写 Application Support */
static void EnsureEngine() {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *basePath = [[NSBundle mainBundle] pathForResource:@"base"
                                                             ofType:@"fst"
                                                        inDirectory:@"data"];
        if (!basePath) {
            NSLog(@"[dapeng] 找不到 Contents/Resources/data/base.fst");
            return;
        }
        std::string base = basePath.UTF8String;
        std::string dir = base.substr(0, base.find_last_of('/') + 1);

        NSString *support = [NSSearchPathForDirectoriesInDomains(
            NSApplicationSupportDirectory, NSUserDomainMask, YES) firstObject];
        NSString *userDir = [support stringByAppendingPathComponent:@"dapengime"];
        [[NSFileManager defaultManager] createDirectoryAtPath:userDir
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        NSString *userFile = [userDir stringByAppendingPathComponent:@"user-macos.txt"];

        g_engine = ime_open((dir + "base.fst").c_str(),
                            (dir + "keys.bin").c_str(),
                            (dir + "candidates.bin").c_str(),
                            userFile.UTF8String);
        if (!g_engine) {
            NSLog(@"[dapeng] ime_open 失败，词库目录: %s", dir.c_str());
        }
    });
}

static NSString *ToNs(const std::string &s) {
    NSString *str = [NSString stringWithUTF8String:s.c_str()];
    return str ?: @"";
}

/* UTF-8 字数：声母整句的触发条件之一（候选是不是单字） */
static int CountUtf8Chars(const std::string &s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

@interface DapengInputController : IMKInputController {
    std::string _buffer;
    std::vector<ImeCandidate> _cands;
    int _page;
    BOOL _emoji;
    /* 声母整句：本次命中的输入与置顶候选，上屏时据此选专用学词接口 */
    std::string _abbrevInput;
    std::vector<std::string> _abbrevWords;
    IMKCandidates *_panel;
    id _client;
}
@end

@implementation DapengInputController

- (id)initWithServer:(IMKServer *)server
            delegate:(id)delegate
              client:(id)inputClient {
    self = [super initWithServer:server delegate:delegate client:inputClient];
    if (self) {
        EnsureEngine();
        _client = inputClient;
        _page = 0;
        _emoji = NO;
        _panel = [[IMKCandidates alloc]
            initWithServer:server
                 panelType:kIMKSingleColumnScrollingCandidatePanel];
    }
    return self;
}

- (void)dealloc {
    [_panel hide];
}

#pragma mark - 组合与候选

- (void)setPreedit {
    if (!_client) return;
    std::string text = _emoji ? ("：" + _buffer) : _buffer;
    NSString *s = ToNs(text);
    [_client setMarkedText:s
            selectionRange:NSMakeRange(s.length, 0)
          replacementRange:NSMakeRange(NSNotFound, 0)];
}

- (void)refresh {
    if (!g_engine) return;

    _cands.resize(static_cast<size_t>(kMaxCandidates));
    int n = 0;
    if (_emoji) {
        n = ime_query_emoji(g_engine, _buffer.c_str(), kMaxCandidates,
                            _cands.data());
    } else {
        n = ime_query_phrase(g_engine, _buffer.c_str(), kMaxCandidates,
                             _cands.data());
        if (n < 0) n = 0;

        /* 整句候选置顶，与 Windows TSF / Linux IBus 保持一致 */
        if (_buffer.size() >= 4) {
            ImeCandidate sent[4];
            const int sn = ime_query_sentence(g_engine, _buffer.c_str(), 4, sent);
            std::vector<ImeCandidate> merged;
            for (int i = 0; i < sn; ++i) {
                bool dup = false;
                for (int j = 0; j < n; ++j) {
                    if (std::strcmp(sent[i].word, _cands[j].word) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) merged.push_back(sent[i]);
            }
            for (int i = 0; i < n; ++i) merged.push_back(_cands[i]);
            n = std::min(static_cast<int>(merged.size()), kMaxCandidates);
            std::copy(merged.begin(), merged.begin() + n, _cands.begin());
        }
    }

    /* 声母整句：纯小写字母，且词组候选为空或只有单字时，按首字母解一句话
       （wsm → 为什么）。全拼正常出词时不会进这里。 */
    _abbrevInput.clear();
    _abbrevWords.clear();
    if (!_emoji && _buffer.size() >= 3 && _buffer.size() <= 24) {
        bool letters = true;
        for (char c : _buffer) {
            if (c < 'a' || c > 'z') { letters = false; break; }
        }
        bool headsSingle = true;
        const int heads = std::min<int>(3, n);
        for (int i = 0; i < heads; ++i) {
            if (CountUtf8Chars(_cands[i].word) != 1) { headsSingle = false; break; }
        }
        if (letters && (n == 0 || headsSingle)) {
            ImeCandidate ab[3];
            const int an =
                ime_query_abbrev_sentence(g_engine, _buffer.c_str(), 3, ab);
            std::vector<ImeCandidate> merged;
            for (int i = 0; i < an; ++i) {
                bool dup = false;
                for (int j = 0; j < n; ++j) {
                    if (std::strcmp(ab[i].word, _cands[j].word) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;
                merged.push_back(ab[i]);
                _abbrevWords.push_back(ab[i].word);
            }
            if (!merged.empty()) {
                for (int i = 0; i < n; ++i) merged.push_back(_cands[i]);
                n = std::min(static_cast<int>(merged.size()), kMaxCandidates);
                std::copy(merged.begin(), merged.begin() + n, _cands.begin());
                _abbrevInput = _buffer;
            }
        }
    }
    if (n < 0) n = 0;
    _cands.resize(static_cast<size_t>(n));

    [self setPreedit];
    [self showPanel];
}

- (void)showPanel {
    if (!_panel) return;
    if (_cands.empty()) {
        [_panel hide];
        return;
    }
    const int start = _page * kPageSize;
    NSMutableArray *items = [NSMutableArray array];
    for (int i = start;
         i < static_cast<int>(_cands.size()) && i < start + kPageSize; ++i) {
        [items addObject:ToNs(_cands[i].word)];
    }
    if (items.count == 0) {
        [_panel hide];
        return;
    }
    [_panel setCandidateData:items];
    [_panel show:kIMKLocateCandidatesBelowHint];
}

- (void)clearStateWithClient:(id)client {
    _buffer.clear();
    _cands.clear();
    _abbrevInput.clear();
    _abbrevWords.clear();
    _page = 0;
    _emoji = NO;
    [_panel hide];
    if (client) {
        [client setMarkedText:@""
               selectionRange:NSMakeRange(0, 0)
             replacementRange:NSMakeRange(NSNotFound, 0)];
    }
}

- (void)commitRawWithClient:(id)client {
    if (!_buffer.empty() && client) {
        NSString *text = ToNs(_buffer);
        [client insertText:text
          replacementRange:NSMakeRange(NSNotFound, 0)];
    }
    [self clearStateWithClient:client];
}

- (void)commitCandidate:(int)index client:(id)client {
    if (index < 0 || index >= static_cast<int>(_cands.size())) return;
    const ImeCandidate cand = _cands[index];
    if (!_emoji && g_engine && cand.pinyin_len >= 0) {
        const size_t consume = std::min(
            static_cast<size_t>(cand.pinyin_len), _buffer.size());
        const std::string py =
            cand.pinyin_len > 0 ? _buffer.substr(0, consume) : _buffer;
        if (!py.empty()) {
            /* 声母整句候选走专用接口，按解出的词序列记 bigram */
            bool abbrevHit = false;
            if (!_abbrevInput.empty() && _abbrevInput == _buffer) {
                for (const auto &w : _abbrevWords) {
                    if (w == cand.word) {
                        ime_learn_abbrev_sentence(
                            g_engine, _buffer.c_str(), cand.word, 1.0f);
                        abbrevHit = true;
                        break;
                    }
                }
            }
            if (!abbrevHit) {
                ime_learn(g_engine, py.c_str(), cand.word, 1.0f);
            }
        }
    }
    if (client) {
        NSString *text = ToNs(cand.word);
        [client insertText:text
          replacementRange:NSMakeRange(NSNotFound, 0)];
    }
    [self clearStateWithClient:client];
}

#pragma mark - 按键

- (BOOL)handleEmojiKey:(NSEvent *)event {
    const unsigned short code = event.keyCode;
    NSString *chars = event.charactersIgnoringModifiers;

    if (code == 51) {  /* Backspace */
        if (!_buffer.empty()) _buffer.pop_back();
        _page = 0;
        if (_buffer.empty()) {
            [self clearStateWithClient:_client];
        } else {
            [self refresh];
        }
        return YES;
    }
    if (code == 53) {  /* Esc */
        [self clearStateWithClient:_client];
        return YES;
    }
    if (code == 36 || code == 76) {  /* Return / 小键盘 Enter */
        [self commitRawWithClient:_client];
        return YES;
    }
    if (code == 49) {  /* Space */
        if (!_cands.empty()) {
            [self commitCandidate:_page * kPageSize client:_client];
        } else {
            [self clearStateWithClient:_client];
        }
        return YES;
    }
    if (code == 116 || code == 123) {  /* PageUp / Left */
        if (_page > 0) {
            --_page;
            [self refresh];
        }
        return YES;
    }
    if (code == 121 || code == 124) {  /* PageDown / Right */
        const int pages =
            std::max(1, (static_cast<int>(_cands.size()) + kPageSize - 1) / kPageSize);
        if (_page + 1 < pages) {
            ++_page;
            [self refresh];
        }
        return YES;
    }

    unichar ch = chars.length ? [chars characterAtIndex:0] : 0;
    if (ch >= '1' && ch <= '9') {
        const int index = _page * kPageSize + (ch - '1');
        if (index < static_cast<int>(_cands.size())) {
            [self commitCandidate:index client:_client];
        }
        return YES;
    }
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<unichar>(ch - 'A' + 'a');
    if (ch >= 'a' && ch <= 'z') {
        _buffer.push_back(static_cast<char>(ch));
        _page = 0;
        [self refresh];
        return YES;
    }

    /* 其它键退出表情模式，按键交给应用 */
    [self clearStateWithClient:_client];
    return NO;
}

- (BOOL)handleEvent:(NSEvent *)event client:(id)sender {
    if (event.type != NSEventTypeKeyDown) return NO;
    _client = sender;

    const NSUInteger flags =
        event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    if (flags & (NSEventModifierFlagCommand | NSEventModifierFlagControl |
                 NSEventModifierFlagOption)) {
        if (!_buffer.empty()) [self commitRawWithClient:sender];
        return NO;
    }

    if (_buffer.empty() && !_emoji) {
        NSString *chars = event.charactersIgnoringModifiers;
        unichar ch = chars.length ? [chars characterAtIndex:0] : 0;
        if (ch == ':' || ch == 0xFF1A) {
            _emoji = YES;
            _page = 0;
            [self refresh];
            return YES;
        }
    }
    if (_emoji) {
        return [self handleEmojiKey:event];
    }

    const unsigned short code = event.keyCode;
    NSString *chars = event.charactersIgnoringModifiers;

    if (code == 51) {  /* Backspace */
        if (_buffer.empty()) return NO;
        _buffer.pop_back();
        _page = 0;
        if (_buffer.empty()) {
            [self clearStateWithClient:sender];
        } else {
            [self refresh];
        }
        return YES;
    }
    if (code == 53) {  /* Esc */
        if (_buffer.empty()) return NO;
        [self clearStateWithClient:sender];
        return YES;
    }
    if (code == 36 || code == 76) {  /* Return */
        if (_buffer.empty()) return NO;
        [self commitRawWithClient:sender];
        return YES;
    }
    if (code == 49) {  /* Space */
        if (_buffer.empty()) return NO;
        if (!_cands.empty()) {
            [self commitCandidate:_page * kPageSize client:sender];
        } else {
            [self commitRawWithClient:sender];
        }
        return YES;
    }
    if (code == 48) {  /* Tab：逐字上屏 */
        if (_buffer.empty()) return NO;
        if (!_cands.empty()) {
            [self commitCandidate:_page * kPageSize client:sender];
        }
        return YES;
    }
    if (code == 116 || code == 123) {  /* PageUp / Left */
        if (_buffer.empty()) return NO;
        if (_page > 0) {
            --_page;
            [self showPanel];
        }
        return YES;
    }
    if (code == 121 || code == 124) {  /* PageDown / Right */
        if (_buffer.empty()) return NO;
        const int pages =
            std::max(1, (static_cast<int>(_cands.size()) + kPageSize - 1) / kPageSize);
        if (_page + 1 < pages) {
            ++_page;
            [self showPanel];
        }
        return YES;
    }

    unichar ch = chars.length ? [chars characterAtIndex:0] : 0;
    if (ch >= '1' && ch <= '9') {
        if (_buffer.empty() || _cands.empty()) return NO;
        const int index = _page * kPageSize + (ch - '1');
        if (index < static_cast<int>(_cands.size())) {
            [self commitCandidate:index client:sender];
        }
        return YES;
    }
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<unichar>(ch - 'A' + 'a');
    if (ch >= 'a' && ch <= 'z') {
        _buffer.push_back(static_cast<char>(ch));
        _page = 0;
        [self refresh];
        return YES;
    }

    if (!_buffer.empty()) {
        [self commitRawWithClient:sender];
    }
    return NO;
}

#pragma mark - 候选点击与生命周期

- (void)candidateSelected:(NSAttributedString *)candidateString {
    if (!_client) return;
    NSString *picked = [candidateString string];
    const int start = _page * kPageSize;
    for (int i = start;
         i < static_cast<int>(_cands.size()) && i < start + kPageSize; ++i) {
        if ([ToNs(_cands[i].word) isEqualToString:picked]) {
            [self commitCandidate:i client:_client];
            return;
        }
    }
}

- (void)activateServer:(id)sender {
    [super activateServer:sender];
    _client = sender;
    [self clearStateWithClient:sender];
}

- (void)deactivateServer:(id)sender {
    [self commitRawWithClient:sender];
    [super deactivateServer:sender];
}

@end
