#!/usr/bin/env python3
"""用 GitHub Git Data API 推送本地 commit，绕过被阻断的 git-receive-pack。

背景：某些网络/容器里 `git push`（SSH 22、HTTPS POST git-receive-pack）会卡死或
返回「Empty reply from server」，但 GitHub REST API 是通的。这时用它代替 push。

用法：python3 tools/api-push.py <commit> [<commit> ...]   # 按从旧到新排列
要求：每个 commit 的父必须正好是远端当前 main，否则停下（不做自动 rebase）。

逐个重建 blob/tree/commit；只要 author/committer/时间戳/message 与本地一致，
重建出来的 commit sha 就和本地一样，远端历史不会分叉。删除文件、改模式也支持。

注意：只推 main，不推 tag（tag 用 gh release create --target <sha> 建）。
"""
import base64
import datetime
import json
import re
import subprocess
import sys
import urllib.request

REPO = "huibiancheng/dapengime"
REPO_DIR = "/home/peng/dev/dapengime"
TOKEN = subprocess.check_output(["gh", "auth", "token"], text=True).strip()
BRANCH_REF = "/git/refs/heads/main"


def api(method, path, data=None):
    """走 gh api：urllib 在本机会被环境代理干扰（直接 404），gh 走自己的通道。"""
    cmd = ["gh", "api", "--method", method, "/repos/" + REPO + path]
    stdin = None
    if data is not None:
        cmd += ["--input", "-"]
        stdin = json.dumps(data)
    r = subprocess.run(cmd, input=stdin, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit(f"gh api {method} {path} 失败: {r.stderr.strip()}\n{stdin or ''}")
    body = r.stdout.strip()
    return json.loads(body) if body else {}


def git(*args, binary=False):
    out = subprocess.check_output(["git", "-C", REPO_DIR, *args])
    return out if binary else out.decode()


def tree_entries(sha):
    out = git("cat-file", "-p", sha)
    ents = {}
    for line in out.splitlines():
        if not line.strip():
            break
        meta, name = line.split("\t", 1)
        mode, typ, s = meta.split()
        ents[name] = (mode, typ, s)
    return ents


def parse_person(s):
    m = re.match(r"(.*?) <(.*?)> (\d+) ([+-])(\d{2})(\d{2})$", s)
    if not m:
        raise SystemExit("无法解析身份行: " + s)
    name, email, ts, sign, hh, mm = m.groups()
    offset = datetime.timedelta(hours=int(hh), minutes=int(mm))
    if sign == "-":
        offset = -offset
    tz = datetime.timezone(offset)
    dt = datetime.datetime.fromtimestamp(int(ts), tz)
    return {"name": name, "email": email, "date": dt.isoformat()}


def commit_info(rev):
    out = git("cat-file", "-p", rev)
    head, msg = out.split("\n\n", 1)
    info = {"message": msg, "parents": []}
    for line in head.splitlines():
        if line.startswith("tree "):
            info["tree"] = line[5:].strip()
        elif line.startswith("parent "):
            info["parents"].append(line[7:].strip())
        elif line.startswith("author "):
            info["author"] = parse_person(line[7:])
        elif line.startswith("committer "):
            info["committer"] = parse_person(line[10:])
    return info


def upload_blob(sha):
    data = git("cat-file", "blob", sha, binary=True)
    r = api("POST", "/git/blobs", {"content": base64.b64encode(data).decode(), "encoding": "base64"})
    if r.get("sha") != sha:
        print(f"  ! blob sha 不同: 本地 {sha} 远端 {r.get('sha')}")
    return r["sha"]


def build_tree(base_sha, changes):
    """changes: {相对路径: (mode, blob_sha) 或 None 表示删除}"""
    ents = tree_entries(base_sha) if base_sha else {}
    direct = {}
    subdirs = {}
    for p, v in changes.items():
        if "/" in p:
            d, rest = p.split("/", 1)
            subdirs.setdefault(d, {})[rest] = v
        else:
            direct[p] = v

    items = []
    for d, ch in subdirs.items():
        child_base = ents[d][2] if d in ents and ents[d][1] == "tree" else None
        child_new = build_tree(child_base, ch)
        items.append({"path": d, "mode": "040000", "type": "tree", "sha": child_new})

    for name, v in direct.items():
        if v is None:
            items.append({"path": name, "mode": "100644", "type": "blob", "sha": None})
        else:
            mode, blob = v
            items.append({"path": name, "mode": mode, "type": "blob", "sha": upload_blob(blob)})

    body = {"tree": items}
    if base_sha:
        body["base_tree"] = base_sha
    r = api("POST", "/git/trees", body)
    return r["sha"]


def changes_of(commit):
    out = git("diff-tree", "-r", "--raw", "--no-commit-id", "--no-abbrev", commit)
    changes = {}
    for line in out.splitlines():
        meta, path = line.split("\t", 1)
        # 形如 :100644 100644 <old> <new> M —— 第一列带前导冒号
        parts = meta.split()
        dst_mode, dst_sha, status = parts[1], parts[3], parts[4]
        if status.startswith("D"):
            changes[path] = None
        else:
            changes[path] = (dst_mode, dst_sha)
    return changes


def main(revs):
    remote_sha = api("GET", BRANCH_REF.replace("/git/refs", "/git/ref"))["object"]["sha"]
    print("远端 main:", remote_sha)
    for rev in revs:
        info = commit_info(rev)
        local_sha = git("rev-parse", rev).strip()
        parent = info["parents"][0] if info["parents"] else None
        if parent != remote_sha:
            raise SystemExit(f"{local_sha[:7]} 的父是 {parent}，与远端 {remote_sha} 不一致，停止")
        print(f"→ {local_sha[:7]} {info['message'].splitlines()[0]}")

        changes = changes_of(rev)
        base_tree = commit_info(parent)["tree"] if parent else None
        new_tree = build_tree(base_tree, changes)
        if new_tree != info["tree"]:
            print(f"  ! tree 不一致：本地 {info['tree']} 远端 {new_tree}")

        payload = {
            "message": info["message"],
            "tree": new_tree,
            "parents": [remote_sha],
            "author": info["author"],
            "committer": info["committer"],
        }
        r = api("POST", "/git/commits", payload)
        print(f"  远端 commit {r['sha'][:7]} {'(sha 一致)' if r['sha'] == local_sha else '(sha 不同，内容一致)'}")
        remote_sha = r["sha"]
        api("PATCH", BRANCH_REF, {"sha": remote_sha, "force": False})

    print("远端 main 现在:", remote_sha)
    return remote_sha


if __name__ == "__main__":
    main(sys.argv[1:])
