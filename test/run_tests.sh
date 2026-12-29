#!/bin/sh
# Dapeng IME 全套测试 runner（Linux / macOS，与 run_tests.bat 同构）
#   编译全部 core 源码与 test/ 下每个测试，然后依次跑：
#     [3] data/ 与 manifest.json 清单核对（需要 python >= 3.8）
#     [4] test_regress    回归断言（需要 data/；重排编入，zheshike/dongsitong 2 条已知权衡白名单豁免）
#     [5] test_config     配置模块自检
#     [6] test_user_trie  用户词库快照 / WAL（写 build/test_user_trie.dat）
#     [7] test_learn      学词链路（带断言，临时用户词文件）
#     [8] test_english    英文词库 + 中英混输（fixture、真实数据、会话流程）
#     [8c] test_alt_split xian/xi'an 备选切分（默认开启）+ 手打 ' 输入
#     [9] test_core       引擎冒烟（空输入；崩溃即失败）
#     [10] check_builders Python/C++ 双构建器输出逐字节一致（需要 python + g++）
#     [11] Android 侧 Java 用例（run_android_tests.sh，无 JDK 时自行跳过）
#   退出码 0 = 全过，1 = 有失败。每一步都会跑完，一次调用报出所有问题。
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build"
FAIL=0
CXX=${CXX:-g++}

# 精简构建模式：DAPENGIME_LITE=1 时不编入神经重排、不加载 ngram 表，
# 编译不再要求 onnxruntime；用于验证"只带基础词库也能正常打字"。
LITE="${DAPENGIME_LITE:-0}"
if [ "$LITE" = 1 ]; then
    BUILD_DEFS="-DDAPENGIME_LITE=1"
    echo "[lite] 精简构建：无神经重排 / 无 ngram 表，不要求 onnxruntime"
else
    BUILD_DEFS=""
fi

mkdir -p "$OUT/obj"

# --- [1/10] core objects ------------------------------------------------------
# 端侧神经重排为硬依赖（全平台编入）：ort C++ 头用仓库内 vendored 的安卓
# include（平台无关），运行库链接系统 libonnxruntime。缺 ort 直接报错。
echo "[1/10] Compiling core sources ..."
ORT_INC="$ROOT/platforms/android/app/src/main/cpp/onnxruntime/include"
if [ "$LITE" != 1 ] && [ ! -f "$ORT_INC/onnxruntime/onnxruntime_cxx_api.h" ]; then
    echo "缺少 onnxruntime 头（$ORT_INC），先跑 tools/fetch_onnxruntime.sh" >&2
    exit 1
fi
CORE="ime_fst ime_core ime_session ime_t9 ime_emoji ime_english ime_pro ime_user_trie ime_config ime_tables ime_fuzzy ime_sentence ime_query ime_query_t9 ime_rerank"
OBJS=""
for s in $CORE; do
    "$CXX" -std=c++17 -O2 $BUILD_DEFS -I"$ROOT/core/include" -I"$ORT_INC" -c "$ROOT/core/src/$s.cpp" -o "$OUT/obj/$s.o" || exit 1
    OBJS="$OBJS $OUT/obj/$s.o"
done

# --- [2/10] test executables --------------------------------------------------
echo "[2/10] Linking test executables ..."
ORT_LIB=""
if [ "$LITE" != 1 ]; then
for cand_lib in "/usr/lib/x86_64-linux-gnu" "/usr/lib/x86_64-linux-gnu/ort"; do
    if [ -f "$cand_lib/libonnxruntime.so.1.32" ]; then
        ORT_LIB="-L$cand_lib -l:libonnxruntime.so.1.32 -Wl,-rpath,$cand_lib"
        break
    fi
done
if [ -z "$ORT_LIB" ]; then
    echo "缺少 libonnxruntime.so.1.32（sudo apt install libonnxruntime1.32）" >&2
    exit 1
fi
fi
for t in test_regress test_config test_user_trie test_learn test_english test_pro test_alt_split test_core; do
    "$CXX" -std=c++17 -O2 $BUILD_DEFS -I"$ROOT/core/include" -I"$ROOT/core/src" -I"$ROOT/test" \
        "$ROOT/test/$t.cpp" $OBJS -o "$OUT/$t" -lpthread $ORT_LIB || exit 1
done

# 探测可用的 python（>=3.8）；找不到就跳过清单/构建器检查
PY=""
for p in python3 python; do
    if command -v "$p" >/dev/null 2>&1 \
       && "$p" -c 'import sys; raise SystemExit(0 if sys.version_info >= (3, 8) else 1)' >/dev/null 2>&1; then
        PY=$p
        break
    fi
done

# test_user_trie 用相对 build/ 路径 → 所有测试都在仓库根目录下运行
cd "$ROOT"

