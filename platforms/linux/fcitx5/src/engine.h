#ifndef DAPENGIME_ENGINE_H
#define DAPENGIME_ENGINE_H

#include <string>
#include <vector>

#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>

#include "ime_config.h"
#include "ime_core.h"

namespace dapeng {

/* 每个输入上下文（每个窗口/焦点）一份输入状态，不能做成全局，
 * 因为 fcitx5 同时可能有多个 IC 处于焦点（多座位、远程桌面）。 */
class State : public fcitx::InputContextProperty {
public:
    std::string buffer;                   /* 当前拼音串 */
    int cursor = 0;                       /* 光标在 buffer 中的位置：退格删前、字母插入 */
    std::vector<ImeCandidate> candidates; /* 整串候选（未分页） */
    int page = 0;                         /* 当前页，从 0 开始 */
    bool dqOpen = false;                  /* 双引号交替 */
    bool sqOpen = false;                  /* 单引号交替 */
    /* 自动成词的累积链：同一个 composition 里连续选的字/词拼成整词学，
       逐字选「董」+「思」+「佟」才能记住 dongsitong→董思佟。 */
    std::string learnChainWord;
    std::string learnChainPinyin;

    void clear();
};

class Engine : public fcitx::InputMethodEngineV2 {
public:
    explicit Engine(fcitx::Instance *instance);
    ~Engine() override;

    void keyEvent(const fcitx::InputMethodEntry &entry,
                  fcitx::KeyEvent &event) override;
    void reset(const fcitx::InputMethodEntry &entry,
               fcitx::InputContextEvent &event) override;
    void deactivate(const fcitx::InputMethodEntry &entry,
                    fcitx::InputContextEvent &event) override;

private:
    State *state(fcitx::InputContext *ic);
    void reloadConfig();

    bool handleStart(fcitx::InputContext *ic, State *st, const fcitx::Key &key);
    bool handleComposing(fcitx::InputContext *ic, State *st,
                         const fcitx::Key &key);

    void refresh(fcitx::InputContext *ic, State *st);
    void commitCandidate(fcitx::InputContext *ic, State *st, int index);
    void commitRaw(fcitx::InputContext *ic, State *st);
    void clearComposition(fcitx::InputContext *ic, State *st);

    int pageSize() const;

    fcitx::Instance *instance_;
    ImeEngine *core_ = nullptr;
    std::string cfgPath_;
    ImeConfig config_{};
    fcitx::SimpleInputContextPropertyFactory<State> factory_;
};

} // namespace dapeng

#endif /* DAPENGIME_ENGINE_H */
