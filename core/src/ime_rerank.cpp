/*
 * ime_rerank.cpp —— 端侧神经重排器的 ONNX 实现（仅 Linux/构建侧链接）
 *
 * 忠实复刻参考实现 metasequoiaime/chinese-ime-lm 的 neural/choice/{model.py,
 * score_ort.py}（纯 Python 的 context_inputs / step_inputs 输入构造 + 打分循环），
 * 只用 onnxruntime C++ API，不依赖 torch。桌面原型 rerank-proto/neural_rerank.py
 * 是同一套逻辑的 Python 版，本文件与它逐位对齐（见 rerank-proto 校验脚本）。
 *
 * 模型是字级因果 LM：给一段左上下文 + 一组候选串，输出每个候选的
 * 「每字平均对数概率」。它不解拼音，只重排引擎已产出的候选。
 *
 * lm_step 的调用约定（与模型图一致）：
 *   输入 cache_k/cache_v [layers,heads,M,head_dim]、cache_h [M,width]、
 *        cache_z [M]、nodes/positions int64 [N]、visible bool [N,M+N]、
 *        candidates int64 [B,Lb]、steps int64 [B,Lb]、lengths int64 [B]
 *   输出 scores [B] + next_k/next_v/next_h/next_z（追加新节点的缓存）
 *
 * 打分分两步（与 score_ort.py 相同）：
 *   1) 上下文预热：空缓存 + 上文节点跑一次，得到 cache（next_*）。
 *   2) 候选打分：把 cache + 候选的 fresh 前缀节点跑一次，取 scores。
 *
 * 性能：step1 的 KV 输出按「最终上下文 token 序列」缓存（见 Score() 内
 * ctx_cache_*），同句连续按键上下文不变时命中、跳过 step1 前向；上下文
 * 变化（上屏新词/窗口裁剪移动）时 key 不匹配自动重算，分数与逐步重跑
 * 完全一致（step2 输入逐位相同）。
 */

#include "ime_rerank.h"
#include "ime_build.h"

#if DAPENGIME_HAVE_RERANK

#include <onnxruntime/onnxruntime_cxx_api.h>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

/* 模型路径类型：Windows 上 ORTCHAR_T 是 wchar_t（UTF-16），其它平台是 char。
   输入是 UTF-8 的 std::string，Windows 侧转成宽字符再喂给 Ort::Session。 */
#if defined(_WIN32)
std::wstring OrtModelPath(const std::string& utf8) {
    if (utf8.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &w[0], n);
    if (!w.empty() && w.back() == L'\0') w.pop_back();
    return w;
}
#else
std::string OrtModelPath(const std::string& path) { return path; }
#endif

constexpr int64_t kContextStep = 16;
constexpr int64_t kCandidateRoom = 16;

/* ------------------------------------------------------------------ */
/* 极简 JSON 解析（只够用 model.json / vocab.json，不引第三方库）      */
/* ------------------------------------------------------------------ */

/* 从 *p（指向开引号）解析一个 JSON 字符串，*p 前进到闭引号之后。
   处理 \" \\ \/ \b \f \n \r \t 与 \uXXXX（含 UTF-16 代理对）。
   输出为 UTF-8。失败返回 false。 */
