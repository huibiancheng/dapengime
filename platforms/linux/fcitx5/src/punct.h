#ifndef DAPENGIME_PUNCT_H
#define DAPENGIME_PUNCT_H

#include <string>

#include <fcitx-utils/key.h>

namespace dapeng {

/* 该键是否属于需要转换成全角的标点键 */
bool isPunctKey(fcitx::KeySym sym);

/* ASCII 标点 -> 全角标点，空串表示这个键不转。
 * 引号成对交替：dqOpen / sqOpen 记录下一次该出左引号还是右引号。 */
std::string punctText(fcitx::KeySym sym, bool *dqOpen, bool *sqOpen);

} // namespace dapeng

#endif /* DAPENGIME_PUNCT_H */
