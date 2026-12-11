cmake_minimum_required(VERSION 3.16)
project(dapengime-fcitx5 VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(GNUInstallDirs)

find_package(Fcitx5Core 5.1 REQUIRED)
find_package(Fcitx5Utils REQUIRED)

set(DAPENGIME_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(DAPENGIME_DATADIR "${CMAKE_INSTALL_FULL_DATADIR}/dapengime"
    CACHE PATH "安装后词典所在目录（编译期写死进 addon）")

# ---- 共享核心：与 Windows/后续 macOS 宿主同一份源码 ----
add_library(dapengime_core STATIC
    ${DAPENGIME_REPO_ROOT}/core/src/ime_core.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_t9.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_session.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_emoji.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_fst.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_user_trie.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_config.cpp
)
target_include_directories(dapengime_core PUBLIC
    ${DAPENGIME_REPO_ROOT}/core/include
)

# ---- fcitx5 addon ----
add_library(dapengime MODULE
    src/addon.cpp
    src/engine.cpp
    src/keymap.cpp
    src/paths.cpp
    src/punct.cpp
)
target_link_libraries(dapengime PRIVATE dapengime_core Fcitx5::Core)
target_compile_definitions(dapengime PRIVATE
    DAPENGIME_DATADIR="${DAPENGIME_DATADIR}"
)

install(TARGETS dapengime
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/fcitx5
)

install(FILES data/addon.conf
    DESTINATION ${CMAKE_INSTALL_DATADIR}/fcitx5/addon
    RENAME dapengime.conf
)
install(FILES data/inputmethod.conf
    DESTINATION ${CMAKE_INSTALL_DATADIR}/fcitx5/inputmethod
    RENAME dapengime.conf
)

# ---- 词典（只读，和 Windows 安装包同一套文件）----
install(FILES
    ${DAPENGIME_REPO_ROOT}/data/base.fst
    ${DAPENGIME_REPO_ROOT}/data/keys.bin
    ${DAPENGIME_REPO_ROOT}/data/candidates.bin
    ${DAPENGIME_REPO_ROOT}/data/abbrev.bin
    ${DAPENGIME_REPO_ROOT}/data/initial.bin
    ${DAPENGIME_REPO_ROOT}/data/word_bigram.bin
    DESTINATION ${DAPENGIME_DATADIR}
)
