#ifndef IME_RERANK_H
#define IME_RERANK_H

/*
 * ime_rerank.h —— 端侧神经重排器（ONNX）对外接口
 *
 * 模型：msime/pinyin-ime-keystroke-reranker-8M（字级因果 LM，8.2MB uint8 图）。
 * 它不解拼音，只对已产出的候选串按左上下文打分（每字平均对数概率）。
 *
 * 实现集中在 ime_rerank.cpp，依赖 onnxruntime C++ API。常规构建全平台编入
 * （ort 是硬依赖）；`-DDAPENGIME_LITE=1` 的精简构建不编入本实现，改由同文件
 * 内的降级桩提供同名空实现，于是不依赖 ort、重排恒不可用。
 * Linux/安卓/Windows/macOS 的构建脚本都负责备好 ort 头与运行库。
 * iOS 暂未接入（官方无 iOS 预编译产物，等 Mac 上出 xcframework）。
 * 模型文件缺失时 NeuralRerankOpen 返回 nullptr，运行时静默降级。
 *
 * 句柄是不透明指针（NeuralReranker*），core 侧只存 void*，不 include 本类的
 * 任何定义，保持 core 与 onnxruntime 解耦。
 */

#include <string>
#include <vector>

/* 从 dir 读取 lm_step.ort / model.json / vocab.json 并建好推理会话。
   返回不透明句柄；模型缺失或加载失败返回 nullptr（功能静默关闭）。 */
void* NeuralRerankOpen(const char* dir);

/* 释放 NeuralRerankOpen 返回的句柄。传 nullptr 安全。 */
void NeuralRerankClose(void* reranker);

/* 用神经 LM 给 texts 里的每个 UTF-8 候选串在左上下文 context 下打分，
   结果写入 scores（与 texts 一一对应，值为每字平均对数概率）。
   模型不可用或推理失败返回 false，scores 不被修改；成功返回 true。 */
bool NeuralRerankScore(void* reranker, const std::string& context,
                       const std::vector<std::string>& texts,
                       std::vector<float>& scores);

#endif  // IME_RERANK_H