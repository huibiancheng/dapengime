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
    ${DAPENGIME_REPO_ROOT}/core/src/ime_pro.cpp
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
# 移动端：整句 DP beam 收半档（见 core/src/ime_sentence.cpp 的 DAPENGIME_MOBILE）
target_compile_definitions(dapengime_core PRIVATE DAPENGIME_MOBILE)

# 端侧神经重排（msime/pinyin-ime-keystroke-reranker-8M，ONNX）：与 Linux 构建
# 同款弱隔离——仅当 onnxruntime 头文件与 arm64 运行库都在时才编入 ime_rerank.cpp
# 并定义 DAPENGIME_HAVE_RERANK；缺依赖时跳过并告警（整句重排自动关闭，引擎降级）。
# 依赖由 tools/fetch_onnxruntime.sh 下载解包（gitignore，不入库）。
set(ORT_INC "${CMAKE_CURRENT_SOURCE_DIR}/onnxruntime/include")
set(ORT_SO "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/arm64-v8a/libonnxruntime.so")
if(EXISTS "${ORT_INC}/onnxruntime/onnxruntime_cxx_api.h" AND EXISTS "${ORT_SO}")
    add_library(onnxruntime SHARED IMPORTED)
    set_target_properties(onnxruntime PROPERTIES IMPORTED_LOCATION "${ORT_SO}")
    target_sources(dapengime_core PRIVATE
        ${DAPENGIME_REPO_ROOT}/core/src/ime_rerank.cpp)
    target_compile_definitions(dapengime_core PRIVATE DAPENGIME_HAVE_RERANK)
    target_include_directories(dapengime_core PRIVATE "${ORT_INC}")
    target_link_libraries(dapengime_core PRIVATE onnxruntime)
    message(STATUS "dapengime: 启用端侧神经重排 (onnxruntime ${ORT_SO})")
else()
    message(WARNING "dapengime: 未找到 onnxruntime（先运行 tools/fetch_onnxruntime.sh），跳过神经重排")
endif()

add_library(dapengime SHARED ime_jni.cpp)
target_link_libraries(dapengime PRIVATE dapengime_core)
target_compile_options(dapengime PRIVATE -fexceptions)
