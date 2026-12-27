"""Build an objective test set from a real corpus: take genuine sentences, convert
to pinyin with pypinyin, and use the original sentence as the gold answer.

The gold is real corpus text (not hand-judged), so this sidesteps "AI self-verification".
Cases whose pinyin dapengime cannot decode, or whose gold never appears in the n-best,
are simply filtered out by the evaluator — a smaller but valid sample.

usage:
  python gen_corpus_testset.py --corpus <aishell_transcript.txt> --out <testset.jsonl> \
      [--limit 800] [--min-chars 3] [--max-chars 10] [--with-context]
"""

import argparse
import json
import re
from pathlib import Path

from pypinyin import pinyin, Style

CJK = re.compile(r"^[\u4e00-\u9fff]+$")
PY_OK = re.compile(r"^[a-z]+$")


def to_pinyin(text):
    """Full pinyin, no tones, no spaces, v for u-umlaut (matches dapengime)."""
    syl = [s[0] for s in pinyin(text, style=Style.NORMAL)]
    return "".join(syl)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--corpus", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--limit", type=int, default=800)
    p.add_argument("--min-chars", type=int, default=3)
    p.add_argument("--max-chars", type=int, default=10)
    p.add_argument("--with-context", action="store_true", help="use the previous sentence as left context")
    args = p.parse_args()

    seen_py = set()
    cases = []
    prev_sentence = ""
    with open(args.corpus, encoding="utf-8") as f:
        for line in f:
            if len(cases) >= args.limit:
                break
            line = line.strip()
            if not line:
                continue
            toks = line.split()
            # drop the leading speaker/utterance id (BAC009S...) if present
            if toks and re.match(r"^[A-Z]{2,}\d", toks[0]):
                toks = toks[1:]
            sentence = "".join(toks)
            if not (args.min_chars <= len(sentence) <= args.max_chars):
                continue
            if not CJK.match(sentence):
                continue  # punctuation / digits / latin mixed in
            try:
                py = to_pinyin(sentence)
            except Exception:
                continue
            if not (4 <= len(py) <= 32) or not PY_OK.match(py):
                continue
            if py in seen_py:
                continue
            seen_py.add(py)
            ctx = prev_sentence[-30:] if args.with_context else ""
            cases.append({"py": py, "gold": sentence, "context": ctx})
            prev_sentence = sentence

    with open(args.out, "w", encoding="utf-8") as f:
        for c in cases:
            f.write(json.dumps(c, ensure_ascii=False) + "\n")
    print(f"wrote {len(cases)} cases to {args.out} (context={'prev-sentence' if args.with_context else 'none'})")


if __name__ == "__main__":
    main()
