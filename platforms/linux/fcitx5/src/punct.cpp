#include "punct.h"

namespace dapeng {

bool isPunctKey(fcitx::KeySym sym) {
    switch (sym) {
    case FcitxKey_comma:
    case FcitxKey_period:
    case FcitxKey_slash:
    case FcitxKey_semicolon:
    case FcitxKey_bracketleft:
    case FcitxKey_bracketright:
    case FcitxKey_backslash:
    case FcitxKey_minus:
    case FcitxKey_equal:
    case FcitxKey_apostrophe:
    case FcitxKey_quotedbl:
    case FcitxKey_exclam:
    case FcitxKey_at:
    case FcitxKey_numbersign:
    case FcitxKey_dollar:
    case FcitxKey_percent:
    case FcitxKey_asciicircum:
    case FcitxKey_ampersand:
    case FcitxKey_asterisk:
    case FcitxKey_parenleft:
    case FcitxKey_parenright:
    case FcitxKey_underscore:
    case FcitxKey_plus:
    case FcitxKey_braceleft:
    case FcitxKey_braceright:
    case FcitxKey_bar:
    case FcitxKey_colon:
    case FcitxKey_less:
    case FcitxKey_greater:
    case FcitxKey_question:
    case FcitxKey_asciitilde:
        return true;
    default:
        return false;
    }
}

/* 表与 platforms/windows/tsf_ime.cpp 的 PunctText 保持一致，
 * 区别是这里直接按 fcitx::KeySym（已含 Shift 结果）查表，不用再判 Shift。 */
std::string punctText(fcitx::KeySym sym, bool *dqOpen, bool *sqOpen) {
    switch (sym) {
    /* ---- 无 Shift 的标点 ---- */
    case FcitxKey_comma:        return "，";
    case FcitxKey_period:       return "。";
    case FcitxKey_slash:        return "、";
    case FcitxKey_semicolon:    return "；";
    case FcitxKey_bracketleft:  return "【";
    case FcitxKey_bracketright: return "】";
    case FcitxKey_backslash:    return "、";
    case FcitxKey_minus:        return "－";
    case FcitxKey_equal:        return "＝";
    case FcitxKey_apostrophe:
        if (!sqOpen) return "‘";
        *sqOpen = !*sqOpen;
        return *sqOpen ? "‘" : "’";

    /* ---- Shift 后的符号 ---- */
    case FcitxKey_exclam:      return "！";
    case FcitxKey_at:          return "＠";
    case FcitxKey_numbersign:  return "＃";
    case FcitxKey_dollar:      return "￥";
    case FcitxKey_percent:     return "％";
    case FcitxKey_asciicircum: return "……";
    case FcitxKey_ampersand:   return "＆";
    case FcitxKey_asterisk:    return "＊";
    case FcitxKey_parenleft:   return "（";
    case FcitxKey_parenright:  return "）";
    case FcitxKey_underscore:  return "——";
    case FcitxKey_plus:        return "＋";
    case FcitxKey_braceleft:   return "｛";
    case FcitxKey_braceright:  return "｝";
    case FcitxKey_bar:         return "｜";
    case FcitxKey_colon:       return "：";
    case FcitxKey_less:        return "《";
    case FcitxKey_greater:     return "》";
    case FcitxKey_question:    return "？";
    case FcitxKey_asciitilde:  return "～";
    case FcitxKey_quotedbl:
        if (!dqOpen) return "“";
        *dqOpen = !*dqOpen;
        return *dqOpen ? "“" : "”";
    default:
        return {};
    }
}

} // namespace dapeng
