"""Validate the confidence-gated neural rerank on the aishell testset, using
the C++ verify_rerank scorer (identical to the integrated reranker) — no
Python onnxruntime needed.

Pipeline:
  1. read testset (py, gold, context);
  2. dump PMI n-best per py via ./dump_nbest;
  3. build a pool TSV (row-id, context, candidates...) and score it with
     ./verify_rerank (C++, same NeuralRerankScore the IME uses);
  4. apply the confidence gate at several thresholds and report top-1/MRR.

usage:
  python3 gate_compare_cpp.py --testset testset_corpus_ctx.jsonl \
      --dumper ./dump_nbest --scorer ./verify_rerank \
      --model ../models/reranker-8m --data ../data --topk 8
"""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path


def load_testset(path):
    cases = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                cases.append(json.loads(line))
    return cases


def dump_nbest(dumper, data, pys, topk):
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False,
                                     encoding="utf-8") as tf:
        tf.write("\n".join(pys) + "\n")
        inp = tf.name
    proc = subprocess.run([dumper, data, inp, str(topk)],
                          capture_output=True, text=True)
    Path(inp).unlink(missing_ok=True)
    if proc.returncode != 0:
        raise RuntimeError(f"dumper failed: {proc.stderr[:300]}")
    out = {}
    for line in proc.stdout.splitlines():
        line = line.strip()
        if line:
            d = json.loads(line)
            out[d["py"]] = d["candidates"]
    return out


def score_pool(scorer, model, rows):
    """rows: list of (row_id, context, [cands]). Returns {row_id: [scores]}."""
    with tempfile.NamedTemporaryFile("w", suffix=".tsv", delete=False,
                                     encoding="utf-8") as tf:
        for rid, ctx, cands in rows:
            tf.write(f"{rid}\t{ctx}\t" + "\t".join(cands) + "\n")
        pool = tf.name
    proc = subprocess.run([scorer, model, pool], capture_output=True, text=True)
    Path(pool).unlink(missing_ok=True)
    if proc.returncode != 0:
        raise RuntimeError(f"scorer failed: {proc.stderr[:300]}")
    out = {}
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2:
            out[parts[0]] = [float(x) for x in parts[1:]]
    return out


def mrr(order, gold):
    for i, c in enumerate(order):
        if c == gold:
            return 1.0 / (i + 1)
    return 0.0


def gated_order(cands, scores, thresh):
    if len(cands) < 2:
        return list(cands)
    srt = sorted(range(len(cands)), key=lambda i: -scores[i])
    margin = scores[srt[0]] - scores[srt[1]]
    if margin < thresh:
        return list(cands)
    return [cands[i] for i in srt]


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--testset", required=True)
    p.add_argument("--dumper", required=True)
    p.add_argument("--scorer", required=True)
    p.add_argument("--model", required=True)
    p.add_argument("--data", required=True)
    p.add_argument("--topk", type=int, default=8)
    p.add_argument("--show-breaks", type=float, default=None,
                   help="print cases broken at this gate threshold (margin, "
                        "gold, PMI#1, model#1) to inspect their nature")
    args = p.parse_args()

    cases = load_testset(args.testset)
    nb = dump_nbest(args.dumper, args.data, [c["py"] for c in cases], args.topk)

    # build pool rows (skip cases with no n-best)
    rows, meta = [], []
    for i, c in enumerate(cases):
        cands = nb.get(c["py"], [])
        if not cands:
            continue
        rid = str(i)
        rows.append((rid, c.get("context", ""), cands))
        meta.append((rid, c["gold"], cands))

    scores = score_pool(args.scorer, args.model, rows)

    thresholds = [0.0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.75, 1e9]
    n_reach = 0
    top1 = {t: 0 for t in thresholds}
    mrr_sum = {t: 0.0 for t in thresholds}
    fixes = {t: 0 for t in thresholds}
    breaks = {t: 0 for t in thresholds}
    break_detail = []   # for --show-breaks

    for rid, gold, cands in meta:
        sc = scores.get(rid)
        if not sc or len(sc) != len(cands):
            continue
        if gold not in cands:
            continue
        n_reach += 1
        pmi_ok = cands[0] == gold
        srt = sorted(range(len(cands)), key=lambda i: -sc[i])
        margin = sc[srt[0]] - sc[srt[1]] if len(cands) >= 2 else 999.0
        model_top = cands[srt[0]]
        for t in thresholds:
            order = gated_order(cands, sc, t)
            ok = order[0] == gold
            top1[t] += ok
            mrr_sum[t] += mrr(order, gold)
            if t < 1e8:
                if not pmi_ok and ok:
                    fixes[t] += 1
                if pmi_ok and not ok:
                    breaks[t] += 1
        # record breaks at the requested show-breaks threshold
        if args.show_breaks is not None:
            order = gated_order(cands, sc, args.show_breaks)
            ok = order[0] == gold
            if pmi_ok and not ok:
                break_detail.append((margin, gold, cands[0], model_top))

    print(f"reachable cases (gold in n-best): {n_reach}/{len(cases)}")
    print(f"{'gate':>8}  {'top-1':>16}  {'MRR':>7}  fixes/breaks vs PMI")
    print("-" * 72)
    for t in thresholds:
        label = "PMI-only" if t >= 1e8 else f"{t:.2f}"
        acc = 100 * top1[t] / n_reach if n_reach else 0.0
        m = mrr_sum[t] / n_reach if n_reach else 0.0
        extra = f"+{fixes[t]}/-{breaks[t]}" if t < 1e8 else ""
        print(f"{label:>8}  {top1[t]:>5}/{n_reach} = {acc:5.1f}%  {m:7.3f}  {extra}")

    if args.show_breaks is not None:
        print(f"\n--- breaks at gate={args.show_breaks} "
              f"(PMI right -> gated wrong), sorted by margin ---")
        for margin, gold, pmi_top, model_top in sorted(break_detail):
            print(f"  margin={margin:6.3f}  gold={gold:<12} "
                  f"PMI#1={pmi_top:<12} gated#1={model_top:<12}")


if __name__ == "__main__":
    main()