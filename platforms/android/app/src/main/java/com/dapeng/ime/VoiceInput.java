package com.dapeng.ime;

import android.content.Context;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.util.Log;

import com.k2fsa.sherpa.onnx.FeatureConfig;
import com.k2fsa.sherpa.onnx.OnlineModelConfig;
import com.k2fsa.sherpa.onnx.OnlineRecognizer;
import com.k2fsa.sherpa.onnx.OnlineRecognizerConfig;
import com.k2fsa.sherpa.onnx.OnlineRecognizerResult;
import com.k2fsa.sherpa.onnx.OnlineStream;
import com.k2fsa.sherpa.onnx.OnlineTransducerModelConfig;

import java.io.File;

/**
 * 端侧流式语音识别（sherpa-onnx）。
 *
 * 模型不随 APK 分发，由 {@link VoicePack} 在首次使用时下载到 filesDir/voice/，
 * 这里按绝对路径加载（{@code new OnlineRecognizer(null, config)} 走 newFromFile），
 * 加载一次后常驻。录音线程边录边解码，partial 回调给上层做实时字幕，松手后回调最终文本。
 */
public final class VoiceInput {

    public interface Callback {
        /** 识别中的临时结果（可能多次回调） */
        void onPartial(String text);

        /** 松手后的最终文本，可能为空串 */
        void onFinal(String text);

        void onError(String message);
    }

    private static final int SAMPLE_RATE = 16000;
    private static final String ENCODER = "encoder-epoch-99-avg-1.int8.onnx";
    private static final String DECODER = "decoder-epoch-99-avg-1.onnx";
    private static final String JOINER = "joiner-epoch-99-avg-1.int8.onnx";
    private static final String TOKENS = "tokens.txt";

    private final Context context;
    /** 保护录音线程状态，不能和模型加载共用，否则主线程 start 会被加载卡住 */
    private final Object lock = new Object();
    /** 保护识别器实例 */
    private final Object modelLock = new Object();

    private OnlineRecognizer recognizer;
    private Thread worker;
    private volatile boolean stopRequested;

    public VoiceInput(Context context) {
        this.context = context.getApplicationContext();
    }

    /** 录音线程是否还活着（含开始/收尾阶段） */
    public boolean isBusy() {
        synchronized (lock) {
            return worker != null;
        }
    }

    public void start(Callback callback) {
        synchronized (lock) {
            if (worker != null) return;
            stopRequested = false;
            worker = new Thread(() -> run(callback), "dapeng-voice");
            worker.start();
        }
    }

    /** 请求结束录音；结果通过 onFinal 回调 */
    public void stop() {
        stopRequested = true;
    }