bool ParseJsonString(const std::string& s, size_t* p, std::string* out) {
    if (*p >= s.size() || s[*p] != '"') return false;
    ++(*p);
    std::string utf8;
    while (*p < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[*p]);
        if (c == '"') { ++(*p); *out = utf8; return true; }
        if (c == '\\') {
            ++(*p);
            if (*p >= s.size()) return false;
            char e = s[*p];
            ++(*p);
            uint32_t cp = 0;
            switch (e) {
                case '"': utf8 += '"'; break;
                case '\\': utf8 += '\\'; break;
                case '/': utf8 += '/'; break;
                case 'b': utf8 += '\b'; break;
                case 'f': utf8 += '\f'; break;
                case 'n': utf8 += '\n'; break;
                case 'r': utf8 += '\r'; break;
                case 't': utf8 += '\t'; break;
                case 'u': {
                    if (*p + 4 > s.size()) return false;
                    cp = static_cast<uint32_t>(strtol(s.substr(*p, 4).c_str(), nullptr, 16));
                    *p += 4;
                    /* UTF-16 代理对 */
                    if (cp >= 0xD800 && cp <= 0xDBFF && *p + 6 <= s.size() &&
                        s[*p] == '\\' && s[*p + 1] == 'u') {
                        uint32_t lo = static_cast<uint32_t>(
                            strtol(s.substr(*p + 2, 4).c_str(), nullptr, 16));
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            *p += 6;
                        }
                    }
                    /* codepoint -> UTF-8 */
                    if (cp < 0x80) {
                        utf8 += static_cast<char>(cp);
                    } else if (cp < 0x800) {
                        utf8 += static_cast<char>(0xC0 | (cp >> 6));
                        utf8 += static_cast<char>(0x80 | (cp & 0x3F));
                    } else if (cp < 0x10000) {
                        utf8 += static_cast<char>(0xE0 | (cp >> 12));
                        utf8 += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        utf8 += static_cast<char>(0x80 | (cp & 0x3F));
                    } else {
                        utf8 += static_cast<char>(0xF0 | (cp >> 18));
                        utf8 += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                        utf8 += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        utf8 += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                    break;
                }
                default: return false;
            }
            continue;
        }
        utf8 += static_cast<char>(c);
        ++(*p);
    }
    return false;  /* 未闭合 */
}

/* 在扁平 JSON 对象里找 "key": <整数>。找不到返回 false。 */
bool ParseJsonInt(const std::string& s, const char* key, int64_t* out) {
    const std::string pat = std::string("\"") + key + "\"";
    size_t pos = s.find(pat);
    if (pos == std::string::npos) return false;
    pos += pat.size();
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == ':')) ++pos;
    char* end = nullptr;
    const long long v = strtoll(s.c_str() + pos, &end, 10);
    if (end == s.c_str() + pos) return false;
    *out = static_cast<int64_t>(v);
    return true;
}

std::string ReadFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

/* ------------------------------------------------------------------ */
/* UTF-8 <-> 码点                                                       */
/* ------------------------------------------------------------------ */

void Utf8Decode(const std::string& s, std::vector<uint32_t>* out) {
    out->clear();
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp;
        int extra;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { ++i; continue; }  /* 非法字节，跳过 */
        if (i + static_cast<size_t>(extra) < n) {
            ++i;
            for (int k = 0; k < extra; ++k) {
                cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
                ++i;
            }
            out->push_back(cp);
        } else {
            out->push_back(c);  /* 截断：收一个字节，避免丢字 */
            ++i;
        }
    }
}

/* 把 ORT float 张量的数据拷进成员缓冲并记录形状（供下次缓存命中重建输入）。
   step2 会 move 消费 step1 的输出张量，想跨调用复用必须先落一份拷贝。 */
void CopyFloatTensor(const Ort::Value& v, std::vector<float>* buf,
                     std::vector<int64_t>* shape) {
    const auto* p = v.GetTensorData<float>();
    const size_t n = v.GetTensorTypeAndShapeInfo().GetElementCount();
    buf->assign(p, p + n);
    shape->clear();
    for (auto d : v.GetTensorTypeAndShapeInfo().GetShape())
        shape->push_back(d);
}

/* ------------------------------------------------------------------ */
/* 重排器                                                               */
/* ------------------------------------------------------------------ */

