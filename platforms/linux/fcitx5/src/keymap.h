#ifndef DAPENGIME_KEYMAP_H
#define DAPENGIME_KEYMAP_H

#include <fcitx-utils/key.h>

namespace dapeng {

/* fcitx5 fcitx::KeySym -> config.json 里的"中性键名"（Minus / Equal / PageUp ...）。
 * 中性名由 core/include/ime_config.h 定义，Windows 侧映射成 VK，这边映射成 fcitx::KeySym。 */
const char *neutralKeyName(fcitx::KeySym sym);

/* 反查：中性键名 -> fcitx::KeySym，找不到返回 FcitxKey_None */
fcitx::KeySym symOfNeutralName(const char *name);

} // namespace dapeng

#endif /* DAPENGIME_KEYMAP_H */
