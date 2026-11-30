#include "keymap.h"

#include <cstring>

#include <fcitx-utils/keysym.h>

namespace dapeng {

namespace {

struct Entry {
    fcitx::KeySym sym;
    const char *name;
};

/* 与 core/include/ime_config.h 注释里的中性键名一一对应 */
constexpr Entry kTable[] = {
    {FcitxKey_minus, "Minus"},
    {FcitxKey_equal, "Equal"},
    {FcitxKey_bracketleft, "LeftBracket"},
    {FcitxKey_bracketright, "RightBracket"},
    {FcitxKey_comma, "Comma"},
    {FcitxKey_period, "Period"},
    {FcitxKey_slash, "Slash"},
    {FcitxKey_semicolon, "Semicolon"},
    {FcitxKey_apostrophe, "Quote"},
    {FcitxKey_backslash, "Backslash"},
    {FcitxKey_Page_Up, "PageUp"},
    {FcitxKey_Page_Down, "PageDown"},
    {FcitxKey_Left, "LeftArrow"},
    {FcitxKey_Right, "RightArrow"},
};

} // namespace

const char *neutralKeyName(fcitx::KeySym sym) {
    for (const auto &e : kTable) {
        if (e.sym == sym) {
            return e.name;
        }
    }
    return nullptr;
}

fcitx::KeySym symOfNeutralName(const char *name) {
    if (!name) {
        return FcitxKey_None;
    }
    for (const auto &e : kTable) {
        if (std::strcmp(e.name, name) == 0) {
            return e.sym;
        }
    }
    return FcitxKey_None;
}

} // namespace dapeng
