package com.dapeng.ime;

import android.Manifest;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.inputmethodservice.InputMethodService;
import android.os.Handler;
import android.os.HandlerThread;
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
            "bigram_seed.bin", "word_bigram.bin", "word_trigram.bin",
            "word_unigram.bin"
    };
    /* 词典副本的版本标记。改这里 = 下次启动把 assets 重新解压一遍。
       升级到 .v4：早期版本可能留下被截断/写了一半的词典副本，读错位会产出
       「0js」这种拉丁垃圾抢在候选第一位——重新拷一份干净的。 */
    private static final String ASSET_VERSION = ".v7";
    /* 无词候选时要逐字铺开同音字，16 条会截断后面的单字；候选栏可横向滚动 */
    private static final int CANDIDATE_LIMIT = 64;

    private volatile ImeEngine engine;
    private volatile boolean destroyed = false;
    private boolean chineseMode = true;
    /** 键盘布局：设置页写 layout_mode，onCreate 读进来，onCreateInputView 生效 */
    private int layoutMode = KeyboardLayout.LAYOUT_26;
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

    /* 候选查询专用后台线程：串行查询，主线程只更新 preedit 与显示 */
    private HandlerThread queryThread;
    private Handler queryHandler;
    /** 查询代号：主线程每次状态变化 ++；后端任务只在仍是最新代号时才执行/回填 */
    private int querySeq = 0;
    /** 最新一次请求的代号（后台线程可读） */
    private volatile int latestQuerySeq = 0;
    /** 已经应用到界面与 core 会话候选表的代号；与 latestQuerySeq 相等表示候选新鲜 */
    private int appliedSeq = -1;
    /** 主线程在选词/空格前等待后台结果的同步槽 */
    private final Object queryResultLock = new Object();
    private int doneSeq = -1;
    private List<ImeEngine.Candidate> doneResult;

    private KeyboardLayout keyboard;
    /** 输入法逻辑全在 core 会话里；本类只做系统事件与显示 */
    private ImeSession session;
    private final StringBuilder buffer = new StringBuilder();
    /** 光标在 buffer 里的插入位置（0..length）：退格删光标前、字母插光标处 */
    private int composingCursor = 0;
    /** composing 区域在输入框里的绝对起点；-1 表示未知（会重新查询） */
    private int composingStartAbs = -1;
    /** 本次 composition 里已经真正 commit 进输入框的字符数。
     *  core 结束时返回的是「已选词 + 剩余拼音」整串，逐次上屏时必须扣掉这段，
     *  否则 abc 选两次会打成 ab + abc = ababc。 */
    private int committedShownChars = 0;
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
        /* 键盘布局：26 键 / 九宫格 / 声韵双拼。设置页写，这里读；改了布局回键盘时生效 */
        layoutMode = readLayoutMode();
        /* 复制了新内容时，如果用户还没开始打字，立刻把剪贴板挂到候选栏 */
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm != null) {
            cm.addPrimaryClipChangedListener(() ->
                    new Handler(Looper.getMainLooper()).post(() -> {
                        if (buffer.length() == 0) refresh();
                    }));
        }
        /* 候选查询线程先起好：onCreate 之后随时可能有按键进来 */
        HandlerThread qt = new HandlerThread("dapeng-query");
        qt.start();
        queryThread = qt;
        queryHandler = new Handler(qt.getLooper());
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
        keyboard.setLayoutMode(layoutMode);
        keyboard.setComposing(buffer.toString());
        keyboard.setCandidates(candidates);
        updateShiftUi();
        return keyboard;
    }

    @Override
    public void onStartInputView(EditorInfo info, boolean restarting) {
        super.onStartInputView(info, restarting);
        /* 布局开关要能立刻生效：service 是常驻的，onCreate 一辈子只跑一次，
           不在这里补同步，用户拨了开关得杀进程才看得见变化。 */
        syncLayoutMode();
        if (keyboard != null) keyboard.cancelTouches();
        if (session != null) session.reset();
        buffer.setLength(0);
        composingCursor = 0;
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
        cancelPendingQuery();
        buffer.setLength(0);
        composingCursor = 0;
        candidates = Collections.emptyList();
        ImeEngine e = engine;
        if (e != null) e.breakContext();
    }

    /**
     * 读当前布局偏好。新版本写 layout_mode（0 26 键 / 1 九宫格 / 2 声韵双拼）；
     * 没写过时回退旧版 t9_layout 布尔，老用户升级后原有九宫格选择不丢。
     */
    private int readLayoutMode() {
        SharedPreferences sp = getSharedPreferences("dapeng_ime", MODE_PRIVATE);
        int mode = sp.getInt("layout_mode", -1);
        if (mode < KeyboardLayout.LAYOUT_26 || mode > KeyboardLayout.LAYOUT_SY) {
            mode = sp.getBoolean("t9_layout", false)
                    ? KeyboardLayout.LAYOUT_T9 : KeyboardLayout.LAYOUT_26;
        }
        return mode;
    }

    /** 设置页改了键盘布局后，键盘再次弹出时按最新的偏好重建键位 */
    private void syncLayoutMode() {
        int mode = readLayoutMode();
        if (mode == layoutMode) return;
        layoutMode = mode;
        if (keyboard != null) keyboard.setLayoutMode(mode);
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
                        if (session != null) session.reset();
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
                if (session != null) session.reset();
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
        cancelPendingQuery();
        HandlerThread qt = queryThread;
        queryThread = null;
        queryHandler = null;
        if (qt != null) qt.quit();
        if (voice != null) voice.release();
        ImeEngine e = engine;
        engine = null;
        if (session != null) { session.close(); session = null; }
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
        cancelPendingQuery();   /* 旧引擎上的在途查询作废，结果不能再回填 */
        ImeEngine e = engine;
        engine = null;
        if (e != null) e.close();
        if (session != null) { session.close(); session = null; }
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
        if (session != null) session.close();
        session = new ImeSession(engine);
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
        /* 缓冲/光标/模式全由 core 会话持有；这里只把字符喂进去 */
        if (session == null) return;
        session.setCursor(composingCursor);
        session.insert(String.valueOf(out));
        SyncFromCore();
        if (shiftOneShot) {
            shiftOneShot = false;
            updateShiftUi();
        }
        refresh();
    }

    @Override
    public void onSyllable(String ascii) {
        if (ascii == null || ascii.isEmpty()) return;
        if (!chineseMode) {
            /* 声韵双拼页只在中文下出现；兜底当普通文本上屏，避免丢键 */
            InputConnection ic = getCurrentInputConnection();
            if (ic != null) ic.commitText(ascii, 1);
            return;
        }
        if (session == null) return;
        session.setCursor(composingCursor);
        session.insert(ascii);
        SyncFromCore();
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
    public void onLayoutPicked(int mode) {
        if (layoutMode == mode) return;
        layoutMode = mode;
        /* 和设置页共用同一组 key（layout_mode 为主，t9_layout 兼容旧版），两边状态不会打架 */
        getSharedPreferences("dapeng_ime", MODE_PRIVATE).edit()
                .putInt("layout_mode", mode)
                .putBoolean("t9_layout", mode == KeyboardLayout.LAYOUT_T9)
                .apply();
        /* 未上屏的内容跨布局没法续用：九宫格那边是数字串、这边是拼音，留着只会
           变成一批查不到候选的死键。直接丢掉，已上屏的字不受影响。 */
        buffer.setLength(0);
        composingCursor = 0;
        candidates = Collections.emptyList();
        if (session != null) session.reset();
        if (keyboard != null) {
            keyboard.setLayoutMode(mode);
            keyboard.setComposing("");
            keyboard.setCandidates(candidates);
        }
        refresh();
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
        /* 回退决策全在 core；这里只执行它给的动作 */
        if (session == null) return;
        session.setCursor(composingCursor);
        ImeSession.BackResult r = session.backspace();
        InputConnection ic = getCurrentInputConnection();
        switch (r.kind) {
            case ImeSession.BACK_UNDO_WORD:
                SyncFromCore();
                composingStartAbs = -1;
                committedShownChars = Math.max(0, committedShownChars - r.textChars);
                if (ic != null) {
                    ic.setComposingText("", 1);
                    ic.deleteSurroundingText(r.textChars, 0);
                }
                refresh();
                break;
            case ImeSession.BACK_DELETE_PINYIN:
                SyncFromCore();
                refresh();
                break;
            case ImeSession.BACK_DELETE_TEXT:
                composingStartAbs = -1;
                if (ic != null) ic.deleteSurroundingText(1, 0);
                refresh();
                break;
            default:
                if (ic != null) ic.deleteSurroundingText(1, 0);
                break;
        }
    }

    @Override
    public void onSpace() {
        if (buffer.length() > 0) {
            if (session == null) return;
            ensureCandidatesFresh();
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
        if (session != null) session.reset();   /* 语音整段上屏后不再属于拼音选词链 */
        committedShownChars = 0;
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

    /** 把 core 会话里的缓冲/光标镜像回服务层显示字段 */
    private void SyncFromCore() {
        if (session == null) return;
        buffer.setLength(0);
        buffer.append(session.pinyin());
        composingCursor = session.cursor();
    }

    private void refresh() {
        InputConnection ic = getCurrentInputConnection();

        if (buffer.length() == 0) {
            /* 缓冲清空：作废在途/排队的查询，候选栏交回剪贴板 */
            cancelPendingQuery();
            composingCursor = 0;
            composingStartAbs = -1;
            /* composition 结束（整段上屏/被清空）：逐次上屏的前缀计数作废 */
            committedShownChars = 0;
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
            if (keyboard != null && !voiceListening) {
                keyboard.resetSyllablePending();   /* 缓冲清空：停在韵母页的话回第一页 */
                keyboard.setComposing((engine == null) ? "词库初始化中…"
                        : (chineseMode ? "" : "EN"));
                keyboard.setCandidates(candidates, !pendingClip.isEmpty());
            }
            return;
        }

        if (composingCursor > buffer.length()) composingCursor = buffer.length();
        if (composingCursor < 0) composingCursor = 0;
        if (ic != null) {
            /* setComposingText 只能把光标放到 composing 末尾（newCursorPosition=1），
               光标在中间时再单独 setSelection 放回去 */
            ic.setComposingText(buffer.toString(), 1);
            restoreComposingCursor(ic);
        }
        /* 查询挪到后台串行线程：主线程只更新 preedit，候选由查询结果回填；
           新的一次输入会让队列里还没开始的旧查询直接取消 */
        requestQuery();
        if (keyboard != null && !voiceListening) {
            /* 候选先保留上一批，等后台结果回填，避免每按一键都闪空/重置候选栏 */
            keyboard.setComposing(buffer.toString());
        }
    }

    /**
     * 提交一次后台查询（串行）。
     * 每次输入都递增代号并清掉队列里尚未开始的旧查询；后台任务开始前、
     * 写回结果前都核对代号，只要期间又有新输入就丢弃，保证只有最新输入出结果。
     */
    private void requestQuery() {
        ImeSession s = session;
        if (s == null || buffer.length() == 0) {
            cancelPendingQuery();
            return;
        }
        final int seq = ++querySeq;
        latestQuerySeq = seq;
        final String pinyin = buffer.toString();
        final int mode = s.mode();
        final Handler h = queryHandler;
        if (h == null) return;   /* 线程已回收；选词时 ensureCandidatesFresh 会主线程兜底 */
        h.removeCallbacksAndMessages(null);
        h.post(() -> runQuery(seq, s, pinyin, mode));
    }

    /** 作废当前所有查询（排队中的清掉，在途的结果回来也会被代号挡掉） */
    private void cancelPendingQuery() {
        querySeq++;
        latestQuerySeq = querySeq;
        appliedSeq = -1;
        Handler h = queryHandler;
        if (h != null) h.removeCallbacksAndMessages(null);
        synchronized (queryResultLock) {
            doneSeq = -1;
            doneResult = null;
            queryResultLock.notifyAll();
        }
    }

    /** 后台线程：串行执行快照查询（不持有会话锁，主线程可继续收键） */
    private void runQuery(int seq, ImeSession s, String pinyin, int mode) {
        if (destroyed || seq != latestQuerySeq) {
            synchronized (queryResultLock) { queryResultLock.notifyAll(); }
            return;
        }
        List<ImeEngine.Candidate> computed;
        try {
            computed = s.querySnapshot(pinyin, mode, CANDIDATE_LIMIT);
        } catch (Throwable t) {
            /* 查询线程不能因一次异常死掉：当作空结果，主线程选词时有兜底 */
            computed = Collections.emptyList();
        }
        final List<ImeEngine.Candidate> res = computed;
        synchronized (queryResultLock) {
            if (seq == latestQuerySeq) {
                doneSeq = seq;
                doneResult = res;
            }
            queryResultLock.notifyAll();
        }
        mainHandler.post(() -> deliverQueryResult(seq, res));
    }

    /** 主线程：回填后台结果（代号过期 = 期间有新输入，直接丢弃） */
    private void deliverQueryResult(int seq, List<ImeEngine.Candidate> res) {
        if (destroyed || seq != latestQuerySeq) return;
        if (appliedSeq == seq) return;   /* ensureCandidatesFresh 已经应用过 */
        if (buffer.length() == 0) return;
        applyCandidates(seq, res);
    }

    /** 主线程：把候选表同时装进 core 会话（select 用）和候选栏 */
    private void applyCandidates(int seq, List<ImeEngine.Candidate> res) {
        ImeSession s = session;
        List<ImeEngine.Candidate> list = res == null ? Collections.emptyList() : res;
        if (s != null) s.setCandidates(list);
        candidates = list;
        appliedSeq = seq;
        if (keyboard != null && !voiceListening) {
            keyboard.setCandidates(candidates, false);
        }
    }

    /**
     * 确保界面候选与 core 会话候选表对应当前缓冲。
     * 正常打字时后台已经算完直接返回；只有选词/空格来得比后台快时才在这里
     * 等最新结果（最多 150ms），仍等不到就主线程同步兜底一次。
     * 只在离散动作（空格、点候选）里调用，不参与逐键路径。
     */
    private void ensureCandidatesFresh() {
        if (session == null || buffer.length() == 0) return;
        if (appliedSeq == latestQuerySeq) return;
        /* 队列里只剩下最新那次请求（更早的已被下一次输入清掉），这里只等它 */
        int seq = latestQuerySeq;
        List<ImeEngine.Candidate> res = null;
        final long deadline = SystemClock.uptimeMillis() + 150;
        synchronized (queryResultLock) {
            while (doneSeq != seq) {
                long left = deadline - SystemClock.uptimeMillis();
                if (left <= 0) break;
                try {
                    queryResultLock.wait(left);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
            if (doneSeq == seq) res = doneResult;
        }
        if (res == null) {
            /* 后台还没轮到或超时：主线程按当前状态同步查一次（会等当前查询收尾） */
            seq = ++querySeq;
            latestQuerySeq = seq;
            synchronized (queryResultLock) {
                doneSeq = -1;
                doneResult = null;
            }
            res = session.querySnapshot(buffer.toString(), session.mode(), CANDIDATE_LIMIT);
        }
        applyCandidates(seq, res);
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

    private void commitCandidate(int index) {
        /* 空缓冲时候选栏里的唯一内容就是剪贴板：直接整段粘贴 */
        if (buffer.length() == 0) {
            if (index < 0 || index >= candidates.size()) return;
            ImeEngine.Candidate cand = candidates.get(index);
            if (!pendingClip.isEmpty() && cand.word.equals(clipLabel(pendingClip))) {
                pasteClip();
            }
            return;
        }

        /* 学词判定、成词链、缓冲推进全部在 core 会话里完成 */
        if (session == null) return;
        /* 点候选可能比后台查询快：先保证候选表对应最新缓冲，再按索引取词 */
        ensureCandidatesFresh();
        if (index < 0 || index >= candidates.size()) return;
        ImeEngine.Candidate cand = candidates.get(index);
        final String selectedWord = cand.word;
        session.setCursor(composingCursor);
        ImeSession.Result r = session.select(index);
        SyncFromCore();
        composingStartAbs = -1;
        candidates = Collections.emptyList();

        InputConnection ic = getCurrentInputConnection();
        if (r.kind == ImeSession.SEL_COMMITTED) {
            /* 只补上还没进输入框的那段：前缀在逐字选择时已经 commit 过 */
            String text = r.text;
            if (text != null && committedShownChars > 0) {
                text = committedShownChars <= text.length()
                        ? text.substring(committedShownChars) : text;
            }
            committedShownChars = 0;
            if (ic != null) {
                if (text != null && !text.isEmpty()) ic.commitText(text, 1);
                ic.setComposingText("", 1);
                ic.finishComposingText();
            }
            if (keyboard != null) {
                keyboard.resetSyllablePending();
                keyboard.setComposing("");
                keyboard.setCandidates(candidates);
            }
        } else {
            /* composition 未结束：本次选中的词上屏，剩余拼音继续组字 */
            if (ic != null) ic.commitText(selectedWord, 1);
            committedShownChars += selectedWord.length();
            refresh();
        }
    }

    private void commitRaw() {
        if (session == null) return;
        ImeSession.Result r = session.commitRaw();
        SyncFromCore();
        composingStartAbs = -1;
        candidates = Collections.emptyList();
        InputConnection ic = getCurrentInputConnection();
        String text = r.text;
        if (text != null && committedShownChars > 0) {
            text = committedShownChars <= text.length()
                    ? text.substring(committedShownChars) : text;
        }
        committedShownChars = 0;
        if (text != null && !text.isEmpty() && ic != null) {
            ic.commitText(text, 1);
        }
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
