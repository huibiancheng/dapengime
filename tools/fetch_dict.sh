#!/usr/bin/env bash
# 从 GitHub Release 附件获取大鹏输入法词库数据并解压到 data/。
#
# 词库不进 git 仓库，以 Release 附件分发：
#   tag:     dicts-v<版本>          （如 dicts-v0.1.23）
#   assets:  dapeng-dict-v<版本>.zip + dapeng-dict-v<版本>.zip.sha256
# clone 仓库后跑一次本脚本（或 fetch_dict.bat / fetch_dict.py），
# 测试、构建与各平台打包才有数据可用。
#
# 用法:
#   tools/fetch_dict.sh [版本] [--force]
#     版本    词库版本，如 0.1.23（默认读仓库根 VERSION 文件，v 前缀可有可无）
#     --force 本地已是该版本时也强制重新下载覆盖
#
# 依赖: curl、sha256sum、unzip（或 python3 兜底）
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
REPO="huibiancheng/dapengime"

FORCE=""
VER=""
for arg in "$@"; do
    case "$arg" in
        --force) FORCE=1 ;;
        [vV]*)   VER="${arg:1}" ;;
        *)       VER="$arg" ;;
    esac
done
if [ -z "$VER" ]; then
    if [ ! -f "$ROOT/VERSION" ]; then
        echo "[fetch_dict] 找不到 VERSION 文件，请显式指定版本" >&2
        exit 1
    fi
    VER="$(tr -d '[:space:]' < "$ROOT/VERSION")"
    VER="${VER#v}"; VER="${VER#V}"
fi

TAG="dicts-v$VER"
NAME="dapeng-dict-v$VER.zip"
BASE="https://github.com/$REPO/releases/download/$TAG"
MARKER="$ROOT/data/.dapeng-dict-version"

# 快速路径：本地已解压过同一版本就跳过
if [ -z "$FORCE" ] && [ -f "$MARKER" ] \
        && [ "$(tr -d '[:space:]' < "$MARKER")" = "$VER" ]; then
    echo "[fetch_dict] data/ 已有词库数据 v$VER，跳过（--force 可强制重新下载）"
    exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo "[fetch_dict] 下载 $TAG/$NAME ..."
if ! curl -fSL --connect-timeout 30 --max-time 600 --retry 3 -o "$TMP/$NAME" "$BASE/$NAME"; then
    echo "[fetch_dict] 下载失败：Release $TAG 可能不存在，请检查版本号" >&2
    exit 1
fi
if ! curl -fSL --connect-timeout 30 --max-time 120 --retry 3 -o "$TMP/$NAME.sha256" "$BASE/$NAME.sha256"; then
    echo "[fetch_dict] 下载 .sha256 校验文件失败，无法校验完整性" >&2
    exit 1
fi

EXPECTED="$(awk '{print $1}' "$TMP/$NAME.sha256" | tr 'A-F' 'a-f')"
ACTUAL="$(sha256sum "$TMP/$NAME" | awk '{print $1}')"
if [ "$EXPECTED" != "$ACTUAL" ]; then
    echo "[fetch_dict] SHA256 不匹配：期望 $EXPECTED，实际 $ACTUAL" >&2
    exit 1
fi
echo "[fetch_dict] SHA256 校验通过"

# zip 内是 data/ 前缀；先解到临时目录，再合并进仓库 data/（覆盖同名文件）
mkdir -p "$TMP/out" "$ROOT/data"
if command -v unzip >/dev/null 2>&1; then
    unzip -q -o "$TMP/$NAME" -d "$TMP/out"
elif command -v python3 >/dev/null 2>&1; then
    python3 -m zipfile -e "$TMP/$NAME" "$TMP/out"
else
    echo "[fetch_dict] 未找到 unzip 或 python3，无法解压 zip" >&2
    exit 1
fi
if [ ! -f "$TMP/out/data/manifest.json" ]; then
    echo "[fetch_dict] 压缩包结构异常：未找到 data/manifest.json" >&2
    exit 1
fi
cp -a "$TMP/out/data/." "$ROOT/data/"
echo "$VER" > "$MARKER"
echo "[fetch_dict] 完成：词库数据 v$VER 已解压到 $ROOT/data/"