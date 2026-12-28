# -*- coding: utf-8 -*-
"""校验 data/manifest.json 与实际数据文件一致（size + sha256）。

manifest.json 列出 data/ 下全部运行时二进制。测试/发布前先跑本脚本，
确保「测的就是要发的」：文件缺失、大小不符、哈希不符都会报错退出。

用法: python tools/verify_manifest.py [data_dir]   （默认 <repo>/data）
退出码 0 = 全部一致；1 = 有不一致。
"""
import hashlib
import json
import os
import sys


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    data_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "data")
    man_path = os.path.join(data_dir, "manifest.json")
    if not os.path.isfile(man_path):
        print("[FAIL] 找不到 %s" % man_path)
        return 1
    with open(man_path, "r", encoding="utf-8") as f:
        man = json.load(f)
    files = man.get("files")
    if not isinstance(files, dict) or not files:
        print("[FAIL] manifest.json 缺少 files 映射")
        return 1

    ok = True
    for name, meta in sorted(files.items()):
        path = os.path.join(data_dir, name)
        want_size = meta.get("size")
        want_sha = (meta.get("sha256") or "").lower()
        if not os.path.isfile(path):
            print("[FAIL] %-18s 文件缺失" % name)
            ok = False
            continue
        size = os.path.getsize(path)
        sha = sha256_of(path)
        if size != want_size or sha != want_sha:
            ok = False
            print("[FAIL] %-18s size %s（期望 %s）sha256 %s…（期望 %s…）"
                  % (name, size, want_size, sha[:12], want_sha[:12]))
        else:
            print("[OK]   %-18s %10d 字节  sha256=%s…" % (name, size, sha[:12]))

    if not ok:
        print("结论: data/ 与 manifest.json 不一致")
        return 1
    print("结论: %d 个文件全部与 manifest.json 一致" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())