class NeuralReranker {
public:
    static NeuralReranker* Load(const std::string& dir) {
        const std::string ort_path = dir + "/lm_step.ort";
        const auto ort_model_path = OrtModelPath(ort_path);
        const std::string info = ReadFile(dir + "/model.json");
        const std::string vocab = ReadFile(dir + "/vocab.json");
        if (info.empty() || vocab.empty()) return nullptr;

        NeuralReranker* rr = new (std::nothrow) NeuralReranker();
        if (!rr) return nullptr;

        /* 解析放进 lambda，失败就 return false，避免 goto 跨越变量初始化 */
        const bool ok = [&]() -> bool {
            int64_t v;
            if (!ParseJsonInt(info, "context_chars", &v)) return false;
            rr->context_chars_ = v;
            if (!ParseJsonInt(info, "bos", &v)) return false;
            rr->bos_ = v;
            if (!ParseJsonInt(info, "unk", &v)) return false;
            rr->unk_ = v;
            if (!ParseJsonInt(info, "layers", &v)) return false;
            rr->layers_ = v;
            if (!ParseJsonInt(info, "heads", &v)) return false;
            rr->heads_ = v;
            if (!ParseJsonInt(info, "head_dim", &v)) return false;
            rr->head_dim_ = v;
            if (!ParseJsonInt(info, "width", &v)) return false;
            rr->width_ = v;

            /* vocab：tokens 数组，单码点 token 记 码点->下标（下标即模型 id）。 */
            size_t pos = vocab.find("\"tokens\"");
            if (pos == std::string::npos) return false;
            pos = vocab.find('[', pos);
            if (pos == std::string::npos) return false;
            ++pos;
            int64_t idx = 0;
            while (pos < vocab.size()) {
                while (pos < vocab.size() && (vocab[pos] == ' ' || vocab[pos] == ',' ||
                                              vocab[pos] == '\n' || vocab[pos] == '\r' ||
                                              vocab[pos] == '\t')) ++pos;
                if (pos >= vocab.size() || vocab[pos] == ']') break;
                if (vocab[pos] != '"') return false;
                std::string tok;
                if (!ParseJsonString(vocab, &pos, &tok)) return false;
                std::vector<uint32_t> cps;
                Utf8Decode(tok, &cps);
                if (cps.size() == 1) rr->ids_.emplace(cps[0], idx);
                ++idx;
            }
            if (rr->ids_.empty()) return false;

            try {
                rr->env_ = Ort::Env(ORT_LOGGING_LEVEL_WARNING, "dapeng-rerank");
                Ort::SessionOptions opts;
                opts.SetIntraOpNumThreads(1);
                opts.SetGraphOptimizationLevel(ORT_ENABLE_BASIC);
                rr->session_ =
                    std::make_unique<Ort::Session>(rr->env_, ort_model_path.c_str(), opts);
                rr->mem_ =
                    Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            } catch (const Ort::Exception&) {
                return false;
            }
            return true;
        }();

        if (!ok) {
            delete rr;
            return nullptr;
        }
        return rr;
    }

    ~NeuralReranker() = default;

