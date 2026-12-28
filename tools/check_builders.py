# -*- coding: utf-8 -*-
"""双构建器一致性检查：tools/build_dict_v2.py（Python）与 tools/build_dict.cpp（C++）。

两个构建器对同一份词库必须产出逐字节一致的 base.fst / keys.bin / candidates.bin，
否则线上数据到底由哪条流水线生成就无法审计。本脚本：

  1) 生成一份内置的边界词库（覆盖历史踩过的两类分歧）：
     - 舍入模式：freq*32 落在 .5 边界时，C++ 用 floor(x+0.5)（四舍五入），
       Python 旧实现用 round()（银行家舍入，0.5→0、2.5→2 …），两边会差 1；
     - float32 vs float64：词频先转 float32 再比较/排序，否则权重相等的
       判定与排序结果会和 C++ 端（全程 float32）不一致。
  2) 分别用两个构建器产出三个文件，逐字节比对。
  3) 可选 --real <lexicon.txt>：对真实词库（如 data/lexicon.txt）做同样比对，
     真实数据量大，还会覆盖高频前缀索引的一致性。

用法:
    python tools/check_builders.py                      # 内置边界词库（秒级）
    python tools/check_builders.py --real data/lexicon.txt
退出码 0 = 两个构建器输出完全一致；1 = 有文件不一致或构建失败。
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# (拼音, 词, 词频) —— 边界用例，词频列保持字符串原样写入词库文件
BOUNDARY_LEXICON = [
    # freq*32 == 0.5 / 34.5 / 66.5 / 128.5：C++ floor(x+0.5) 进位，
    # Python round() 银行家舍入（0.5→0、34.5→34、66.5→66、128.5→128）→ 旧实现差 1
    ("ya", "押", "0.015625"),
    ("shao", "勺", "1.078125"),
    ("liu", "六", "2.078125"),
    ("ba", "八", "4.015625"),
    # f64 下 1.0000002 > 1.0000001（甲在前），f32 下两者同为 1.0（按词序：乙在前）
    ("shua", "甲", "1.0000002"),
    ("shua", "乙", "1.0000001"),
    # 常规多词同音组：验证降序 + 同权按词升序
    ("zhong", "中", "100"),
    ("zhong", "种", "95"),
    ("zhong", "终", "95"),
    ("zhong", "忠", "100"),
    ("zhongwen", "中文", "90"),
    ("zhongguo", "中国", "200"),
    ("ni", "你", "150"),
    ("hao", "好", "140"),
    # 解析规则对齐用例：缺词频列→1.0；非数字→1.0；<=0→1.0；# 开头→跳过
    ("ce", "测", ""),
    ("cuo", "错", "abc"),
    ("fu", "负", "-5"),
    ("#zhe", "注释行应被跳过", "10"),
]

FILES = ["base.fst", "keys.bin", "candidates.bin"]


def sha256_of(path):
    import hashlib
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def write_lexicon(path, entries):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for py, word, freq in entries:
            if freq == "":
                f.write("%s\t%s\n" % (py, word))
            else:
                f.write("%s\t%s\t%s\n" % (py, word, freq))


def run(cmd, cwd=None):
    # 构建器会打印中文统计，直接继承 stdout/stderr，避免 Windows 控制台编码问题
    print("+ " + " ".join('"%s"' % c if (" " in c or "\\" in c) else c for c in cmd))
    r = subprocess.run(cmd, cwd=cwd)
    if r.returncode != 0:
        print("[FAIL] 命令失败（exit %d）: %s" % (r.returncode, cmd[0]))
        sys.exit(1)


def build_python(lex, outdir):
    py_dir = os.path.join(outdir, "py")
    os.makedirs(py_dir, exist_ok=True)
    run([sys.executable, os.path.join(HERE, "build_dict_v2.py"), lex,
         os.path.join(py_dir, "base.fst"),
         os.path.join(py_dir, "candidates.bin"),
         os.path.join(py_dir, "keys.bin")])
    return py_dir


def build_cpp(lex, outdir):
    cpp_dir = os.path.join(outdir, "cpp")
    os.makedirs(cpp_dir, exist_ok=True)
    exe = os.path.join(outdir, "build_dict.exe")
    run(["g++", "-std=c++17", "-O2",
         "-I", os.path.join(ROOT, "core", "include"),
         os.path.join(HERE, "build_dict.cpp"),
         os.path.join(ROOT, "core", "src", "ime_fst.cpp"),
         "-o", exe])
    # 注意 C++ 版参数顺序：lexicon base.fst keys.bin candidates.bin
    run([exe, lex,
         os.path.join(cpp_dir, "base.fst"),
         os.path.join(cpp_dir, "keys.bin"),
         os.path.join(cpp_dir, "candidates.bin")])
    return cpp_dir


def compare(py_dir, cpp_dir):
    ok = True
    for name in FILES:
        p, c = os.path.join(py_dir, name), os.path.join(cpp_dir, name)
        ps, cs = os.path.getsize(p), os.path.getsize(c)
        ph, ch = sha256_of(p), sha256_of(c)
        if ps == cs and ph == ch:
            print("[OK]   %-16s %10d 字节  sha256=%s…" % (name, ps, ph[:12]))
        else:
            ok = False
            detail = ""
            if ps == cs:
                with open(p, "rb") as f1, open(c, "rb") as f2:
                    i = 0
                    while i < ps and f1.read(1) == f2.read(1):
                        i += 1
                detail = "首个差异字节偏移 %d（共 %d 字节）" % (i, ps)
            else:
                detail = "大小不同：Python %d vs C++ %d" % (ps, cs)
            print("[FAIL] %-16s %s" % (name, detail))
    return ok


def main():
    args = sys.argv[1:]
    real = None
    if args and args[0] == "--real":
        if len(args) < 2:
            print("用法: python tools/check_builders.py [--real <lexicon.txt>]")
            return 1
        real = args[1]
        if not os.path.isfile(real):
            print("[FAIL] 找不到词库文件: %s" % real)
            return 1

    outdir = os.path.join(ROOT, "build", "check_builders")
    os.makedirs(outdir, exist_ok=True)

    if real:
        lex = real
        print("== 真实词库模式: %s ==" % lex)
    else:
        lex = os.path.join(outdir, "lexicon.txt")
        write_lexicon(lex, BOUNDARY_LEXICON)
        print("== 内置边界词库模式: %s（%d 条）==" % (lex, len(BOUNDARY_LEXICON)))

    py_dir = build_python(lex, outdir)
    cpp_dir = build_cpp(lex, outdir)
    if not compare(py_dir, cpp_dir):
        print("结论: 两个构建器输出不一致 —— 检查 quant_weight / 词频精度 / 排序规则")
        return 1
    print("结论: 两个构建器输出逐字节一致")
    return 0


if __name__ == "__main__":
    sys.exit(main())