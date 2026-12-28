"""Compare dapengime's PMI-ranked n-best against the 8M neural reranker.

For each test case (pinyin -> gold sentence, optional left context):
  1. dump dapengime's n-best (its final order = PMI + bigram/trigram rerank, by weight);
  2. score the same candidates with the 8M model given the context;
  3. report, side by side: PMI top-1, model top-1, combined top-1, gold rank in each.

Nothing is "claimed" as better — the numbers are laid out so a human can judge.

usage:
  python compare.py --model <dir> --testset <testset.jsonl> --dumper ./dump_nbest \
                    --data <data_dir> [--topk 8] [--threads 1] [--lambdas 0.25 0.5 1.0]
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


def dump_nbest(dumper, data, pys, topk, tmp="/tmp/_nb_inputs.txt"):
    """Run the C++ dumper; return {py: (candidates, weights)} in dapengime (weight) order."""
    Path(tmp).write_text("\n".join(pys) + "\n", encoding="utf-8")
    proc = subprocess.run([dumper, data, tmp, str(topk)], capture_output=True, text=True)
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


def zscore(x):
    x = np.asarray(x, dtype=float)
    s = x.std()
    if s < 1e-9:
        return np.zeros_like(x)
    return (x - x.mean()) / s


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--model", required=True)
    p.add_argument("--testset", required=True)
    p.add_argument("--dumper", required=True)
    p.add_argument("--data", required=True)
    p.add_argument("--topk", type=int, default=8)
    p.add_argument("--threads", type=int, default=1)
    p.add_argument("--lambdas", type=float, nargs="+", default=[0.25, 0.5, 1.0])
    args = p.parse_args()

    cases = load_testset(args.testset)
    rr = Reranker(args.model, args.threads)
    nb = dump_nbest(args.dumper, args.data, [c["py"] for c in cases], args.topk)

    n_reachable = 0
    tally = {"pmi": 0, "model": 0}
    for lam in args.lambdas:
        tally[f"comb{lam}"] = 0
    mrr_sum = {"pmi": 0.0, "model": 0.0}
    for lam in args.lambdas:
        mrr_sum[f"comb{lam}"] = 0.0
    fixes, breaks = [], []

    print(f"{'py':<30} {'gold':<14} {'PMI#1':<14} {'model#1':<14} detail")
    print("-" * 96)
    for c in cases:
        py, gold, ctx = c["py"], c["gold"], c.get("context", "")
        cands, weights = nb.get(py, ([], []))
        if not cands:
            print(f"{py:<30} {gold:<14} {'(no n-best)':<14} {'':<14} SKIPPED (decodes <3 chars or unparseable)")
            continue
        scores = rr.score(ctx, cands)
        pmi_order = list(cands)  # already weight-descending
        model_order = [cands[i] for i in sorted(range(len(cands)), key=lambda i: (-scores[i], i))]
        # combined: z-scored weight + lam * z-scored model score
        zw, zs = zscore(weights), zscore(scores)
        comb_scores = zw + args.lambdas[0] * zs  # placeholder replaced below per lambda
        reachable = gold in cands
        if reachable:
            n_reachable += 1
            pmi_ok = pmi_order[0] == gold
            model_ok = model_order[0] == gold
            tally["pmi"] += pmi_ok
            tally["model"] += model_ok
            mrr_sum["pmi"] += mrr(pmi_order, gold)
            mrr_sum["model"] += mrr(model_order, gold)
            for lam in args.lambdas:
                cs = zw + lam * zs
                comb_order = [cands[i] for i in sorted(range(len(cands)), key=lambda i: (-cs[i], i))]
                tally[f"comb{lam}"] += comb_order[0] == gold
                mrr_sum[f"comb{lam}"] += mrr(comb_order, gold)
            if not pmi_ok and model_ok:
                fixes.append(py)
            if pmi_ok and not model_ok:
                breaks.append(py)
        det = f"gold_rank pmi={pmi_order.index(gold)+1 if reachable else '-'} model={model_order.index(gold)+1 if reachable else '-'}"
        print(f"{py:<30} {gold:<14} {pmi_order[0]:<14} {model_order[0]:<14} {det}")

    print("-" * 96)
    print(f"reachable cases (gold in n-best): {n_reachable}/{len(cases)}")
    if n_reachable:
        print(f"PMI   top-1 {tally['pmi']:>2}/{n_reachable} = {100*tally['pmi']/n_reachable:5.1f}%   MRR={mrr_sum['pmi']/n_reachable:.3f}")
        print(f"MODEL top-1 {tally['model']:>2}/{n_reachable} = {100*tally['model']/n_reachable:5.1f}%   MRR={mrr_sum['model']/n_reachable:.3f}")
        for lam in args.lambdas:
            k = f"comb{lam}"
            print(f"COMB(λ={lam:<4}) top-1 {tally[k]:>2}/{n_reachable} = {100*tally[k]/n_reachable:5.1f}%   MRR={mrr_sum[k]/n_reachable:.3f}")
        print(f"model FIXED (PMI wrong -> model right): {fixes}")
        print(f"model BROKE (PMI right -> model wrong): {breaks}")


if __name__ == "__main__":
    main()