    /* 给每个候选串在 context 下打分（每字平均对数概率）。 */
    bool Score(const std::string& context_text,
               const std::vector<std::string>& texts,
               std::vector<float>& out) {
        out.clear();
        if (texts.empty() || !session_) return false;

        /* 每个候选解码成码点 id 序列 */
        std::vector<std::vector<int64_t>> bodies;
        bodies.reserve(texts.size());
        size_t longest = 0;
        for (const auto& t : texts) {
            std::vector<uint32_t> cps;
            Utf8Decode(t, &cps);
            std::vector<int64_t> body;
            body.reserve(cps.size());
            for (uint32_t cp : cps) body.push_back(EncodeCp(cp));
            longest = std::max(longest, body.size());
            bodies.push_back(std::move(body));
        }
        if (longest == 0) return false;

        /* 上下文裁剪（rerank_context）后取末尾 context_chars 个码点 */
        std::vector<uint32_t> ctx_cps;
        Utf8Decode(context_text, &ctx_cps);
        const int64_t window = context_chars_ + kCandidateRoom;
        const int64_t room =
            std::max<int64_t>(0, window - (static_cast<int64_t>(longest) + 1));
        const int64_t keep = room / kContextStep * kContextStep;
        std::vector<uint32_t> text;
        if (static_cast<int64_t>(ctx_cps.size()) <= room) {
            text = ctx_cps;
        } else {
            const size_t start = ctx_cps.size() - static_cast<size_t>(keep);
            text.assign(ctx_cps.begin() + start, ctx_cps.end());
        }
        if (static_cast<int64_t>(text.size()) > context_chars_) {
            text.erase(text.begin(),
                       text.end() - static_cast<size_t>(context_chars_));
        }
        std::vector<int64_t> context;
        context.reserve(text.size() + 1);
        context.push_back(bos_);
        for (uint32_t cp : text) context.push_back(EncodeCp(cp));
        const int64_t n_context = static_cast<int64_t>(context.size());

        std::lock_guard<std::mutex> lock(mtx_);
        try {
            const char* in_names[10] = {"cache_k", "cache_v", "cache_h", "cache_z",
                                        "nodes", "positions", "visible", "candidates",
                                        "steps", "lengths"};
            const char* const* in_ptrs = in_names;
            Ort::RunOptions run_opts;   /* step1/step2 共用 */

            std::vector<Ort::Value> cache;
            if (ctx_cache_valid_ && ctx_cache_key_ == context) {
                /* ---- 缓存命中：上下文与上次预热完全相同（同句连续按键），
                   跳过 step1 前向，直接用缓存的 KV 进 step2 ---- */
                cache.reserve(4);
                cache.emplace_back(Ort::Value::CreateTensor<float>(
                    mem_, ctx_k_.data(), ctx_k_.size(),
                    ctx_k_shape_.data(), ctx_k_shape_.size()));
                cache.emplace_back(Ort::Value::CreateTensor<float>(
                    mem_, ctx_v_.data(), ctx_v_.size(),
                    ctx_v_shape_.data(), ctx_v_shape_.size()));
                cache.emplace_back(Ort::Value::CreateTensor<float>(
                    mem_, ctx_h_.data(), ctx_h_.size(),
                    ctx_h_shape_.data(), ctx_h_shape_.size()));
                cache.emplace_back(Ort::Value::CreateTensor<float>(
                    mem_, ctx_z_.data(), ctx_z_.size(),
                    ctx_z_shape_.data(), ctx_z_shape_.size()));
            } else {
            /* ---- 第 1 步：空缓存 + 上文预热 ---- */
            std::vector<int64_t> nodes_c(context.begin(), context.end());
            std::vector<int64_t> pos_c(static_cast<size_t>(n_context));
            for (int64_t i = 0; i < n_context; ++i) {
                pos_c[static_cast<size_t>(i)] = i;
            }
            /* visible 是 ONNX BOOL（1 字节/元素），必须用连续 bool 数组；
               std::vector<bool> 是位压缩的，不能用。 */
            const size_t vis_c_n =
                static_cast<size_t>(n_context) * static_cast<size_t>(n_context);
            std::unique_ptr<bool[]> vis_c(new bool[vis_c_n]());
            for (int64_t i = 0; i < n_context; ++i) {
                for (int64_t j = 0; j <= i; ++j) {
                    vis_c[static_cast<size_t>(i) * static_cast<size_t>(n_context) +
                          static_cast<size_t>(j)] = true;
                }
            }
            std::vector<int64_t> cand_c = {context[0]};
            std::vector<int64_t> steps_c = {0};
            std::vector<int64_t> len_c = {1};

            float empty_dummy = 0.0f;  /* 0 元素缓存只需一个合法指针，不被读取 */
            const std::vector<int64_t> shp_k4 = {layers_, heads_, 0, head_dim_};
            const std::vector<int64_t> shp_h2 = {0, width_};
            const std::vector<int64_t> shp_z1 = {0};
            const std::vector<int64_t> shp_n1 = {n_context};
            const std::vector<int64_t> shp_nn = {n_context, n_context};
            const std::vector<int64_t> shp_11 = {1, 1};
            const std::vector<int64_t> shp_1 = {1};

            Ort::Value ck = Ort::Value::CreateTensor<float>(
                mem_, &empty_dummy, 0, shp_k4.data(), 4);
            Ort::Value cv = Ort::Value::CreateTensor<float>(
                mem_, &empty_dummy, 0, shp_k4.data(), 4);
            Ort::Value ch = Ort::Value::CreateTensor<float>(
                mem_, &empty_dummy, 0, shp_h2.data(), 2);
            Ort::Value cz = Ort::Value::CreateTensor<float>(
                mem_, &empty_dummy, 0, shp_z1.data(), 1);
            Ort::Value v_nodes = Ort::Value::CreateTensor<int64_t>(
                mem_, nodes_c.data(), nodes_c.size(), shp_n1.data(), 1);
            Ort::Value v_pos = Ort::Value::CreateTensor<int64_t>(
                mem_, pos_c.data(), pos_c.size(), shp_n1.data(), 1);
            Ort::Value v_vis = Ort::Value::CreateTensor<bool>(
                mem_, vis_c.get(), vis_c_n, shp_nn.data(), 2);
            Ort::Value v_cand = Ort::Value::CreateTensor<int64_t>(
                mem_, cand_c.data(), cand_c.size(), shp_11.data(), 2);
            Ort::Value v_steps = Ort::Value::CreateTensor<int64_t>(
                mem_, steps_c.data(), steps_c.size(), shp_11.data(), 2);
            Ort::Value v_len = Ort::Value::CreateTensor<int64_t>(
                mem_, len_c.data(), len_c.size(), shp_1.data(), 1);

            std::vector<Ort::Value> ctx_inputs;
            ctx_inputs.reserve(10);
            ctx_inputs.push_back(std::move(ck));
            ctx_inputs.push_back(std::move(cv));
            ctx_inputs.push_back(std::move(ch));
            ctx_inputs.push_back(std::move(cz));
            ctx_inputs.push_back(std::move(v_nodes));
            ctx_inputs.push_back(std::move(v_pos));
            ctx_inputs.push_back(std::move(v_vis));
            ctx_inputs.push_back(std::move(v_cand));
            ctx_inputs.push_back(std::move(v_steps));
            ctx_inputs.push_back(std::move(v_len));

            const char* out_names_cache[4] = {"next_k", "next_v", "next_h", "next_z"};
            cache = session_->Run(
                run_opts, in_ptrs, ctx_inputs.data(), 10, out_names_cache, 4);

            /* 存下 step1 输出：step2 马上 move 消费原张量，先拷进成员缓冲
               供下次同上下文命中；上下文一变 key 不匹配，自动重算。 */
            CopyFloatTensor(cache[0], &ctx_k_, &ctx_k_shape_);
            CopyFloatTensor(cache[1], &ctx_v_, &ctx_v_shape_);
            CopyFloatTensor(cache[2], &ctx_h_, &ctx_h_shape_);
            CopyFloatTensor(cache[3], &ctx_z_, &ctx_z_shape_);
            ctx_cache_key_ = context;
            ctx_cache_valid_ = true;
            }   /* end 缓存未命中分支 */

            /* ---- 第 2 步：候选 fresh 前缀 + 打分（step_inputs） ---- */
            std::map<std::vector<int64_t>, int64_t> prefix_index;
            std::vector<std::vector<int64_t>> fresh;
            for (const auto& body : bodies) {
                for (size_t t = 1; t < body.size(); ++t) {
                    std::vector<int64_t> prefix(body.begin(),
                                                body.begin() + static_cast<long>(t));
                    if (prefix_index.find(prefix) == prefix_index.end()) {
                        prefix_index[prefix] =
                            n_context + static_cast<int64_t>(fresh.size());
                        fresh.push_back(prefix);
                    }
                }
            }
            const int64_t F = static_cast<int64_t>(fresh.size());
            size_t width = 0;
            for (const auto& b : bodies) width = std::max(width, b.size());
            const size_t B = bodies.size();

            std::vector<int64_t> nodes(F > 0 ? static_cast<size_t>(F) : 0);
            std::vector<int64_t> pos(F > 0 ? static_cast<size_t>(F) : 0);
            for (int64_t i = 0; i < F; ++i) {
                const auto& p = fresh[static_cast<size_t>(i)];
                nodes[static_cast<size_t>(i)] = p.back();
                pos[static_cast<size_t>(i)] =
                    n_context + static_cast<int64_t>(p.size()) - 1;
            }
            /* visible [F, n_context + F]：前 n_context 列恒真，其余看前缀 */
            const int64_t vis_w = n_context + F;
            const size_t vis_n = F > 0 ? static_cast<size_t>(F * vis_w) : 0;
            std::unique_ptr<bool[]> vis(new bool[vis_n]());
            for (int64_t i = 0; i < F; ++i) {
                const auto& p = fresh[static_cast<size_t>(i)];
                bool* row = &vis[static_cast<size_t>(i) * static_cast<size_t>(vis_w)];
                for (int64_t j = 0; j < n_context; ++j) row[j] = true;
                for (int64_t q = 0; q < F; ++q) {
                    const auto& qp = fresh[static_cast<size_t>(q)];
                    const bool ok = qp.size() <= p.size() &&
                                    std::equal(qp.begin(), qp.end(), p.begin());
                    row[static_cast<size_t>(n_context) + static_cast<size_t>(q)] = ok;
                }
            }
            /* candidates [B,width]（PAD=0 补齐）、steps [B,width]、lengths [B] */
            std::vector<int64_t> cand(B * width, 0);
            std::vector<int64_t> steps(B * width, 0);
            std::vector<int64_t> lens(B);
            for (size_t b = 0; b < B; ++b) {
                const auto& body = bodies[b];
                for (size_t t = 0; t < width; ++t) {
                    if (t < body.size()) {
                        int64_t val;
                        if (t == 0) {
                            val = n_context - 1;
                        } else {
                            std::vector<int64_t> prefix(
                                body.begin(), body.begin() + static_cast<long>(t));
                            auto it = prefix_index.find(prefix);
                            val = (it != prefix_index.end()) ? it->second : 0;
                        }
                        steps[b * width + t] = val;
                        cand[b * width + t] = body[t];
                    }
                }
                lens[b] = static_cast<int64_t>(body.size());
            }

            const std::vector<int64_t> shp_F1 = {F};
            const std::vector<int64_t> shp_FvW = {F, vis_w};
            const std::vector<int64_t> shp_Bw = {static_cast<int64_t>(B),
                                                 static_cast<int64_t>(width)};
            const std::vector<int64_t> shp_B1 = {static_cast<int64_t>(B)};

            Ort::Value v_nodes2 = Ort::Value::CreateTensor<int64_t>(
                mem_, nodes.data(), nodes.size(), shp_F1.data(), 1);
            Ort::Value v_pos2 = Ort::Value::CreateTensor<int64_t>(
                mem_, pos.data(), pos.size(), shp_F1.data(), 1);
            Ort::Value v_vis2 = Ort::Value::CreateTensor<bool>(
                mem_, vis.get(), vis_n, shp_FvW.data(), 2);
            Ort::Value v_cand2 = Ort::Value::CreateTensor<int64_t>(
                mem_, cand.data(), cand.size(), shp_Bw.data(), 2);
            Ort::Value v_steps2 = Ort::Value::CreateTensor<int64_t>(
                mem_, steps.data(), steps.size(), shp_Bw.data(), 2);
            Ort::Value v_len2 = Ort::Value::CreateTensor<int64_t>(
                mem_, lens.data(), lens.size(), shp_B1.data(), 1);

            std::vector<Ort::Value> ks_inputs;
            ks_inputs.reserve(10);
            ks_inputs.push_back(std::move(cache[0]));
            ks_inputs.push_back(std::move(cache[1]));
            ks_inputs.push_back(std::move(cache[2]));
            ks_inputs.push_back(std::move(cache[3]));
            ks_inputs.push_back(std::move(v_nodes2));
            ks_inputs.push_back(std::move(v_pos2));
            ks_inputs.push_back(std::move(v_vis2));
            ks_inputs.push_back(std::move(v_cand2));
            ks_inputs.push_back(std::move(v_steps2));
            ks_inputs.push_back(std::move(v_len2));

            const char* out_names_scores[1] = {"scores"};
            std::vector<Ort::Value> res = session_->Run(
                run_opts, in_ptrs, ks_inputs.data(), 10, out_names_scores, 1);

            const auto* scores_ptr = res[0].GetTensorData<float>();
            const auto& shape = res[0].GetTensorTypeAndShapeInfo().GetShape();
            size_t cnt = 1;
            for (auto d : shape) cnt *= static_cast<size_t>(d);
            out.assign(scores_ptr, scores_ptr + cnt);
            return out.size() == B;
        } catch (const Ort::Exception&) {
            out.clear();
            return false;
        }
    }

private:
    int64_t EncodeCp(uint32_t cp) const {
        const auto it = ids_.find(cp);
        return it != ids_.end() ? it->second : unk_;
    }

