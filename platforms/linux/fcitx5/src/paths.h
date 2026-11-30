#ifndef DAPENGIME_PATHS_H
#define DAPENGIME_PATHS_H

#include <string>

namespace dapeng {

/* 词典目录（只读，随安装包发布）：
 *   DAPENGIME_DICT_DIR 环境变量 > 编译期 DAPENGIME_DATADIR（默认 /usr/share/dapengime） */
std::string dictDir();

/* 用户目录（可写，config.json / user.txt 所在）：遵循 XDG，逻辑复用 core/ime_config.cpp */
std::string userDataDir();

} // namespace dapeng

#endif /* DAPENGIME_PATHS_H */
