#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""下载词库数据附件并解压到仓库 data/ 目录。

词库（运行时二进制 + 构建源料）不进 git 仓库，以 GitHub Release
附件分发。clone 仓库后先跑本脚本，测试、构建、各端打包才有数据可用。

用法:
    python tools/fetch_dict.py                # 下载默认版本并解压
    python tools/fetch_dict.py --version v0.1.22
    python tools/fetch_dict.py --force        # data/ 已有数据时也重新下载

下载后校验 SHA256（附件同目录的 .sha256 文件），不匹配直接报错退出。
"""
import argparse
import hashlib
import os
import sys
import urllib.request
import zipfile

REPO = "huibiancheng/dapengime"
DEFAULT_VERSION = "v0.1.22"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", default=DEFAULT_VERSION,
                    help="Release 标签后缀，如 v0.1.22（默认 %(default)s）")
    ap.add_argument("--force", action="store_true",
                    help="data/ 已存在时也重新下载")
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    data_dir = os.path.join(root, "data")
    name = f"dapeng-dict-{args.version}.zip"
    base = f"https://github.com/{REPO}/releases/download/dicts-{args.version}"
    url = f"{base}/{name}"

    have = os.path.isdir(data_dir) and any(
        f.endswith((".fst", ".bin")) for f in os.listdir(data_dir))
    if have and not args.force:
        print(f"data/ 已有词库数据，跳过（--force 可强制重新下载）")
        return 0

    print(f"下载 {url} ...")
    tmp = os.path.join(root, "build", name) if os.path.isdir(
        os.path.join(root, "build")) else os.path.join(root, name)
    os.makedirs(os.path.dirname(tmp), exist_ok=True)
    try:
        urllib.request.urlretrieve(url, tmp)
    except Exception as e:  # noqa: BLE001
        print(f"下载失败: {e}", file=sys.stderr)
        print(f"若 Release 不存在，请检查版本标签: {args.version}", file=sys.stderr)
        return 1

    # 校验 sha256（.sha256 附件内容形如 "<hash>  <文件名>"）
    try:
        with urllib.request.urlopen(f"{base}/{name}.sha256") as r:
            expected = r.read().decode("ascii").split()[0].lower()
    except Exception:  # noqa: BLE001
        expected = None
        print("警告: 未能获取 .sha256 校验文件，跳过校验", file=sys.stderr)
    if expected:
        h = hashlib.sha256()
        with open(tmp, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
        if h.hexdigest() != expected:
            print(f"SHA256 不匹配: 期望 {expected}，实际 {h.hexdigest()}",
                  file=sys.stderr)
            return 1
        print("SHA256 校验通过")

    os.makedirs(data_dir, exist_ok=True)
    with zipfile.ZipFile(tmp) as z:
        # zip 内是 data/ 前缀，解压到仓库根目录
        z.extractall(root)
    print(f"已解压到 {data_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())