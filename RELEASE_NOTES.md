# 大鹏输入法 v0.1.0

纯本地、无云端的中文拼音输入法：95 万词条 / 64.4 万拼音键，全拼、简拼、混拼、多音字、整句组句、模糊容错、表情输入，BSD-3-Clause 开源。

## 本次发布内容

- Linux：IBus 引擎，`dapeng-ime_0.1.0_amd64.deb`（amd64）
- 校验和：`SHA256SUMS`

Windows TSF 与 Android 构建将在后续版本提供。

## 功能亮点

- 全拼 / 简拼 / 混拼，词优先于字
- 571 个多音字全读音，词级读音（`chongqing` → 重庆）
- 整句组句，一次空格上屏（约 1.6 ms）
- 模糊容错：编辑距离 1→2 找回整词（`beijng` → 北京）
- 表情检索：英文冒号进入，拼音/英文关键词匹配（`:weixiao` → ☺️）
- 用户词频本地学习、自动成词、分层排序 + bigram 上下文
- 完全离线：无账号、无云同步、无遥测

## 安装（Linux）

```bash
sudo apt install ./dapeng-ime_0.1.0_amd64.deb
ibus-daemon -drx
ibus engine dapeng
```

需要开机自动启用时，参考 `platforms/linux/ibus/README.md` 配置 IBus 环境变量与自启。

## 已知限制

- 本次仅提供 Linux 构建；
- 整句准确率仍在持续优化，欢迎提交错例 Issue；
- 仅通过 IBus 使用，不支持 XIM；
- 仅支持拼音，不含双拼、手写、语音。