    std::unordered_map<uint32_t, int64_t> ids_;
    Ort::Env env_{nullptr};        /* Load() 里赋成真实 Env */
    std::unique_ptr<Ort::Session> session_;
    Ort::MemoryInfo mem_{nullptr};  /* Load() 里赋成 CPU arena */
    int64_t context_chars_ = 64;
    int64_t bos_ = 2;
    int64_t unk_ = 1;
    int64_t layers_ = 6;
    int64_t heads_ = 4;
    int64_t head_dim_ = 64;
    int64_t width_ = 256;

    /* ---- 第 1 步上下文预热的 KV 缓存 ----
       同一句话连续按键时 recent_words 不变，RerankContextOf 给出完全相同的
       上下文；旧实现每次 Score() 都用空缓存重跑 step1，每键白付一次上下文
       前向（长句实测每键 5-15ms）。这里按「最终上下文 token 序列」（含 bos
       与裁剪后的窗口）缓存 step1 的 next_k/v/h/z：命中直接进 step2；上下文
       变化（上屏新词 / 候选变长导致窗口裁剪移动）时 key 不匹配自然重算。
       单条目即可——同一次查询内上下文不变，跨查询几乎必变。
       容量约 1MB（65 节点 × 6 层 × 4 头 × 64 维 × 4B × k/v 两份）。 */
    bool ctx_cache_valid_ = false;
    std::vector<int64_t> ctx_cache_key_;   /* = step1 的 nodes 输入 */
    std::vector<float> ctx_k_, ctx_v_, ctx_h_, ctx_z_;
    std::vector<int64_t> ctx_k_shape_, ctx_v_shape_, ctx_h_shape_, ctx_z_shape_;
    std::mutex mtx_;   /* Score 串行化：缓存读写必须原子 */
};

}  // namespace

