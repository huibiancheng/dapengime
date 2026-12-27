import json
# real n-best from dump_nbest
nb = [json.loads(l) for l in open("val_nbest.jsonl")]
pool = []
# map a context for a few; leave others empty
ctx_for = {
    "dianshiji": "",
    "aodifayanren": "",
    "shangweiquxiaoxiangou": "尚未取消",
}
for r in nb:
    pool.append({"id": r["py"], "context": ctx_for.get(r["py"], ""), "candidates": r["candidates"]})
# hand-crafted edge cases
pool.append({"id": "edge_single", "context": "", "candidates": ["好", "好"]})
pool.append({"id": "edge_unk", "context": "测试", "candidates": ["输入法", "输入法"]})
pool.append({"id": "edge_long", "context": "今天天气", "candidates": ["真的很好", "真的很好啊", "真"]})
pool.append({"id": "edge_punct", "context": "你好，", "candidates": ["世界", "世届"]})
with open("val_pool.jsonl", "w") as f:
    for p in pool:
        f.write(json.dumps(p, ensure_ascii=False) + "\n")
print("pool size", len(pool))
