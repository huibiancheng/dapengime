cmake_minimum_required(VERSION 3.22.1)
project(dapengime_jni LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# 由 app/build.gradle 传入；未传时按目录层级回退到仓库根
if(NOT DEFINED DAPENGIME_REPO_ROOT)
    set(DAPENGIME_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../..")
endif()

# 与 Windows / Linux 宿主共用同一份核心源码
add_library(dapengime_core STATIC
    ${DAPENGIME_REPO_ROOT}/core/src/ime_core.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_t9.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_session.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_emoji.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_english.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_fst.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_user_trie.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_config.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_tables.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_fuzzy.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_sentence.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_query.cpp
    ${DAPENGIME_REPO_ROOT}/core/src/ime_query_t9.cpp
)
target_include_directories(dapengime_core PUBLIC
    ${DAPENGIME_REPO_ROOT}/core/include
)
# Materialize() 里用了 try/catch，显式打开异常
target_compile_options(dapengime_core PRIVATE -fexceptions)

add_library(dapengime SHARED ime_jni.cpp)
target_link_libraries(dapengime PRIVATE dapengime_core)
target_compile_options(dapengime PRIVATE -fexceptions)
