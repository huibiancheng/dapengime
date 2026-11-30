#include "paths.h"

#include <cstdlib>

#include "ime_config.h"

#ifndef DAPENGIME_DATADIR
#define DAPENGIME_DATADIR "/usr/share/dapengime"
#endif

namespace dapeng {

std::string dictDir() {
    if (const char *env = std::getenv("DAPENGIME_DICT_DIR"); env && *env) {
        return env;
    }
    return DAPENGIME_DATADIR;
}

std::string userDataDir() {
    char buf[1024];
    if (ime_config_data_dir(buf, sizeof(buf)) <= 0) {
        return {};
    }
    return buf;
}

} // namespace dapeng