void* NeuralRerankOpen(const char* dir) {
    if (!dir || !*dir) return nullptr;
    return NeuralReranker::Load(std::string(dir));
}

void NeuralRerankClose(void* reranker) {
    delete static_cast<NeuralReranker*>(reranker);
}

bool NeuralRerankScore(void* reranker, const std::string& context,
                       const std::vector<std::string>& texts,
                       std::vector<float>& scores) {
    auto* rr = static_cast<NeuralReranker*>(reranker);
    if (!rr) return false;
    return rr->Score(context, texts, scores);
}

#else  /* DAPENGIME_LITE：不编入 onnxruntime，重排恒不可用 */

/* 三个入口保持与常规构建完全相同的签名，core 侧调用点不需要任何条件编译。
   Open 恒返回 nullptr，引擎按「模型缺失」路径静默降级：整句候选仍按
   n-best 顺序直接上屏，不做神经重排。 */

void* NeuralRerankOpen(const char* /*dir*/) {
    return nullptr;
}

void NeuralRerankClose(void* /*reranker*/) {}

bool NeuralRerankScore(void* /*reranker*/, const std::string& /*context*/,
                       const std::vector<std::string>& /*texts*/,
                       std::vector<float>& /*scores*/) {
    return false;
}

#endif  // DAPENGIME_HAVE_RERANK