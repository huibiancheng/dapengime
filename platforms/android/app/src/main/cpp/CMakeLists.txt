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
    ${DAPENGIME_REPO_ROOT}/core/src/ime_rerank.cpp
)
target_include_directories(dapengime_core PUBLIC
    ${DAPENGIME_REPO_ROOT}/core/include
)
# Materialize() 里用了 try/catch，显式打开异常
target_compile_options(dapengime_core PRIVATE -fexceptions)
# 移动端：整句 DP beam 收半档（见 core/src/ime_sentence.cpp 的 DAPENGIME_MOBILE）
target_compile_definitions(dapengime_core PRIVATE DAPENGIME_MOBILE)

# 精简构建开关：-DDAPENGIME_LITE=ON 时不编入神经重排（无需 ort）、不加载 ngram 表，
# 源码不变，走 core/include/ime_build.h 的条件编译。默认 OFF，与常规构建一致。
option(DAPENGIME_LITE "Lite build: no ONNX rerank, no ngram tables" OFF)

# 端侧神经重排（msime/pinyin-ime-keystroke-reranker-8M，ONNX）：常规构建全平台
# 编入，ort 是硬依赖——头文件与 arm64 运行库任一缺失直接 FATAL（不再降级跳过）。
# 依赖由 tools/fetch_onnxruntime.sh 下载解包（gitignore，不入库）。
if(DAPENGIME_LITE)
    target_compile_definitions(dapengime_core PRIVATE DAPENGIME_LITE=1)
    message(STATUS "dapengime: LITE 构建（无神经重排 / 无 ngram 表），跳过 onnxruntime")
else()
    set(ORT_INC "${CMAKE_CURRENT_SOURCE_DIR}/onnxruntime/include")
    set(ORT_SO "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/arm64-v8a/libonnxruntime.so")
    if(NOT EXISTS "${ORT_INC}/onnxruntime/onnxruntime_cxx_api.h" OR NOT EXISTS "${ORT_SO}")
        message(FATAL_ERROR "dapengime: 缺少 onnxruntime（重排为硬依赖），先运行 tools/fetch_onnxruntime.sh")
    endif()
    add_library(onnxruntime SHARED IMPORTED)
    set_target_properties(onnxruntime PROPERTIES IMPORTED_LOCATION "${ORT_SO}")
    target_include_directories(dapengime_core PRIVATE "${ORT_INC}")
    target_link_libraries(dapengime_core PRIVATE onnxruntime)
    message(STATUS "dapengime: 端侧神经重排已编入 (onnxruntime ${ORT_SO})")
endif()

add_library(dapengime SHARED ime_jni.cpp)
target_link_libraries(dapengime PRIVATE dapengime_core)
target_compile_options(dapengime PRIVATE -fexceptions)