    public void release() {
        stop();
        Thread t;
        synchronized (lock) {
            t = worker;
        }
        /* 等录音线程把最后一段解码完，避免释放 native 对象时它还在 decode */
        if (t != null) {
            try {
                t.join(2000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        synchronized (lock) {
            if (worker != null) return;   /* 还没收尾完，交给在线程里的 finalize */
        }
        synchronized (modelLock) {
            if (recognizer != null) {
                recognizer.release();
                recognizer = null;
            }
        }
    }

    /** 在输入法启动时后台预热模型，避免第一次长按要等加载 */
    public void warmUp() {
        if (!VoicePack.isReady(context)) return;   /* 还没下载，别在这儿触发下载 */
        try {
            recognizer();
        } catch (Throwable ignored) {
            /* 失败就等真正长按时再报错 */
        }
    }

    /** 懒加载识别器：模型 30MB，只在第一次长按时初始化一次 */
    private OnlineRecognizer recognizer() {
        synchronized (modelLock) {
            if (recognizer != null) return recognizer;
            if (!VoicePack.isReady(context)) {
                writeInitState("no-pack");
                return null;
            }
            writeInitState("start");

            try {
                /* 模型放在 filesDir/voice，用绝对路径加载；AssetManager 传 null
                   时 sherpa 走 newFromFile，不再要求模型在 APK assets 里。 */
                File dir = VoicePack.dir(context);
                FeatureConfig feat = new FeatureConfig();
                feat.setSampleRate(SAMPLE_RATE);
                feat.setFeatureDim(80);

                OnlineTransducerModelConfig transducer = new OnlineTransducerModelConfig();
                transducer.setEncoder(new File(dir, ENCODER).getAbsolutePath());
                transducer.setDecoder(new File(dir, DECODER).getAbsolutePath());
                transducer.setJoiner(new File(dir, JOINER).getAbsolutePath());

                OnlineModelConfig model = new OnlineModelConfig();
                model.setTransducer(transducer);
                model.setTokens(new File(dir, TOKENS).getAbsolutePath());
                model.setNumThreads(2);
                model.setModelType("zipformer");

                OnlineRecognizerConfig config = new OnlineRecognizerConfig();
                config.setFeatConfig(feat);
                config.setModelConfig(model);
                config.setEnableEndpoint(false);   /* 按住说话，不靠端点检测断句 */
                /* 回滚到 greedy：modified_beam_search + 热词在部分机型/newFromAsset 下会让
                   native 直接终止进程，导致键盘反复弹出关闭。先在可用性上兜住。 */
                config.setDecodingMethod("greedy_search");

                OnlineRecognizer r = new OnlineRecognizer(null, config);
                recognizer = r;
                writeInitState(r != null ? "ok" : "null");
                return r;
            } catch (Throwable t) {
                writeInitState("fail:" + t);
                Log.e("DapengVoice", "语音识别器初始化失败", t);
                return null;
            }
        }
    }

    /** 初始化面包屑：原生层若直接杀进程，下次启动能看到 start 没收尾 */
    private void writeInitState(String s) {
        try {
            java.io.File f = new java.io.File(context.getFilesDir(), "voice_init.state");
            java.io.FileOutputStream out = new java.io.FileOutputStream(f, false);
            out.write(s.getBytes("UTF-8"));
            out.close();
        } catch (Throwable ignored) {
        }
    }

    /**
     * 给识别结果补标点。
     * 识别模型本身不出标点，且包内没有内置 CT-Transformer 标点模型（+75MB），
     * 所以这里只做停顿断句 + 句末补标点，绝不尝试加载不存在的模型
     * （sherpa 原生层遇到缺失模型会直接终止进程，导致识别完就上不了屏）。
     */
    private String punctuate(OnlineRecognizerResult res) {
        final String text = res.getText();
        if (text == null || text.isEmpty()) return text;
        /* 用识别结果里每个字的结束时间做停顿断句：
           这个中文模型一个 token 就是一个汉字，时间戳与字一一对应。 */
        String byPause = pausePunctuate(res);
        return byPause != null ? byPause : fallbackPunctuate(text);
    }

    private static String pausePunctuate(OnlineRecognizerResult res) {
        String[] toks = res.getTokens();
        float[] ts = res.getTimestamps();
        if (toks == null || ts == null || ts.length == 0 || toks.length != ts.length) {
            return null;
        }
        StringBuilder sb = new StringBuilder(toks.length + 8);
        float prev = 0f;
        int kept = 0;
        for (int i = 0; i < toks.length; ++i) {
            String t = toks[i];
            if (t == null || t.isEmpty() || t.charAt(0) == '<') continue;   /* <blk> 等 */
            if (kept > 0) {
                float gap = ts[i] - prev;
                if (gap >= 0.9f) {
                    sb.append(isQuestionTail(sb) ? '？' : '。');
                } else if (gap >= 0.45f) {
                    sb.append('，');
                }
            }
            sb.append(t);
            prev = ts[i];
            ++kept;
        }
        if (kept == 0) return null;
        if ("。！？!?，、；：,.!?;:".indexOf(sb.charAt(sb.length() - 1)) < 0) {
            sb.append(isQuestionTail(sb) ? '？' : '。');
        }
        return sb.toString();
    }

    private static boolean isQuestionTail(CharSequence s) {
        return s.length() > 0 && "吗呢吧么嘛".indexOf(s.charAt(s.length() - 1)) >= 0;
    }

    /** 没有标点模型时的兜底：句末补 。 或 ？ */
    private static String fallbackPunctuate(String text) {
        char last = text.charAt(text.length() - 1);
        if ("。！？!?，、；：,.!?;:".indexOf(last) >= 0) return text;
        boolean question = "吗呢吧么嘛".indexOf(last) >= 0;
        return text + (question ? "？" : "。");
    }

    private void run(Callback callback) {
        AudioRecord record = null;
        OnlineStream stream = null;
        try {
            OnlineRecognizer rec = recognizer();
            if (rec == null) {
                callback.onError(VoicePack.isReady(context) ? "语音识别器初始化失败" : "语音包还没下载");
                return;
            }

            int minBuf = AudioRecord.getMinBufferSize(
                    SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT);
            int bufBytes = Math.max(minBuf, SAMPLE_RATE * 2);   /* 约 1 秒 */
            record = new AudioRecord(MediaRecorder.AudioSource.VOICE_RECOGNITION,
                    SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT, bufBytes);
            if (record.getState() != AudioRecord.STATE_INITIALIZED) {
                callback.onError("无法打开麦克风");
                return;
            }

            stream = rec.createStream("");
            record.startRecording();

            short[] pcm = new short[1600];   /* 100ms */
            String last = "";
            while (!stopRequested) {
                int n = record.read(pcm, 0, pcm.length);
                if (n < 0) break;   /* 麦克风被抢占/权限被回收，直接收尾 */
                if (n == 0) continue;
                float[] samples = new float[n];
                for (int i = 0; i < n; ++i) {
                    samples[i] = pcm[i] / 32768.0f;
                }
                stream.acceptWaveform(samples, SAMPLE_RATE);
                while (rec.isReady(stream)) rec.decode(stream);

                String text = rec.getResult(stream).getText();
                if (!text.isEmpty() && !text.equals(last)) {
                    last = text;
                    callback.onPartial(text);
                }
            }

            try {
                record.stop();
            } catch (IllegalStateException ignored) {
                /* 没真正开始录音时 stop 会抛，忽略 */
            }
            stream.inputFinished();
            while (rec.isReady(stream)) rec.decode(stream);
            /* 最终结果偶尔会取到空串（inputFinished 后 result 被刷新），
               此时回落到最后一帧 partial，避免"识别出来了却上屏为空"。 */
            OnlineRecognizerResult res = rec.getResult(stream);
            String raw = res == null ? null : res.getText();
            if (raw == null) raw = "";
            String out;
            try {
                out = raw.isEmpty() ? last : punctuate(res);
            } catch (Throwable t) {
                Log.w("DapengVoice", "punctuate 失败，用原始文本上屏", t);
                out = raw.isEmpty() ? last : raw;
            }
            Log.i("DapengVoice", "final raw.len=" + raw.length()
                    + " last.len=" + (last == null ? 0 : last.length())
                    + " out.len=" + (out == null ? 0 : out.length()));
            callback.onFinal(out == null ? "" : out);
        } catch (Throwable t) {
            callback.onError(t.getMessage() == null ? t.toString() : t.getMessage());
        } finally {
            if (record != null) {
                try {
                    record.release();
                } catch (Throwable ignored) {
                }
            }
            if (stream != null) {
                try {
                    stream.release();
                } catch (Throwable ignored) {
                }
            }
            synchronized (lock) {
                worker = null;
            }
        }
    }
}
