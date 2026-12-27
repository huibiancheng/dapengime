"""Standalone reranker for the msime/pinyin-ime-keystroke-reranker-8M ONNX model.

Self-contained: only needs numpy + onnxruntime (no torch). The input-construction
functions (context_inputs / step_inputs) are extracted verbatim from the reference
implementation (metasequoiaime/chinese-ime-lm, neural/choice/model.py) which keeps
them as pure Python; the scoring loop mirrors neural/choice/score_ort.py.

The model is a character-level causal LM that scores a *candidate list* given a left
*context*. It does NOT decode pinyin. Score = mean per-character log-probability;
the pick is the highest score, first on a tie.

usage:
  # score a pool file and report hits (validates the wiring):
  python neural_rerank.py score --model <dir> --pool <pool.jsonl> --out <picks.jsonl> [--threads 1]

  # score one case inline (smoke test):
  python neural_rerank.py one --model <dir> --context "今天中午" --candidates "我们去北京" "我们去背景" "我去北京"
"""

import argparse
import json
import sys
from pathlib import Path

import numpy as np

PAD, UNK, END = 0, 1, 2
NAMES = ["cache_k", "cache_v", "cache_h", "cache_z", "nodes", "positions", "visible", "candidates", "steps", "lengths"]
OUTPUTS = ["scores", "next_k", "next_v", "next_h", "next_z"]

CONTEXT_STEP = 16
CANDIDATE_ROOM = 16


# ---- input construction (pure python, from reference neural/choice/model.py) ----

def context_inputs(context):
    """Encode a committed context (char ids opened with BOS) into an empty cache.
    Returns (nodes, positions, visible, candidates, steps, lengths)."""
    n = len(context)
    return (
        list(context),
        list(range(n)),
        [[j <= i for j in range(n)] for i in range(n)],
        [[context[0]]],
        [[0]],
        [1],
    )


def step_inputs(n_context, bodies, cached):
    """Inputs of lm_step for one keystroke. bodies = candidates as lists of char ids;
    cached = candidate prefixes already in the cache (tuples), in cache order.
    Returns (nodes, positions, visible, steps, every)."""
    index = {p: n_context + i for i, p in enumerate(cached)}
    fresh = []
    for body in bodies:
        for t in range(1, len(body)):
            prefix = tuple(body[:t])
            if prefix not in index:
                index[prefix] = n_context + len(cached) + len(fresh)
                fresh.append(prefix)
    every = list(cached) + fresh
    nodes = [p[-1] for p in fresh]
    positions = [n_context + len(p) - 1 for p in fresh]
    visible = [[True] * n_context + [len(q) <= len(p) and p[: len(q)] == q for q in every] for p in fresh]
    width = max(map(len, bodies))
    steps = [
        [(n_context - 1 if t == 0 else index[tuple(body[:t])]) if t < len(body) else 0 for t in range(width)]
        for body in bodies
    ]
    return nodes, positions, visible, steps, every


def padded(bodies):
    width = max(len(b) for b in bodies)
    out = np.zeros((len(bodies), width), np.int64)
    for i, b in enumerate(bodies):
        out[i, : len(b)] = b
    return out


def context_feed(context):
    nodes, positions, visible, candidates, steps, lengths = context_inputs(context)
    return {
        "nodes": np.array(nodes, np.int64),
        "positions": np.array(positions, np.int64),
        "visible": np.array(visible, bool),
        "candidates": np.array(candidates, np.int64),
        "steps": np.array(steps, np.int64),
        "lengths": np.array(lengths, np.int64),
    }


def keystroke_feed(n_context, bodies, cached):
    nodes, positions, visible, steps, every = step_inputs(n_context, bodies, cached)
    feed = {
        "nodes": np.array(nodes, np.int64),
        "positions": np.array(positions, np.int64),
        "visible": np.array(visible, bool).reshape(len(nodes), n_context + len(every)),
        "candidates": padded(bodies),
        "steps": np.array(steps, np.int64),
        "lengths": np.array([len(b) for b in bodies], np.int64),
    }
    return feed, every


