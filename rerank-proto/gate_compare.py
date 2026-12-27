"""Validate the confidence-gated neural rerank on the aishell testset.

For each case: dump dapengime's PMI n-best (ime_query_sentence order), score
the candidates with the 8M model given the left context, then apply the
confidence gate — if the model's top-1 minus top-2 margin is below a
threshold, keep the PMI order (model is "not sure"); otherwise reorder by
model score. Sweep several thresholds and report top-1 / MRR for each, plus
the pure-PMI and pure-model baselines, so we can pick kRerankConfidence.

usage:
  python gate_compare.py --model <dir> --testset <testset.jsonl> \
      --dumper ./dump_nbest --data <data_dir> [--topk 8]
"""

import argparse
import json
import subprocess
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from neural_rerank import Reranker


def load_testset(path):
    cases = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                cases.append(json.loads(line))
    return cases


def dump_nbest(dumper, data, pys, topk, tmp="/tmp/_gate_inputs.txt"):
    Path(tmp).write_text("\n".join(pys) + "\n", encoding="utf-8")
    proc = subprocess.run([dumper, data, tmp, str(topk)],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"dumper failed: {proc.stderr[:300]}")
    out = {}
    for line in proc.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        d = json.loads(line)
        out[d["py"]] = (d["candidates"], d["weights"])
    return out


def mrr(order, gold):
    for i, c in enumerate(order):
        if c == gold:
            return 1.0 / (i + 1)
    return 0.0


def gated_order(cands, scores, thresh):
    """Confidence gate: keep PMI order unless model top1-top2 margin >= thresh."""
    if len(cands) < 2:
        return list(cands)
    srt = sorted(range(len(cands)), key=lambda i: -scores[i])
    margin = scores[srt[0]] - scores[srt[1]]
    if margin < thresh:
        return list(cands)          # model not sure -> PMI order
    return [cands[i] for i in srt]  # model sure -> model order


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--model", required=True)
    p.add_argument("--testset", required=True)
    p.add_argument("--dumper", required=True)
    p.add_argument("--data", required=True)
    p.add_argument("--topk", type=int, default=8)
    p.add_argument("--threads", type=int, default=1)
    args = p.parse_args()

    cases = load_testset(args.testset)
    rr = Reranker(args.model, args.threads)
    nb = dump_nbest(args.dumper, args.data, [c["py"] for c in cases], args.topk)

    thresholds = [0.0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.75, 1e9]
    n_reach = 0
    top1 = {t: 0 for t in thresholds}
    mrr_sum = {t: 0.0 for t in thresholds}
    fixes = {t: [] for t in thresholds}   # PMI wrong -> gated right
    breaks = {t: [] for t in thresholds}  # PMI right -> gated wrong

    for c in cases:
        py, gold, ctx = c["py"], c["gold"], c.get("context", "")
        cands, _ = nb.get(py, ([], []))
        if not cands:
            continue
        scores = rr.score(ctx, cands)
        reachable = gold in cands
        if not reachable:
            continue
        n_reach += 1
        pmi_ok = cands[0] == gold
        for t in thresholds:
            order = gated_order(cands, scores, t)
            ok = order[0] == gold
            top1[t] += ok
            mrr_sum[t] += mrr(order, gold)
            if t != 1e9:  # skip fix/break tracking for the pure-PMI baseline
                if not pmi_ok and ok:
                    fixes[t].append(py)
                if pmi_ok and not ok:
                    breaks[t].append(py)

    print(f"reachable cases (gold in n-best): {n_reach}/{len(cases)}")
    print(f"{'gate':>8}  {'top-1':>14}  {'MRR':>7}  fixes/breaks vs PMI")
    print("-" * 72)
    for t in thresholds:
        label = "PMI-only" if t >= 1e8 else f"{t:.2f}"
        acc = 100 * top1[t] / n_reach if n_reach else 0.0
        m = mrr_sum[t] / n_reach if n_reach else 0.0
        extra = ""
        if t < 1e8:
            extra = f"+{len(fixes[t])}/-{len(breaks[t])}"
        print(f"{label:>8}  {top1[t]:>4}/{n_reach} = {acc:5.1f}%  {m:7.3f}  {extra}")


if __name__ == "__main__":
    main()