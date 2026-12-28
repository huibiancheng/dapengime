# -*- coding: utf-8 -*-
"""
生成测试用词库样本（拼音<TAB>词<TAB>词频）
真实项目请替换为开源词库转换结果，格式相同即可。
"""
import sys

SAMPLE = [
    # 单音节
    ("zhong", "中", 100), ("zhong", "种", 80), ("zhong", "重", 70),
    ("zhong", "钟", 50), ("zhong", "终", 30),
    ("wen", "文", 95), ("wen", "问", 70), ("wen", "闻", 40), ("wen", "稳", 30),
    ("zi", "字", 90), ("zi", "子", 85), ("zi", "自", 75), ("zi", "资", 40),
    ("ni", "你", 100), ("ni", "尼", 30), ("ni", "呢", 25),
    ("hao", "好", 100), ("hao", "号", 60), ("hao", "豪", 40),
    # 双音节
    ("zhongwen", "中文", 100), ("zhongwen", "钟文", 20),
    ("zhongguo", "中国", 100), ("zhongguo", "祖国", 10),
    ("ni hao", "你好", 100),
    ("nihao", "你好", 100), ("nihao", "你号", 15),
    ("wenzi", "文字", 95), ("wenzi", "蚊子", 60),
    ("zizhi", "字纸", 40), ("zizhi", "自治", 70), ("zizhi", "资质", 50),
    ("zhongzi", "种子", 80), ("zhongzi", "中子", 40),
    ("haozi", "耗子", 60), ("haozi", "好字", 30),
    # 三音节
    ("zhongwenzi", "中文字", 80),
    ("zhongguoren", "中国人", 90),
    ("nihaoma", "你好吗", 70),
    # 模糊测试用
    ("xiexie", "谢谢", 100),
    ("xiexie", "歇歇", 20),
    ("xie", "谢", 90), ("xie", "鞋", 70), ("xie", "写", 80), ("xie", "邪", 30),
]

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "lexicon.txt"
    with open(out, "w", encoding="utf-8") as f:
        f.write("# 测试词库：拼音\\t词\\t词频\n")
        for py, word, freq in SAMPLE:
            f.write(f"{py}\t{word}\t{freq}\n")
    print(f"已生成 {out}，共 {len(SAMPLE)} 条")

if __name__ == "__main__":
    main()
