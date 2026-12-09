package com.dapeng.ime;

import android.Manifest;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.inputmethodservice.InputMethodService;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.ExtractedText;
import android.view.inputmethod.ExtractedTextRequest;
import android.view.inputmethod.InputConnection;
import android.widget.Toast;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * 大鹏拼音的 Android 输入法服务。
 *
 * 首次启动会把 APK assets 里的二进制词典复制到 filesDir（assets 不能直接 mmap），
 * 之后引擎用 mmap 打开真实文件，启动零构建。用户词库也放在 filesDir。
 */
public class DapengImeService extends InputMethodService
        implements KeyboardLayout.Listener {

    /** 必需词典 + 可选种子 bigram */
    private static final String[] CORE_ASSETS = {
            "base.fst", "keys.bin", "candidates.bin", "abbrev.bin",
            "initial.bin", "emoji.bin"
    };
    private static final String[] OPTIONAL_ASSETS = {
            "bigram_seed.bin", "word_bigram.bin"
    };
    /* 词典副本的版本标记。改这里 = 下次启动把 assets 重新解压一遍。
       升级到 .v4：早期版本可能留下被截断/写了一半的词典副本，读错位会产出
       「0js」这种拉丁垃圾抢在候选第一位——重新拷一份干净的。 */
    private static final String ASSET_VERSION = ".v4";
    /* 无词候选时要逐字铺开同音字，16 条会截断后面的单字；候选栏可横向滚动 */
    private static final int CANDIDATE_LIMIT = 64;

    private volatile ImeEngine engine;
    private volatile boolean destroyed = false;
    private boolean chineseMode = true;
    /** 当前服务实例，供设置页触发「清空词库后重建引擎」 */
    private static volatile DapengImeService sInstance;

    private VoiceInput voice;
    /** 正在按住空格说话 */
    private boolean voiceListening = false;
    /** 每次语音输入一个会话号，防止切换输入框后旧回调把文字上到新地方 */
    private int voiceSession = 0;
    /** 最近一次实时识别结果：最终回调丢失/为空时用它兜底上屏 */
    private String lastVoicePartial = "";
    /** 本次语音是否已经上过屏，避免最终回调和看门狗重复提交 */
    private boolean voiceFinalCommitted = false;
    /** 是否已把实时识别结果写进输入框（composing 态），松手时定型 */
    private boolean voiceStreaming = false;
    /** 流式上屏节流：最快 100ms 刷新一次，避免长句反复重排输入框 */
    private long lastVoiceStreamMs = 0;
    /** 松手后 1.5s 仍没等到最终回调，就用最后一次 partial 上屏 */
    private final Runnable voiceWatchdog = () -> {
        if (!voiceListening || voiceFinalCommitted) return;
        voiceFinalCommitted = true;
        Log.w("DapengVoice", "final 超时，用 partial 兜底上屏");
        finishVoice(lastVoicePartial);
    };
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    private KeyboardLayout keyboard;
    private final StringBuilder buffer = new StringBuilder();
    /** 光标在 buffer 里的插入位置（0..length）：退格删光标前、字母插光标处 */
    private int composingCursor = 0;
    /** composing 区域在输入框里的绝对起点；-1 表示未知（会重新查询） */
    private int composingStartAbs = -1;
    /** 自动成词：同一 composition 里上一次选中的词（拼组合词用） */
    private String lastCommitWord = null;
    /** 自动成词：上一次选中词对应的拼音段 */
    private String lastCommitPinyin = null;
    /** 本次 composition 里已经选中的词：回退键按“最后一次选中的词”整体撤销 */
    private static final class CommittedWord {
        final String word;
        final String pinyin;
        CommittedWord(String word, String pinyin) {
            this.word = word;
            this.pinyin = pinyin;
        }
    }
    private final List<CommittedWord> committedWords = new ArrayList<>();
    /** 当前展示在候选栏里的剪贴板文本（完整内容；显示时会截断） */
    private String pendingClip = "";
    /** 最近一次在输入法里粘贴过的剪贴板文本：与最新剪贴板比较，相同就不再显示 */
    private String lastPastedClip = "";
    /** 当前展示在候选栏的剪贴板所对应的系统时间戳 */
    private long pendingClipTs = -1L;
    /** 已粘贴过的那条剪贴板的时间戳：同一条剪贴板事件不再重复挂出 */
    private long lastPastedClipTs = -1L;
    private List<ImeEngine.Candidate> candidates = Collections.emptyList();
    /* Shift 只影响大小写，不切换中英模式 */
    private boolean shiftOneShot = false;
    private boolean capsLock = false;

    // ------------------------------------------------------------------
    // 生命周期
    // ------------------------------------------------------------------

    @Override
    public void onCreate() {
        super.onCreate();
        sInstance = this;
        /* 上次粘贴过的内容跨服务重建也要记住，否则重新聚焦时又会挂出来 */
        lastPastedClip = getSharedPreferences("dapeng_ime", MODE_PRIVATE)
                .getString("last_pasted_clip", "");
        /* 复制了新内容时，如果用户还没开始打字，立刻把剪贴板挂到候选栏 */
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm != null) {
            cm.addPrimaryClipChangedListener(() ->
                    new Handler(Looper.getMainLooper()).post(() -> {
                        if (buffer.length() == 0) refresh();
                    }));
        }
        new Thread(this::initEngine, "ime-init").start();
        voice = new VoiceInput(this);
        /* 语音模型改为首次长按时才加载：避免模型初始化异常时连累键盘弹出 */
    }

    @Override
    public View onCreateInputView() {
        if (keyboard != null) keyboard.cancelTouches();   /* 旧视图上的长按/连发计时作废 */
        keyboard = new KeyboardLayout(this, this);
        /* 视图重建时可能正处于英文模式：标点键要跟着恢复成 ASCII */
        keyboard.setChineseMode(chineseMode);
        keyboard.setComposing(buffer.toString());
        keyboard.setCandidates(candidates);
        updateShiftUi();
        return keyboard;
    }

    @Override
    public void onStartInputView(EditorInfo info, boolean restarting) {
        super.onStartInputView(info, restarting);
        if (keyboard != null) keyboard.cancelTouches();
        buffer.setLength(0);
        composingCursor = 0;
        lastCommitWord = null;
        lastCommitPinyin = null;
        committedWords.clear();
        candidates = Collections.emptyList();
        ImeEngine e = engine;
        if (e != null) e.breakContext();
        refresh();
    }

    @Override
    public void onFinishInput() {
        super.onFinishInput();
        if (keyboard != null) keyboard.cancelTouches();
        cancelVoice();
        buffer.setLength(0);
        composingCursor = 0;
        lastCommitWord = null;
        lastCommitPinyin = null;
        committedWords.clear();
        candidates = Collections.emptyList();
        ImeEngine e = engine;
        if (e != null) e.breakContext();
    }

    /**
     * 输入框里 composing 区域的光标位置变化：用户在拼音中间点了一下，
     * 把光标索引同步到 buffer，后续插入/删除都按这个位置来。
     */
    @Override
    public void onUpdateSelection(int oldSelStart, int oldSelEnd,
                                  int newSelStart, int newSelEnd,
                                  int candidatesStart, int candidatesEnd) {
        super.onUpdateSelection(oldSelStart, oldSelEnd, newSelStart, newSelEnd,
                candidatesStart, candidatesEnd);
        if (buffer.length() == 0) {
            composingCursor = 0;
            composingStartAbs = -1;
            return;
        }
        int start = candidatesStart;
        int end = candidatesEnd;
        if (start >= 0 && end >= start) {
            final int composeLen = end - start;
            /* 快速输入时宿主对 setComposingText 的回调可能滞后：
               报上来的 composing 长度还是上一拍的，照它挪光标会让后续
               字母插到旧位置，看起来就像“按键漏打了”。长度对不上就当
               过期回调丢掉，只有光标确实离开了当前拼音区域才清空。 */
            if (composeLen != buffer.length()) {
                if (composeLen == 0 && composingStartAbs >= 0) {
                    /* 只有光标确实跑到当前 composing 区域之外，才认为
                       用户离开了拼音；否则是快速输入时滞后的空回调，
                       照它清空会把刚按下的字母一起吞掉。 */
                    int s = composingStartAbs;
                    int e = s + buffer.length();
                    if (newSelStart < s || newSelStart > e) {
                        buffer.setLength(0);
                        composingCursor = 0;
                        composingStartAbs = -1;
                        committedWords.clear();
                        candidates = Collections.emptyList();
                        refresh();
                    }
                }
                return;
            }
            composingStartAbs = start;
            composingCursor = Math.max(0,
                    Math.min(newSelStart - start, buffer.length()));
            return;
        }
        if (start < 0 || end < start) {
            /* 有的宿主不上报 composing 区域：用缓存的绝对起点推算；
               光标已经跑到拼音外面则说明 composing 被宿主定型了，清空缓冲 */
            if (composingStartAbs < 0) return;
            start = composingStartAbs;
            end = composingStartAbs + buffer.length();
            if (newSelStart < start || newSelStart > end) {
                buffer.setLength(0);
                composingCursor = 0;
                composingStartAbs = -1;
                committedWords.clear();
                candidates = Collections.emptyList();
                refresh();
                return;
            }
        }
        composingStartAbs = start;
        composingCursor = Math.max(0,
                Math.min(newSelStart - start, buffer.length()));
    }

    @Override
    public boolean onEvaluateFullscreenMode() {
        return false;
    }

    @Override
    public void onDestroy() {
        destroyed = true;
        sInstance = null;
        cancelVoice();
        if (voice != null) voice.release();
        ImeEngine e = engine;
        engine = null;
        if (e != null) e.close();
        super.onDestroy();
    }

    /**
     * 设置页清空词库后调用：通知正在运行的输入法服务重建引擎。
     * 服务此刻不在运行也没关系，词库文件已被删掉，下次启动自然就是空词库。
     */
    public static void notifyUserDictCleared() {
        DapengImeService svc = sInstance;
        if (svc != null) svc.reloadEngine();
    }

    /** 关掉旧引擎并重建。词库文件已被设置页删除，重建后就是空词库。 */
    private void reloadEngine() {
        cancelVoice();
        ImeEngine e = engine;
        engine = null;
        if (e != null) e.close();
        buffer.setLength(0);
        composingCursor = 0;
        composingStartAbs = -1;
        candidates = Collections.emptyList();
        new Thread(this::initEngine, "ime-init").start();
    }

    // ------------------------------------------------------------------
    // 引擎初始化（后台线程，完成后回主线刷新）
    // ------------------------------------------------------------------

    private void initEngine() {
        ImeEngine opened = null;
        try {
            File dataDir = ensureAssets(this);
            File userFile = new File(getFilesDir(), "user.txt");
            opened = ImeEngine.open(
                    new File(dataDir, "base.fst").getAbsolutePath(),
                    new File(dataDir, "keys.bin").getAbsolutePath(),
                    new File(dataDir, "candidates.bin").getAbsolutePath(),
                    userFile.getAbsolutePath());
        } catch (IOException e) {
            opened = null;
        }
        if (destroyed) {
            if (opened != null) opened.close();
            return;
        }
        engine = opened;
        new Handler(Looper.getMainLooper()).post(this::refresh);
    }

    /** 把 assets 里的词典解压到 filesDir/ime；带版本标记，避免每次启动重解压 */
    private static File ensureAssets(Context context) throws IOException {
        File dir = new File(context.getFilesDir(), "ime");
        File marker = new File(dir, ASSET_VERSION);
        if (marker.isFile()) return dir;
        if (!dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("无法创建目录: " + dir);
        }

        for (String name : CORE_ASSETS) {
            copyAsset(context, name, dir);
        }
        for (String name : OPTIONAL_ASSETS) {
            try {
                copyAsset(context, name, dir);
            } catch (FileNotFoundException ignored) {
                // 老数据包里可能没有，运行时自动回退
            }
        }
        if (!marker.createNewFile()) {
            throw new IOException("无法写入标记: " + marker);
        }
        return dir;
    }

    private static void copyAsset(Context context, String name, File dir)
            throws IOException {
        File dst = new File(dir, name);
        File tmp = new File(dir, name + ".tmp");
        byte[] buf = new byte[1 << 20];
        try (InputStream in = context.getAssets().open(name);
             FileOutputStream out = new FileOutputStream(tmp)) {
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            out.getFD().sync();
        }
        if (dst.exists() && !dst.delete()) {
            throw new IOException("无法覆盖: " + dst);
        }
        if (!tmp.renameTo(dst)) {
            throw new IOException("无法重命名: " + tmp);
        }
    }

    // ------------------------------------------------------------------
    // 按键回调
    // ------------------------------------------------------------------

    @Override
    public void onLetter(char c) {
        boolean upper = capsLock ^ shiftOneShot;
        char out = upper ? Character.toUpperCase(c) : c;
        if (!chineseMode) {
            /* 英文模式：直接上屏字母，不走拼音缓冲 */
            InputConnection ic = getCurrentInputConnection();
            if (ic != null) ic.commitText(String.valueOf(out), 1);
            if (shiftOneShot) {
                shiftOneShot = false;
                updateShiftUi();
            }
            return;
        }
        /* 上一串已经上屏完：再敲字母就是新 composition，旧的选中词不再可撤销 */
        if (buffer.length() == 0) committedWords.clear();
        if (composingCursor < 0) composingCursor = 0;
        if (composingCursor > buffer.length()) composingCursor = buffer.length();
        buffer.insert(composingCursor, out);
        composingCursor++;
        if (shiftOneShot) {
            shiftOneShot = false;
            updateShiftUi();
        }
        refresh();
    }

    @Override
    public void onToggleLang() {
        commitRaw();
        chineseMode = !chineseMode;
        if (keyboard != null) {
            keyboard.setChineseMode(chineseMode);
            refresh();
        }
    }

    @Override
    public void onShift() {
        if (capsLock) {
            capsLock = false;
            shiftOneShot = false;
        } else {
            shiftOneShot = !shiftOneShot;
        }
        updateShiftUi();
    }

    @Override
    public void onShiftLong() {
        capsLock = !capsLock;
        shiftOneShot = false;
        updateShiftUi();
    }

    private void updateShiftUi() {
        if (keyboard != null) keyboard.setShiftState(shiftOneShot, capsLock);
    }

    @Override
    public void onBackspace() {
        /* 判断规则全在 BackspacePlanner 里（纯 Java，有 JVM 单测守着）：
           组字中途（缓冲区还有拼音）才整体撤销上一个已选词；
           整串选完、缓冲区已空时 composition 已结束，只能是普通删字，
           否则会出现「删一下又变回拼音、候选栏重新弹出来」。 */
        CommittedWord last = committedWords.isEmpty()
                ? null : committedWords.get(committedWords.size() - 1);
        BackspacePlanner.Plan plan = BackspacePlanner.plan(
                buffer, composingCursor,
                last == null ? null : last.word,
                last == null ? null : last.pinyin);

        switch (plan.kind) {
            case UNDO_COMMITTED_WORD: {
                committedWords.remove(committedWords.size() - 1);
                /* 先更新自己的状态再动 InputConnection：commitText/setComposingText
                   会同步回调 onUpdateSelection，晚改状态会被当成“光标离开 composing”
                   而把刚恢复的拼音清掉。 */
                buffer.setLength(0);
                buffer.append(plan.restoredPinyin);
                composingCursor = buffer.length();
                composingStartAbs = -1;
                lastCommitWord = null;
                lastCommitPinyin = null;   /* 撤销后自动成词链作废 */

                InputConnection ic = getCurrentInputConnection();
                if (ic != null) {
                    /* 先收掉剩余拼音，光标落在已选词后面，再删掉那个词 */
                    ic.setComposingText("", 1);
                    ic.deleteSurroundingText(plan.committedChars, 0);
                }
                refresh();
                return;
            }
            case DELETE_PINYIN_CHAR: {
                buffer.deleteCharAt(composingCursor - 1);
                composingCursor--;
                refresh();
                return;
            }
            case DELETE_TEXT_CHAR: {
                /* 光标已在拼音最前面：删输入框里 composing 前的一个字符 */
                InputConnection ic = getCurrentInputConnection();
                if (ic != null) ic.deleteSurroundingText(1, 0);
                composingStartAbs = -1;   /* composing 起点左移，旧坐标作废 */
                refresh();
                return;
            }
            default: {
                /* composition 已结束（缓冲区空），已选词历史不再可撤销，
                   顺手清掉，避免后面又拿旧状态回退。 */
                committedWords.clear();
                InputConnection ic = getCurrentInputConnection();
                if (ic != null) ic.deleteSurroundingText(1, 0);
                return;
            }
        }
    }

    @Override
    public void onSpace() {
        if (buffer.length() > 0) {
            if (!candidates.isEmpty()) commitCandidate(0);
            else commitRaw();
            return;
        }
        InputConnection ic = getCurrentInputConnection();
        if (ic != null) ic.commitText(" ", 1);
    }

    @Override
    public void onEnter() {
        // 有组合内容时回车只负责把「已选中文 + 剩余字母」原样上屏，不再额外换行
        if (buffer.length() > 0) {
            commitRaw();
            return;
        }
        InputConnection ic = getCurrentInputConnection();
        if (ic != null) {
            ic.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ENTER));
            ic.sendKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_ENTER));
        }
    }

    @Override
    public void onPunct(String text) {
        commitRaw();
        InputConnection ic = getCurrentInputConnection();
        if (ic != null) ic.commitText(text, 1);
    }

    @Override
    public void onCandidate(int index) {
        commitCandidate(index);
    }

    // ------------------------------------------------------------------
    // 语音输入：长按空格说话，松手上屏
    // ------------------------------------------------------------------

    @Override
    public void onSpaceLongStart() {
        /* 上一段录音还在收尾时忽略这次长按 */
        if (voiceListening || voice == null || voice.isBusy()) return;
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            Toast.makeText(this, "语音输入需要麦克风权限", Toast.LENGTH_SHORT).show();
            Intent intent = new Intent(this, VoicePermissionActivity.class);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(intent);
            return;
        }

        /* 语音模型不随 APK 走：没装就先下载，装好后再长按就能直接说话 */
        if (!VoicePack.isReady(this)) {
            startVoicePackDownload();
            return;
        }

        commitRaw();   /* 先把正在拼的拼音上屏，语音结果接在后面 */
        voiceListening = true;
        lastVoicePartial = "";
        voiceFinalCommitted = false;
        voiceStreaming = false;
        lastVoiceStreamMs = 0;
        final int session = ++voiceSession;
        if (keyboard != null) {
            keyboard.setComposing("正在准备语音…");
            keyboard.setCandidates(Collections.emptyList());
        }

        voice.start(new VoiceInput.Callback() {
            @Override
            public void onPartial(String text) {
                mainHandler.post(() -> {
                    if (session != voiceSession) return;
                    String t = (text == null) ? "" : text;
                    if (!t.isEmpty()) lastVoicePartial = t;
                    /* 流式上屏：实时结果先作为 composing text 写进输入框，
                       松手后再用最终结果（带停顿标点）定型替换。 */
                    InputConnection ic = getCurrentInputConnection();
                    if (ic != null) {
                        long now = SystemClock.uptimeMillis();
                        if (!voiceStreaming || now - lastVoiceStreamMs >= 100 || t.isEmpty()) {
                            ic.setComposingText(t, 1);
                            voiceStreaming = true;
                            lastVoiceStreamMs = now;
                        }
                    }
                    if (keyboard != null) {
                        keyboard.setComposing("正在听…");
                        keyboard.setCandidates(Collections.emptyList());
                    }
                });
            }

            @Override
            public void onFinal(String text) {
                mainHandler.post(() -> {
                    mainHandler.removeCallbacks(voiceWatchdog);
                    if (session != voiceSession) return;
                    if (voiceFinalCommitted) return;
                    voiceFinalCommitted = true;
                    String t = (text == null) ? "" : text.trim();
                    if (t.isEmpty()) t = lastVoicePartial;
                    finishVoice(t);
                });
            }

            @Override
            public void onError(String message) {
                mainHandler.post(() -> {
                    if (session != voiceSession) return;
                    voiceListening = false;
                    voiceFinalCommitted = true;   /* 别再让看门狗补一个残缺结果 */
                    mainHandler.removeCallbacks(voiceWatchdog);
                    if (voiceStreaming) {
                        InputConnection ic = getCurrentInputConnection();
                        if (ic != null) {
                            try { ic.finishComposingText(); } catch (Throwable ignored) { }
                        }
                        voiceStreaming = false;
                    }
                    resetVoiceStatus();
                    if (!destroyed) {
                        Toast.makeText(DapengImeService.this,
                                "语音识别不可用：" + message, Toast.LENGTH_SHORT).show();
                    }
                });
            }
        });
    }

    @Override
    public void onSpaceLongEnd() {
        if (voiceListening && voice != null) {
            voice.stop();
            /* 收尾解码/最终回调若迟迟不来，用最后一次 partial 兜底上屏 */
            mainHandler.removeCallbacks(voiceWatchdog);
            mainHandler.postDelayed(voiceWatchdog, 1500);
        }
    }

    /**
     * 首次使用语音输入：模型没在包里，就地下载。
     * 下载完不会自动开始录音（长按可能早就松手了），提示用户再长按一次。
     */
    private void startVoicePackDownload() {
        if (VoicePack.isDownloading()) {
            Toast.makeText(this, "语音包正在下载，请稍等", Toast.LENGTH_SHORT).show();
            return;
        }
        commitRaw();
        Toast.makeText(this, "首次使用语音输入，需要下载语音包（约 30MB）",
                Toast.LENGTH_LONG).show();
        if (keyboard != null) {
            keyboard.setComposing("正在下载语音包…");
            keyboard.setCandidates(Collections.emptyList());
        }
        VoicePack.download(this, new VoicePack.Listener() {
            @Override
            public void onProgress(long done, long total) {
                if (destroyed || keyboard == null) return;
                String pct = total > 0 ? String.format(Locale.US, "%d%%", done * 100 / total) : "";
                String size = String.format(Locale.US, "%.1fMB", done / 1048576.0);
                String all = total > 0 ? String.format(Locale.US, " / %.1fMB", total / 1048576.0) : "";
                keyboard.setComposing("正在下载语音包 " + pct + "  " + size + all);
            }

            @Override
            public void onReady() {
                if (destroyed) return;
                resetVoiceStatus();
                Toast.makeText(DapengImeService.this,
                        "语音包已就绪，再长按空格说话", Toast.LENGTH_LONG).show();
            }

            @Override
            public void onError(String message) {
                if (destroyed) return;
                resetVoiceStatus();
                Log.w("DapengVoice", "语音包下载失败：" + message);
                Toast.makeText(DapengImeService.this,
                        "语音包下载失败：" + message, Toast.LENGTH_LONG).show();
            }
        });
    }

    private void finishVoice(String text) {
        voiceListening = false;
        String result = text == null ? "" : text.trim();
        InputConnection ic = getCurrentInputConnection();
        if (result.isEmpty()) {
            /* 没识别出内容：把可能残留的 composing 结束掉，别留半截下划线 */
            if (ic != null && voiceStreaming) ic.finishComposingText();
            voiceStreaming = false;
            resetVoiceStatus();
            Toast.makeText(this, "没听清，请再说一次", Toast.LENGTH_SHORT).show();
            return;
        }
        if (ic == null) {
            Log.e("DapengVoice", "finishVoice: InputConnection 为空，无法上屏");
            voiceStreaming = false;
            resetVoiceStatus();
            Toast.makeText(this, "输入框不可用，请点一下输入框再试", Toast.LENGTH_SHORT).show();
            return;
        }
        /* 最终结果（带标点）替换掉流式阶段的 composing 文本 */
        ic.commitText(result, 1);
        ic.finishComposingText();
        committedWords.clear();   /* 语音整段上屏后不再属于拼音选词链 */
        voiceStreaming = false;
        Log.i("DapengVoice", "voice committed len=" + result.length());
        resetVoiceStatus();
    }

    /** 切换输入目标 / 服务销毁：停掉录音并作废旧会话 */
    private void cancelVoice() {
        voiceSession++;
        boolean wasStreaming = voiceStreaming;
        voiceListening = false;
        voiceStreaming = false;
        mainHandler.removeCallbacks(voiceWatchdog);
        if (voice != null) voice.stop();
        if (wasStreaming) {
            /* 已实时写进输入框的文字不要去删，结束 composing 让它定型即可 */
            InputConnection ic = getCurrentInputConnection();
            if (ic != null) {
                try { ic.finishComposingText(); } catch (Throwable ignored) { }
            }
        }
        resetVoiceStatus();
    }

    private void resetVoiceStatus() {
        if (keyboard == null) return;
        keyboard.setComposing("");
        keyboard.setCandidates(Collections.emptyList());
    }

    // ------------------------------------------------------------------
    // 组合/上屏
    // ------------------------------------------------------------------

    private void refresh() {
        InputConnection ic = getCurrentInputConnection();

        if (buffer.length() == 0) {
            composingCursor = 0;
            composingStartAbs = -1;
            /* 没开始打字时，候选栏直接给剪贴板内容（粘贴过的同一内容不再出现） */
            pendingClip = currentClipCandidate();
            candidates = pendingClip.isEmpty()
                    ? Collections.emptyList()
                    : Collections.singletonList(
                            new ImeEngine.Candidate(clipLabel(pendingClip), 0f, 0));
            if (ic != null) {
                ic.setComposingText("", 1);
                ic.finishComposingText();
            }
        } else {
            if (composingCursor > buffer.length()) composingCursor = buffer.length();
            if (composingCursor < 0) composingCursor = 0;
            if (ic != null) {
                /* setComposingText 只能把光标放到 composing 末尾（newCursorPosition=1），
                   光标在中间时再单独 setSelection 放回去 */
                ic.setComposingText(buffer.toString(), 1);
                restoreComposingCursor(ic);
            }
            ImeEngine e = engine;
            String query = buffer.toString().toLowerCase(Locale.ROOT);
            candidates = e == null
                    ? Collections.emptyList()
                    : queryAll(e, query);
        }

        if (keyboard != null) {
            /* 录音中候选栏归语音状态所有，别被引擎初始化/刷新覆盖 */
            if (voiceListening) return;
            String status;
            if (buffer.length() > 0) {
                status = buffer.toString();
            } else {
                status = (engine == null) ? "词库初始化中…"
                        : (chineseMode ? "" : "EN");
            }
            keyboard.setComposing(status);
            keyboard.setCandidates(candidates,
                    buffer.length() == 0 && !pendingClip.isEmpty());
        }
    }

    /**
     * 把输入框光标放回 buffer 中间的光标处。
     * setComposingText 结束时光标已在 composing 末尾，用它减去 buffer 长度即可
     * 推算 composing 的绝对起点；起点已知时直接算，省一次跨进程查询。
     */
    private void restoreComposingCursor(InputConnection ic) {
        int len = buffer.length();
        if (composingCursor >= len) return;
        int start = composingStartAbs;
        if (start < 0) {
            ExtractedText et = ic.getExtractedText(new ExtractedTextRequest(), 0);
            if (et == null || et.selectionStart < 0) return;
            start = et.startOffset + et.selectionStart - len;
            composingStartAbs = start;
        }
        int pos = start + composingCursor;
        if (pos < 0) return;
        ic.setSelection(pos, pos);
    }

    /** 统一入口：合并顺序由 core 决定，外壳不再各写一套策略 */
    private static List<ImeEngine.Candidate> queryAll(ImeEngine e, String q) {
        return e.queryUnified(q, CANDIDATE_LIMIT);
    }

    private static boolean isLetters(String s) {
        if (s.isEmpty()) return false;
        for (int i = 0; i < s.length(); ++i) {
            char c = s.charAt(i);
            if (c < 'a' || c > 'z') return false;
        }
        return true;
    }

    private void commitCandidate(int index) {
        if (index < 0 || index >= candidates.size()) return;
        ImeEngine.Candidate cand = candidates.get(index);

        /* 空缓冲时候选栏里的唯一内容就是剪贴板：直接整段粘贴 */
        if (buffer.length() == 0) {
            if (!pendingClip.isEmpty() && cand.word.equals(clipLabel(pendingClip))) {
                pasteClip();
            }
            return;
        }

        /* pinyin_len 为负 = 这段拼音不是该词的真拼音（Prefix 扩展、拼错纠正、
           模糊命中）。上屏照样按绝对值吃掉字母，但绝不学词——否则选一次
           「东四用」就把 dongsitong→东四用 钉进用户词库，越错越深。 */
        final boolean learnable = cand.pinyinLen >= 0;
        int consume = cand.pinyinLen;
        if (consume < 0) consume = -consume;
        if (consume <= 0) consume = buffer.length();
        consume = Math.min(consume, buffer.length());
        if (consume <= 0) return;

        String pinyin = buffer.substring(0, consume).toLowerCase(Locale.ROOT);
        /* 记录这次选中的词，回退键要按词整体撤销（不是逐字母删拼音） */
        committedWords.add(new CommittedWord(cand.word, pinyin));
        ImeEngine e = engine;
        if (e != null) {
            /* 整串上屏的字母输入按声母整句学习（会逐词记 bigram，
               合法全拼时核心内部自动退化为普通学词）。
               单字除外：选最后一个单字（比如「五」+「开」的「开」）也会
               consume==整串，但它属于逐字拼词的最后一环，得走普通学词并
               继续自动成词，不能当整句把组合链断掉。 */
            boolean abbrevHit = false;
            if (learnable) {
                abbrevHit = consume == buffer.length() && isLetters(pinyin)
                        && cand.word.codePointCount(0, cand.word.length()) >= 2;
                if (abbrevHit) {
                    e.learnAbbrevSentence(pinyin, cand.word);
                } else {
                    e.learn(pinyin, cand.word, 1.0f);
                }
            }
            /* 自动成词（累积式）：同一个 composition 里连续选的字/词，累积拼成
               整词学习。逐字选「董」+「思」+「佟」，最后把「董思佟」整体学成
               dongsitong→董思佟，下次直接打出。只学 2~4 字的整词，超过 4 字
               已经是一句话，学进去只会污染候选。 */
            if (learnable && !abbrevHit) {
                String comboWord = (lastCommitWord == null ? "" : lastCommitWord)
                        + cand.word;
                String comboPy = (lastCommitPinyin == null ? "" : lastCommitPinyin)
                        + pinyin;
                int chars = comboWord.codePointCount(0, comboWord.length());
                if (chars == 1) {
                    /* 第一个字：只记链，先不学（单字已由 e.learn 记过） */
                    lastCommitWord = comboWord;
                    lastCommitPinyin = comboPy;
                } else if (chars <= 4 && comboPy.length() <= 32) {
                    lastCommitWord = comboWord;
                    lastCommitPinyin = comboPy;
                    e.learn(comboPy, comboWord, 1.0f);
                } else {
                    lastCommitWord = null;
                    lastCommitPinyin = null;
                }
            } else {
                /* 不学的候选（拼音对不上）/整句上屏：组合链到此为止 */
                lastCommitWord = null;
                lastCommitPinyin = null;
            }
        }

        InputConnection ic = getCurrentInputConnection();
        if (ic != null) ic.commitText(cand.word, 1);

        buffer.delete(0, consume);
        composingCursor = Math.max(0, composingCursor - consume);
        composingStartAbs = -1;   /* 前缀已上屏，composing 起点右移，旧坐标作废 */
        candidates = Collections.emptyList();

        if (buffer.length() > 0) {
            refresh();
        } else {
            /* 整串选完，composition 结束：自动成词链到此为止 */
            lastCommitWord = null;
            lastCommitPinyin = null;
            if (ic != null) {
                ic.setComposingText("", 1);
                ic.finishComposingText();
            }
            if (keyboard != null) {
                keyboard.setComposing("");
                keyboard.setCandidates(candidates);
            }
        }
    }

    private void commitRaw() {
        InputConnection ic = getCurrentInputConnection();
        if (buffer.length() > 0 && ic != null) {
            ic.commitText(buffer.toString(), 1);
        }
        /* 直接上屏（回车/标点/切换中英），选词链被打断 */
        lastCommitWord = null;
        lastCommitPinyin = null;
        committedWords.clear();
        buffer.setLength(0);
        composingCursor = 0;
        composingStartAbs = -1;
        candidates = Collections.emptyList();
        if (ic != null) {
            ic.setComposingText("", 1);
            ic.finishComposingText();
        }
        refresh();   /* 回到空缓冲：如果剪贴板有内容就把它挂回候选栏 */
    }

    /** 空缓冲时点击候选：整段粘贴，并记下这份内容 */
    private void pasteClip() {
        final String text = pendingClip;
        /* 关键顺序：先把这条标记为「已粘贴」，再上屏。
           commitText 可能同步触发 refresh，若标记晚于上屏，
           refresh 会把同一条剪贴板又挂回候选栏，表现为「要点两次才消失」。 */
        lastPastedClip = text;
        lastPastedClipTs = pendingClipTs;
        try {
            getSharedPreferences("dapeng_ime", MODE_PRIVATE).edit()
                    .putString("last_pasted_clip", text).apply();
        } catch (Throwable ignored) {
        }
        pendingClip = "";
        candidates = Collections.emptyList();
        if (keyboard != null) {
            keyboard.setComposing("");
            keyboard.setCandidates(candidates);
        }
        InputConnection ic = getCurrentInputConnection();
        if (ic != null) ic.commitText(text, 1);
    }

    /** 当前剪贴板里可展示的文本；粘贴过的那条（同文本或同一次剪贴板事件）不显示。
        比较和保存都用完整文本——绝不能先截断再存，否则长文本粘贴后
        完整串与截断串永远不相等，会反复挂回候选栏（且粘贴只剩前 500 字）。
        候选栏显示由 clipLabel 截到 12 字，巨型剪贴板也不会撑爆界面。 */
    private String currentClipCandidate() {
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm == null || !cm.hasPrimaryClip()) return "";
        ClipData clip = cm.getPrimaryClip();
        if (clip == null || clip.getItemCount() == 0) return "";
        ClipDescription desc = clip.getDescription();
        final long ts = desc != null ? desc.getTimestamp() : -1L;
        /* 同一次剪贴板事件（时间戳相同）已经粘贴过：即便读取到的文本被系统
           或目标应用改写过一点，也不用再挂出来。 */
        if (ts >= 0 && ts == lastPastedClipTs) return "";
        CharSequence cs = clip.getItemAt(0).coerceToText(this);
        if (cs == null) return "";
        String s = cs.toString().trim();
        if (s.isEmpty() || s.equals(lastPastedClip)) return "";
        pendingClipTs = ts;
        return s;
    }

    /** 候选栏用整行显示，给足长度，超出由 TextView 自己省略 */
    private static String clipLabel(String s) {
        final int max = 200;
        if (s.codePointCount(0, s.length()) <= max) return s;
        return s.substring(0, s.offsetByCodePoints(0, max)) + "…";
    }
}
