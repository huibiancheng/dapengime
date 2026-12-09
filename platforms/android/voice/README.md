# Android 语音模型（按需下载，不进 APK）

这个目录存放端侧语音识别模型源文件，**不会被打进 APK**：

| 文件 | 大小 | 说明 |
| --- | --- | --- |
| `encoder-epoch-99-avg-1.int8.onnx` | 20.6 MB | zipformer 编码器（int8） |
| `decoder-epoch-99-avg-1.onnx` | 7.2 MB | 解码器 |
| `joiner-epoch-99-avg-1.int8.onnx` | 1.7 MB | joiner（int8） |
| `tokens.txt` | 48 KB | 词表 |

获取方式（约 30MB，默认走国内镜像）：

```bash
tools/fetch_sherpa.sh
```

打包成可下载的语音包（生成 zip + manifest 校验清单）：

```bash
packaging/android/build-voice-pack.sh
```

生成的 `dapeng-voice-zh.zip` 上传到 GitHub Release（tag `voice`），
App 端 `VoicePack` 首次长按空格时下载、校验、解压到 `filesDir/voice/`。
模型文件本身不进 git，只有本说明文件入库。