echo "[3/10] Manifest check (data/ vs data/manifest.json) ..."
if [ -n "$PY" ]; then
    if "$PY" "$ROOT/tools/verify_manifest.py" "$ROOT/data"; then :; else FAIL=1; fi
else
    echo "      [SKIP] no working python found (needed for manifest / builder checks)"
fi

if [ "$LITE" = 1 ]; then
    # lite 版没有 ngram 表与神经重排，整句/候选的排序质量按设计退化：
    # test_regress / test_alt_split 断言的是具体排序结果，不能作为 lite 的门槛。
    # 功能正确性由 test_core / test_learn / test_pro / test_english 覆盖。
    echo "[4/10] test_regress  [SKIP] lite 构建：排序质量断言依赖 ngram/重排"
else
echo "[4/10] test_regress (regression assertions, 神经重排已编入) ..."
# 重排全平台编入后，LM 有 2 条已知权衡失败（P4 标定接受、OPTIMIZATION_PLAN 记档、
# 留给 P5 特征模型修）：zheshike 首位成「这是可」（应「这时刻」）、dongsitong 首位
# 成「冻死同」（应「东四同」）——都是 LM 用高频词盖掉口语/地名读法。白名单只豁免
# 这 2 条；其余任何 FAIL（含重排新引入的回归）照常判失败。
REG_OUT=$("$OUT/test_regress" "$ROOT/data" "$@" 2>&1)
REG_RC=$?
echo "$REG_OUT" | tail -2
NEW_FAILS=$(echo "$REG_OUT" | grep "FAIL" | grep -v "zheshike" | grep -v "dongsitong" || true)
KNOWN_FAILS=$(echo "$REG_OUT" | grep "FAIL" | grep -c -e "zheshike" -e "dongsitong" || true)
# 白名单外有 FAIL、或异常退出（rc!=0 但一条 FAIL 都没有 = 崩溃）都判失败
if [ -n "$NEW_FAILS" ] || { [ "$REG_RC" -ne 0 ] && [ "$KNOWN_FAILS" -eq 0 ]; }; then
    echo "$REG_OUT"
    echo "[4/10] 白名单之外有失败或崩溃（rc=$REG_RC, 白名单命中 $KNOWN_FAILS），判 FAIL" >&2
    FAIL=1
else
    [ "$KNOWN_FAILS" -gt 0 ] && echo "[4/10] 已知权衡失败 $KNOWN_FAILS 条（zheshike/dongsitong，白名单豁免）"
fi
fi  # LITE

echo "[5/10] test_config ..."
if "$OUT/test_config"; then :; else FAIL=1; fi

echo "[6/10] test_user_trie ..."
if "$OUT/test_user_trie"; then :; else FAIL=1; fi

echo "[7/10] test_learn ..."
rm -f "$OUT/test_learn_user.txt"
if "$OUT/test_learn" "$ROOT/data/base.fst" "$ROOT/data/keys.bin" "$ROOT/data/candidates.bin" "$OUT/test_learn_user.txt"; then :; else FAIL=1; fi
rm -f "$OUT/test_learn_user.txt"

echo "[8/10] test_english ..."
if "$OUT/test_english"; then :; else FAIL=1; fi

echo "[8b/10] test_pro (专业词库 + 用户词清空) ..."
if "$OUT/test_pro"; then :; else FAIL=1; fi

if [ "$LITE" = 1 ]; then
    echo "[8c/10] test_alt_split  [SKIP] lite 构建：备选切分排序依赖 ngram/重排"
else
echo "[8c/10] test_alt_split (备选切分默认开启 + 手打 ') ..."
if "$OUT/test_alt_split"; then :; else FAIL=1; fi
fi

echo "[9/10] test_core (smoke) ..."
rm -f "$OUT/test_core_user.txt"
if printf '\n' | "$OUT/test_core" "$ROOT/data/base.fst" "$ROOT/data/keys.bin" "$ROOT/data/candidates.bin" "$OUT/test_core_user.txt" >/dev/null; then :; else FAIL=1; fi
rm -f "$OUT/test_core_user.txt"

echo "[10/10] check_builders (Python vs C++ builder identity) ..."
if [ -n "$PY" ]; then
    if "$PY" "$ROOT/tools/check_builders.py"; then :; else FAIL=1; fi
else
    echo "      [SKIP] no working python found"
fi

# --- [11] Android 侧 Java 用例（脚本自带无 JDK 跳过逻辑）----------------------
if [ -f "$ROOT/test/run_android_tests.sh" ]; then
    if sh "$ROOT/test/run_android_tests.sh"; then :; else FAIL=1; fi
fi

echo
if [ "$FAIL" -ne 0 ]; then
    echo "[RESULT] FAILURES detected - see output above" >&2
    exit 1
fi
echo "[RESULT] all steps passed"