def rerank_context(context, window, longest):
    """MSIME's rerank_context: tail of committed text a `window`-char-context reranker
    reads beside a `longest`-char candidate."""
    room = max(0, window - (longest + 1))
    keep = room // CONTEXT_STEP * CONTEXT_STEP
    if len(context) <= room:
        return context
    return context[len(context) - keep :]


# ---- model wrapper ----

class Reranker:
    def __init__(self, model_dir, threads=1):
        import onnxruntime as ort

        model = Path(model_dir)
        info = json.loads((model / "model.json").read_text(encoding="utf-8"))
        tokens = json.loads((model / "vocab.json").read_text(encoding="utf-8"))["tokens"]
        self.ids = {t: i for i, t in enumerate(tokens) if len(t) == 1}
        self.chars = info["context_chars"]
        self.bos = info["bos"]
        self.unk = info["unk"]
        self.layers = info["layers"]
        self.heads = info["heads"]
        self.head_dim = info["head_dim"]
        self.width = info["width"]

        options = ort.SessionOptions()
        options.intra_op_num_threads = threads
        self.session = ort.InferenceSession(str(model / "lm_step.ort"), options)
        self.empty = {
            "cache_k": np.zeros((self.layers, self.heads, 0, self.head_dim), np.float32),
            "cache_v": np.zeros((self.layers, self.heads, 0, self.head_dim), np.float32),
            "cache_h": np.zeros((0, self.width), np.float32),
            "cache_z": np.zeros((0,), np.float32),
        }

    def encode(self, text):
        return [self.ids.get(c, self.unk) for c in text]

    def score(self, context_text, candidates):
        """Return list of mean-per-char log-probs, one per candidate string."""
        if not candidates:
            return []
        longest = max(len(c) for c in candidates)
        text = rerank_context(context_text, self.chars + CANDIDATE_ROOM, longest)[-self.chars :]
        context = [self.bos, *self.encode(text)]
        result = self.session.run(None, self.empty | context_feed(context))
        cache = dict(zip(NAMES[:4], result[1:], strict=True))
        feed, _ = keystroke_feed(len(context), [self.encode(c) for c in candidates], [])
        scores = [float(s) for s in self.session.run(None, cache | feed)[0]]
        return scores

    def pick(self, context_text, candidates):
        """Index of the highest-scoring candidate (first on tie), or None if empty."""
        if not candidates:
            return None
        scores = self.score(context_text, candidates)
        return max(range(len(scores)), key=lambda i: (scores[i], -i)), scores


# ---- CLI ----

def cmd_score(args):
    rr = Reranker(args.model, args.threads)
    hits = {True: [0, 0], False: [0, 0]}
    with open(args.pool, encoding="utf-8") as handle, open(args.out, "w", encoding="utf-8") as out:
        for line in handle:
            case = json.loads(line)
            idx, scores = rr.pick(case.get("context", ""), case["candidates"])
            out.write(json.dumps({"id": case["id"], "pick": idx, "scores": scores}) + "\n")
            tally = hits[bool(case.get("context"))]
            tally[0] += case["candidates"][idx] == case["gold"]
            tally[1] += 1
    for has, (h, n) in hits.items():
        if n:
            print(f"{'context' if has else 'none'}: {h}/{n} = {100 * h / n:.1f}%")


def cmd_one(args):
    rr = Reranker(args.model, args.threads)
    idx, scores = rr.pick(args.context, args.candidates)
    print(f"context={args.context!r}")
    for i, (c, s) in enumerate(zip(args.candidates, scores)):
        mark = " <-- pick" if i == idx else ""
        print(f"  [{i}] {s:+.4f}  {c}{mark}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("score", help="score a pool.jsonl and report hits")
    s.add_argument("--model", required=True)
    s.add_argument("--pool", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--threads", type=int, default=1)
    s.set_defaults(func=cmd_score)

    o = sub.add_parser("one", help="score one inline case")
    o.add_argument("--model", required=True)
    o.add_argument("--context", default="")
    o.add_argument("--candidates", nargs="+", required=True)
    o.add_argument("--threads", type=int, default=1)
    o.set_defaults(func=cmd_one)

    args = p.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
