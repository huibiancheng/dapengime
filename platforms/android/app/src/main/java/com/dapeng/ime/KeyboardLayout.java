package com.dapeng.ime;

import android.content.Context;
import android.graphics.Color;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.graphics.drawable.StateListDrawable;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * 纯代码绘制的九宫格键盘：顶部候选栏 + 四行按键。
 * 不依赖任何布局 XML 或 AndroidX，便于在不同宿主里复用。
 */
public class KeyboardLayout extends LinearLayout {

    public interface Listener {
        void onLetter(char c);
        /** 声韵双拼：一次送入一个完整拼音音节（声母 + 韵母，或零声母韵母） */
        void onSyllable(String ascii);
        void onBackspace();
        void onSpace();
        void onEnter();
        void onPunct(String text);
        void onCandidate(int index);
        void onShift();
        void onShiftLong();
        void onToggleLang();
        /**
         * 长按中/英弹出的布局菜单里选了某个布局（LAYOUT_26 / LAYOUT_T9 / LAYOUT_SY）。
         * 外壳负责持久化并重建键位——键盘自己不写偏好，免得两处状态打架。
         */
        void onLayoutPicked(int layoutMode);
    }

    private static final String[] ROW1 = {
            "q", "w", "e", "r", "t", "y", "u", "i", "o", "p"
    };
    private static final String[] ROW2 = {
            "a", "s", "d", "f", "g", "h", "j", "k", "l"
    };
    private static final String[] ROW3 = {
            "z", "x", "c", "v", "b", "n", "m"
    };
    /** Q-P 行键帽上的数字角标（长按输入） */
    private static final String[] ROW1_HINTS = {
            "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
    /** A-L 行键帽上的符号角标（长按输入） */
    private static final String[] ROW2_HINTS = {
            "~", "@", "#", "!", "%", "&", "*", "(", ")"};
    /** Z-M 行键帽上的符号角标（长按输入） */
    private static final String[] ROW3_HINTS = {
            "`", "/", "-", "=", ":", ";", "?"};
    /**
     * A-L 行左右各留的空位权重。
     * 这一行只有 9 个字母，若按 9 等分，键会比上下两行明显宽；
     * 留出 0.5+0.5 后整行仍是 10 格，键宽与 Q-P 行完全一致，和百度输入法一致。
     */
    private static final float ROW2_SIDE = 0.5f;

    /** 标点跟随中英模式：英文模式必须是 ASCII，否则英文输入会打出全角逗号 */
    private static final String[] PUNCT_BOTTOM_CN = {"，", "。"};
    private static final String[] PUNCT_BOTTOM_EN = {",", "."};
    /* 符号页每行固定 10 个键，键宽才和字母页一致（上一版把 A-L 行撑大的教训）。
       "/" 放在第二行第三格，"\" 放在第三行末格，中英两套位置对齐；
       原来的 ￥ 与「‘」让位——￥ 用得少，左单引号有双引号可替代。 */
    private static final String[] SYM_ROW2_CN = {
            "@", "#", "/", "%", "&", "*", "（", "）", "-", "+"};
    private static final String[] SYM_ROW2_EN = {
            "@", "#", "/", "%", "&", "*", "(", ")", "-", "+"};
    private static final String[] SYM_ROW3_CN = {
            "、", "。", "，", "？", "！", "：", "；", "“", "”", "\\"};
    private static final String[] SYM_ROW3_EN = {
            ",", ".", "?", "!", ":", ";", "\"", "'", "\\", "~"};
    /**
     * 符号页第 4 行：补齐常用但前三行放不下的符号。
     * 中文行给书名号/方头括号/省略号/破折号/人民币，英文行给括号族与下划线。
     */
    private static final String[] SYM_ROW4_CN = {
            "《", "》", "【", "】", "…", "—", "￥", "_", "=", "|"};
    private static final String[] SYM_ROW4_EN = {
            "{", "}", "[", "]", "<", ">", "|", "_", "=", "$"};
    /**
     * 符号页第二屏（符号页左滑进来）：圈号、中文括号、货币、数学与特殊符号。
     * 与中英模式无关，两边内容一致——到这里找的都是生僻符号。
     */
    private static final String[] SYM2_ROW1 = {
            "①", "②", "③", "④", "⑤", "⑥", "⑦", "⑧", "⑨", "⑩"};
    private static final String[] SYM2_ROW2 = {
            "〈", "〉", "〔", "〕", "「", "」", "『", "』", "·", "％"};
    private static final String[] SYM2_ROW3 = {
            "€", "£", "¥", "¢", "±", "×", "÷", "≠", "≤", "≥"};
    private static final String[] SYM2_ROW4 = {
            "°", "℃", "§", "©", "®", "™", "∞", "≈", "√", "‰"};

    private final Listener listener;
    private final float density;
    private final LinearLayout candidateRow;
    private final HorizontalScrollView candidateScroll;
    private final LinearLayout keyArea;
    /** 候选太多时展开多行（隐藏键盘），右侧箭头切换 */
    private final TextView expandKey;
    /** 剪贴板整条候选：占满整行，左右留白 */
    private final TextView clipChip;
    /** 长按中/英弹出的布局菜单（占候选栏那一行，不用 PopupWindow：IME 窗口里更稳） */
    private final LinearLayout layoutPicker;
    private TextView picker26Key;
    private TextView picker9Key;
    private TextView pickerSyKey;
    private boolean pickerShown = false;
    private final ScrollView expandScroll;
    private final CandidateGrid expandGrid;
    private boolean expanded = false;
    private List<ImeEngine.Candidate> lastCandidates = Collections.emptyList();
    /** 候选栏 TextView 复用池：避免每次按键新建/销毁几十个视图 */
    private final List<TextView> candidatePool = new ArrayList<>();
    /** 候选样式 TextView 的标记（用于回收时区分状态行） */
    private static final String CAND_TAG = "cand";
    /** 超过这个数量才显示展开箭头（一行大约放得下 6~7 个词） */
    private static final int EXPAND_THRESHOLD = 8;
    /** 展开面板按几列平分宽度：单字候选也占满一格，不再是细长条不好按 */
    private static final int EXPAND_COLUMNS = 6;
    private final List<TextView> letterViews = new ArrayList<>();
    private TextView shiftKey;
    private String composing = "";
    /** 布局模式：26 键全键盘 / 9 键九宫格 / 声韵双拼（声母 + 韵母两页） */
    public static final int LAYOUT_26 = 0;
    public static final int LAYOUT_T9 = 1;
    public static final int LAYOUT_SY = 2;

    /** 当前页：0 字母 / 1 符号 / 2 数字 / 3 九宫格 / 4 符号第二屏 / 5 声韵双拼 */
    private static final int PAGE_LETTERS = 0;
    private static final int PAGE_SYMBOLS = 1;
    private static final int PAGE_NUMBERS = 2;
    private static final int PAGE_T9 = 3;
    /** 符号页第二屏：在符号页左滑进入，右滑回第一屏 */
    private static final int PAGE_SYMBOLS2 = 4;
    /** 声韵双拼页：syInitial == null 显示声母 + 零声母韵母；否则显示该声母可拼韵母 */
    private static final int PAGE_SY = 5;
    private int page = PAGE_LETTERS;
    private int layoutMode = LAYOUT_26;
    /** 声韵双拼：已经点下、正在等韵母的声母；null 表示第一页（选声母） */
    private String syInitial = null;

    /** 九宫格键位：2..9 键上的字母；0/1 是标点位 */
    private static final String[] T9_LETTERS = {
            "", "", "ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ"
    };
    private boolean chinese = true;
    private boolean shiftOneShot = false;
    private boolean caps = false;

    /** 长按连删 */
    private final Handler repeatHandler = new Handler(Looper.getMainLooper());
    private Runnable repeatRunnable;

    /** 统一触摸分发用的按键表：view -> 行为 */
    private static final class KeyAction {
        final Runnable tap, longPress, longRelease;
        /** 按下即触发并连发（退格），不等到抬起 */
        final boolean repeat;

        KeyAction(Runnable tap, Runnable longPress, Runnable longRelease) {
            this(tap, longPress, longRelease, false);
        }

        KeyAction(Runnable tap, Runnable longPress, Runnable longRelease, boolean repeat) {
            this.tap = tap;
            this.longPress = longPress;
            this.longRelease = longRelease;
            this.repeat = repeat;
        }
    }

    private final java.util.LinkedHashMap<View, KeyAction> keyActions = new java.util.LinkedHashMap<>();

    /**
     * 每根手指各自的触摸状态。快速输入时两根手指经常短暂重叠
     * （上一键还没抬起，下一键已经按下），必须按 pointerId 分别跟踪，
     * 否则后来的 ACTION_POINTER_DOWN 会被整段忽略，表现就是“按键漏打”。
     */
    private static final class PointerState {
        final int id;
        final float downRawX, downRawY;
        View key;
        boolean longFired;
        /** 该手指按在连发键（退格）上 */
        boolean repeating;
        Runnable longFire;

        PointerState(int id, float x, float y, View key) {
            this.id = id;
            this.downRawX = x;
            this.downRawY = y;
            this.key = key;
        }
    }

    private final java.util.LinkedHashMap<Integer, PointerState> pointers =
            new java.util.LinkedHashMap<>();
    /** 本次手势是否由键盘按键接管（DOWN 命中按键才接管） */
    private boolean capturing;
    /** 本次手势已判定为左右滑动（符号页翻屏），抬起时不再上屏 */
    private boolean swiped;
    /** 正在连发的退格指针 id（-1 表示没有） */
    private int repeatPointerId = -1;

    public KeyboardLayout(Context context, Listener listener) {
        super(context);
        this.listener = listener;
        this.density = context.getResources().getDisplayMetrics().density;

        setOrientation(VERTICAL);
        setBackgroundColor(Color.rgb(232, 235, 241));
        setPadding(0, px(4), 0, px(4));

        HorizontalScrollView scroll = new HorizontalScrollView(context);
        scroll.setHorizontalScrollBarEnabled(false);
        candidateScroll = scroll;
        candidateRow = new LinearLayout(context);
        candidateRow.setOrientation(HORIZONTAL);
        candidateRow.setGravity(Gravity.CENTER_VERTICAL);
        scroll.addView(candidateRow,
                new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT));

        /* 候选栏 = 横向滚动 + 右侧展开箭头 */
        LinearLayout bar = new LinearLayout(context);
        bar.setOrientation(HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.addView(scroll, new LinearLayout.LayoutParams(0,
                LayoutParams.MATCH_PARENT, 1f));
        expandKey = new TextView(context);
        expandKey.setText("▼");
        expandKey.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        expandKey.setTextColor(Color.rgb(96, 102, 116));
        expandKey.setGravity(Gravity.CENTER);
        expandKey.setVisibility(GONE);
        expandKey.setOnClickListener(v -> toggleExpand());
        bar.addView(expandKey, new LinearLayout.LayoutParams(px(34),
                LayoutParams.MATCH_PARENT));

        /* 剪贴板整条：和候选区同样占满剩余宽度，单行，超出省略 */
        clipChip = new TextView(context);
        clipChip.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        clipChip.setTextColor(Color.rgb(28, 30, 36));
        clipChip.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        clipChip.setSingleLine(true);
        clipChip.setEllipsize(TextUtils.TruncateAt.END);
        clipChip.setPadding(px(14), 0, px(14), 0);
        clipChip.setBackground(roundRect(Color.WHITE, px(8)));
        clipChip.setVisibility(GONE);
        clipChip.setOnClickListener(v -> listener.onCandidate(0));
        LinearLayout.LayoutParams chipLp = new LinearLayout.LayoutParams(0,
                LayoutParams.MATCH_PARENT, 1f);
        chipLp.setMargins(px(4), px(4), px(4), px(4));
        bar.addView(clipChip, chipLp);

        /* 布局菜单也占这一行：长按中/英时顶掉候选显示，点选项立刻换布局。
           不用 PopupWindow —— 输入法窗口里弹窗的 window token 各机型表现不一，
           塞进候选栏最稳，也不挡键盘。 */
        layoutPicker = buildLayoutPicker();
        bar.addView(layoutPicker, new LinearLayout.LayoutParams(0,
                LayoutParams.MATCH_PARENT, 1f));

        addView(bar, new LayoutParams(LayoutParams.MATCH_PARENT, px(50)));

        keyArea = new LinearLayout(context);
        keyArea.setOrientation(VERTICAL);
        keyArea.setPadding(px(4), 0, px(4), 0);
        addView(keyArea, new LayoutParams(LayoutParams.MATCH_PARENT,
                LayoutParams.WRAP_CONTENT));
        buildKeys();

        /* 展开的多行候选：占住键盘原来的高度，选中后收起 */
        expandGrid = new CandidateGrid(context, px(54), 0);
        expandScroll = new ScrollView(context);
        expandScroll.setFillViewport(true);
        expandScroll.setBackgroundColor(Color.rgb(232, 235, 241));
        expandScroll.addView(expandGrid, new FrameLayout.LayoutParams(
                LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT));
        expandScroll.setVisibility(GONE);
        addView(expandScroll, new LayoutParams(LayoutParams.MATCH_PARENT, 0));

        setCandidates(Collections.emptyList());
    }

    /** 按当前页重建按键区（字母 / 符号 / 数字） */
    private void buildKeys() {
        /* 重建前作废旧手势：否则另一根手指还按着旧键时，
           抬起会落到重建后的新键上，打出多余的字符 */
        cancelTouches();
        keyArea.removeAllViews();
        keyActions.clear();
        letterViews.clear();
        shiftKey = null;
        if (page == PAGE_SYMBOLS) {
            /* 符号页四行：数字 / ASCII 符号 / 标点 / 补充符号。
               行高压到 46dp，四行加底行 242dp，与字母页 232dp 只差 10dp，
               切到符号页时键盘不会明显变高（字母页仍是 58dp） */
            keyArea.addView(buildSymbolRow(new String[]{
                    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"}), rowParams(46));
            keyArea.addView(buildSymbolRow(chinese ? SYM_ROW2_CN : SYM_ROW2_EN),
                    rowParams(46));
            keyArea.addView(buildSymbolRow(chinese ? SYM_ROW3_CN : SYM_ROW3_EN),
                    rowParams(46));
            keyArea.addView(buildSymbolRow(chinese ? SYM_ROW4_CN : SYM_ROW4_EN),
                    rowParams(46));
            keyArea.addView(buildSymbolBottomRow(), rowParams());
        } else if (page == PAGE_SYMBOLS2) {
            /* 第二屏不随中英切换：这里是圈号、货币、数学符号 */
            keyArea.addView(buildSymbolRow(SYM2_ROW1), rowParams(46));
            keyArea.addView(buildSymbolRow(SYM2_ROW2), rowParams(46));
            keyArea.addView(buildSymbolRow(SYM2_ROW3), rowParams(46));
            keyArea.addView(buildSymbolRow(SYM2_ROW4), rowParams(46));
            keyArea.addView(buildSymbolBottomRow(), rowParams());
        } else if (page == PAGE_NUMBERS) {
            /* 大数字键盘：左侧一列运算符，右侧 3×3 数字，底行 符/返回/0/空格/回车 */
            keyArea.addView(buildNumberRow(new String[]{"+", "1", "2", "3"},
                    "⌫", true), rowParams());
            keyArea.addView(buildNumberRow(new String[]{"-", "4", "5", "6"},
                    ".", false), rowParams());
            keyArea.addView(buildNumberRow(new String[]{"*", "7", "8", "9"},
                    "/", false), rowParams());
            keyArea.addView(buildNumberBottomRow(), rowParams());
        } else if (page == PAGE_T9) {
            keyArea.addView(buildT9Row(1, 2, 3), rowParams());
            keyArea.addView(buildT9Row(4, 5, 6), rowParams());
            keyArea.addView(buildT9Row(7, 8, 9), rowParams());
            keyArea.addView(buildT9BottomRow(), rowParams());
        } else if (page == PAGE_SY && chinese) {
            if (syInitial == null) buildSyInitialKeys();
            else buildSyFinalKeys();
        } else {
            /* 与百度输入法同构：数字并进 Q-P 行的角标，不再单独占一行。
               A-L 行只有 9 个键，左右各留半格空位，键宽才和上下两行一致，
               否则这一行会把键撑大、看着比上下行胖一圈 */
            keyArea.addView(buildLetterRow(ROW1, ROW1_HINTS, 0f), rowParams());
            keyArea.addView(buildLetterRow(ROW2, ROW2_HINTS, ROW2_SIDE), rowParams());
            keyArea.addView(buildLetterRowZxc(), rowParams());
            keyArea.addView(buildBottomRow(), rowParams());
            setShiftState(shiftOneShot, caps);
        }
    }

    /**
     * 切换键盘布局：26 键全键盘 / 九宫格 / 声韵双拼。
     * 九宫格与声韵双拼在英文模式下都退回 26 键字母（英文要直接上屏字母，
     * 数字键和声母韵母键都没法区分大小写），切回中文自动恢复原布局。
     */
    public void setLayoutMode(int mode) {
        if (mode < LAYOUT_26 || mode > LAYOUT_SY) mode = LAYOUT_26;
        if (layoutMode == mode) return;
        layoutMode = mode;
        syInitial = null;
        page = mode == LAYOUT_T9 ? PAGE_T9
                : mode == LAYOUT_SY ? PAGE_SY : PAGE_LETTERS;
        buildKeys();
    }

    public int getLayoutMode() { return layoutMode; }

    /** 声韵双拼：清掉还没选韵母的声母，回到第一页（缓冲清空/切换页面时调用） */
    public void resetSyllablePending() {
        if (syInitial == null) return;
        syInitial = null;
        if (page == PAGE_SY) buildKeys();
    }

    /** 声韵双拼等韵母页当前选中的声母；null 表示第一页（测试/外壳查询用） */
    public String pendingInitial() { return syInitial; }

    /** 候选栏内容；index 与传入列表下标一致 */
    public void setCandidates(List<ImeEngine.Candidate> candidates) {
        setCandidates(candidates, false);
    }

    /** fillRow=true 时把唯一的候选（剪贴板）拉满整行，左右留白 */
    public void setCandidates(List<ImeEngine.Candidate> candidates, boolean fillRow) {
        /* 刷新候选时把布局菜单收掉：否则剪贴板变化之类的后台刷新
           会把候选塞回菜单底下，出现两层叠在一起。 */
        if (pickerShown) {
            pickerShown = false;
            layoutPicker.setVisibility(GONE);
        }
        lastCandidates = candidates == null
                ? Collections.<ImeEngine.Candidate>emptyList()
                : new ArrayList<>(candidates);
        collapse();   /* 换一批候选先回到单行 */
        recycleCandidates();
        candidateScroll.scrollTo(0, 0);   /* 选完/换词后回到最左 */

        /* 剪贴板整条：用专门占满宽度的 TextView，不走横向滚动列表 */
        if (fillRow && lastCandidates.size() == 1) {
            clipChip.setText(lastCandidates.get(0).word);
            clipChip.setVisibility(VISIBLE);
            candidateScroll.setVisibility(GONE);
            expandKey.setVisibility(GONE);
            return;
        }
        clipChip.setVisibility(GONE);
        candidateScroll.setVisibility(VISIBLE);

        expandKey.setVisibility(lastCandidates.size() > EXPAND_THRESHOLD
                ? VISIBLE : GONE);
        if (lastCandidates.isEmpty()) {
            if (!composing.isEmpty()) {
                candidateRow.addView(makeStatus(composing));
            }
            return;
        }
        for (int i = 0; i < lastCandidates.size(); ++i) {
            final int index = i;
            TextView tv = obtainCandidateView();
            tv.setText(lastCandidates.get(i).word);
            tv.setOnClickListener(v -> listener.onCandidate(index));
            candidateRow.addView(tv);
        }
    }

    /** 从复用池取一个候选 TextView；池空时新建并套好样式 */
    private TextView obtainCandidateView() {
        TextView tv;
        if (!candidatePool.isEmpty()) {
            tv = candidatePool.remove(candidatePool.size() - 1);
        } else {
            tv = new TextView(getContext());
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
            tv.setTextColor(Color.rgb(28, 30, 36));
            tv.setGravity(Gravity.CENTER);
            tv.setPadding(px(14), 0, px(14), 0);
            tv.setBackground(roundRect(Color.WHITE, px(8)));
            tv.setTag(CAND_TAG);
            LayoutParams lp = new LayoutParams(
                    LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT);
            lp.setMargins(px(4), px(4), px(4), px(4));
            tv.setLayoutParams(lp);
        }
        return tv;
    }

    /** 把候选栏里的候选 TextView 放回复用池并清空（状态行不回收） */
    private void recycleCandidates() {
        for (int i = candidateRow.getChildCount() - 1; i >= 0; --i) {
            View v = candidateRow.getChildAt(i);
            if (v instanceof TextView && CAND_TAG.equals(v.getTag())) {
                candidatePool.add((TextView) v);
            }
        }
        candidateRow.removeAllViews();
    }

    /** 展开/收起多行候选：展开时隐藏键盘，用候选占满原键盘高度 */
    private void toggleExpand() {
        if (expanded) {
            collapse();
            return;
        }
        if (lastCandidates.isEmpty()) return;
        expanded = true;

        expandGrid.removeAllViews();
        int inset = px(3);
        /* 单字候选原来只有文字那么宽（约 30dp），手指很难点中。给每个候选
           兜一个最小宽度：面板宽度按 EXPAND_COLUMNS 列平分，字数少的词也
           占满整格，触摸面积不小于 48dp 的系统标准。 */
        int avail = getWidth() - getPaddingLeft() - getPaddingRight();
        int minW = avail > 0 ? avail / EXPAND_COLUMNS - inset * 2 : px(60);
        if (minW < px(48)) minW = px(48);
        for (int i = 0; i < lastCandidates.size(); ++i) {
            final int index = i;
            TextView tv = new TextView(getContext());
            tv.setText(lastCandidates.get(i).word);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
            tv.setTextColor(Color.rgb(28, 30, 36));
            tv.setGravity(Gravity.CENTER);
            tv.setSingleLine(true);
            tv.setMinWidth(minW);
            tv.setPadding(px(6), 0, px(6), 0);
            tv.setBackground(roundRect(Color.WHITE, px(8)));
            tv.setOnClickListener(v -> {
                collapse();
                listener.onCandidate(index);
            });
            ViewGroup.MarginLayoutParams lp = new ViewGroup.MarginLayoutParams(
                    LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT);
            lp.setMargins(inset, inset, inset, inset);
            expandGrid.addView(tv, lp);
        }

        int h = keyArea.getHeight();
        if (h <= 0) h = px(240);
        LayoutParams lp = (LayoutParams) expandScroll.getLayoutParams();
        lp.height = h;
        expandScroll.setLayoutParams(lp);
        keyArea.setVisibility(GONE);
        expandScroll.setVisibility(VISIBLE);
        expandKey.setText("▲");
    }

    private void collapse() {
        if (!expanded) {
            expandKey.setText("▼");
            return;
        }
        expanded = false;
        keyArea.setVisibility(VISIBLE);
        expandScroll.setVisibility(GONE);
        expandKey.setText("▼");
    }

    /** 当前正在输入的拼音（候选为空时也显示出来） */
    public void setComposing(String text) {
        composing = text == null ? "" : text;
    }

    /** Shift 只影响大小写，不切换中英；caps 为连续大写 */
    public void setShiftState(boolean oneShot, boolean caps) {
        this.shiftOneShot = oneShot;
        this.caps = caps;
        boolean upper = oneShot || caps;
        if (shiftKey != null) {
            shiftKey.setText(caps ? "⇪" : "⇧");
            shiftKey.setBackground(upper
                    ? keyBg(Color.rgb(198, 219, 255), Color.rgb(178, 199, 235), 8)
                    : keyBg(Color.rgb(221, 225, 232), Color.rgb(203, 209, 219), 8));
        }
        for (TextView v : letterViews) {
            String base = (String) v.getTag();
            if (base != null) {
                v.setText(upper ? base.toUpperCase(Locale.ROOT) : base);
            }
        }
    }

    private View makeStatus(String text) {
        TextView tv = new TextView(getContext());
        tv.setText(text);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        tv.setTextColor(Color.rgb(120, 126, 140));
        tv.setPadding(px(12), 0, px(12), 0);
        return tv;
    }

    /** 字母行：键帽左上角带数字/符号角标，长按输入角标。
        sideWeight > 0 时左右各留这么多权重的空位（A-L 行留 0.5，凑满 10 格） */
    private LinearLayout buildLetterRow(String[] keys, String[] hints, float sideWeight) {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        if (sideWeight > 0f) row.addView(makeSpacer(sideWeight));
        for (int i = 0; i < keys.length; ++i) {
            final char c = keys[i].charAt(0);
            final String hint = hints[i];
            TextView main = newKeyView(keys[i]);
            main.setTag(keys[i]);
            bindKey(main, () -> listener.onLetter(c), () -> listener.onPunct(hint));
            letterViews.add(main);
            row.addView(wrapWithHint(main, hint, 1f));
        }
        if (sideWeight > 0f) row.addView(makeSpacer(sideWeight));
        return row;
    }

    /** 透明占位：只吃宽度，不响应触摸（点在空位上什么都不发生，和百度一致） */
    private View makeSpacer(float weight) {
        View v = new View(getContext());
        v.setLayoutParams(new LayoutParams(0, LayoutParams.MATCH_PARENT, weight));
        return v;
    }

    /** 第三行：Shift(1.5) + zxcvbnm(7) + 退格(1.5) = 10，键宽和另外两行一致 */
    private LinearLayout buildLetterRowZxc() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        shiftKey = makeFuncKey("⇧", 1.5f, listener::onShift);
        bindKey(shiftKey, listener::onShift, listener::onShiftLong);
        row.addView(shiftKey);
        for (int i = 0; i < ROW3.length; ++i) {
            final char c = ROW3[i].charAt(0);
            final String hint = ROW3_HINTS[i];
            TextView main = newKeyView(ROW3[i]);
            main.setTag(ROW3[i]);
            bindKey(main, () -> listener.onLetter(c), () -> listener.onPunct(hint));
            letterViews.add(main);
            row.addView(wrapWithHint(main, hint, 1f));
        }
        row.addView(makeRepeatKey("⌫", 1.5f, listener::onBackspace));
        return row;
    }

    /** 底行：符(1) + 123(1) + ，(1) + 空格(3) + 。(1) + 中/英(1) + 回车(2) = 10 */
    private LinearLayout buildBottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.addView(makeFuncKey("符", 1f, () -> showPage(PAGE_SYMBOLS)));
        row.addView(makeFuncKey("123", 1f, () -> showPage(PAGE_NUMBERS)));
        String[] punct = chinese ? PUNCT_BOTTOM_CN : PUNCT_BOTTOM_EN;
        row.addView(makeKey(punct[0], 1f, () -> listener.onPunct(punct[0])));
        /* 空格：点击上屏空格 */
        TextView space = newKeyView("空格");
        space.setLayoutParams(new LayoutParams(0, LayoutParams.MATCH_PARENT, 3f));
        bindKey(space, listener::onSpace, null);
        row.addView(space);
        row.addView(makeKey(punct[1], 1f, () -> listener.onPunct(punct[1])));
        TextView lang = makeFuncKey("中/英", 1f, listener::onToggleLang);
        lang.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);   /* 三个字符比单字挤，字号单独调小 */
        /* 长按中/英 = 布局菜单（26 键 ⇄ 9 键），参照百度输入法的入口习惯 */
        bindKey(lang, listener::onToggleLang, this::showLayoutPicker);
        row.addView(lang);
        row.addView(makeAccentKey("↵", 2f, listener::onEnter));
        return row;
    }

    /* ---------------- 声韵双拼（声母页 / 韵母页） ---------------- */

    /** 声韵双拼键帽字号：单字最大，四字母韵母（iang/iong/uang）缩小避免挤出键外 */
    private static float syKeyTextSize(String label) {
        int n = label.length();
        if (n <= 1) return 20f;
        if (n == 2) return 17f;
        if (n == 3) return 15f;
        return 13f;
    }

    /**
     * 第一页：三行 QWERTY 排布 23 个声母（8+8+7），第 3 行末尾一个「空」键；
     * 点声母进该声母的韵母页，点「空」进零声母韵母页。
     */
    private void buildSyInitialKeys() {
        String[][] rows = {SyllableLayout.ROW1, SyllableLayout.ROW2, SyllableLayout.ROW3};
        for (String[] keys : rows) {
            LinearLayout row = new LinearLayout(getContext());
            row.setOrientation(HORIZONTAL);
            for (final String key : keys) {
                if (SyllableLayout.isEmptyKey(key)) {
                    TextView tv = newKeyView("空");
                    tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f);
                    tv.setTextColor(Color.rgb(120, 120, 120));
                    tv.setBackground(keyBg(Color.rgb(245, 245, 245),
                            Color.rgb(225, 225, 225), 8));
                    bindKey(tv, this::onSyEmptyKey, null);
                    row.addView(tv, new LayoutParams(0, LayoutParams.MATCH_PARENT, 1f));
                    continue;
                }
                TextView tv = newKeyView(key);
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, syKeyTextSize(key));
                bindKey(tv, () -> onSyInitialKey(key), null);
                row.addView(tv, new LayoutParams(0, LayoutParams.MATCH_PARENT, 1f));
            }
            keyArea.addView(row, rowParams());
        }
        keyArea.addView(buildSyBottomRow(), rowParams());
    }

    private void onSyInitialKey(String key) {
        if (SyllableLayout.isInitial(key)) {
            syInitial = key;
            buildKeys();
        }
    }

    /** 点「空」键：进零声母韵母页（syInitial 置为空串标记，区别于 null=第一页）。 */
    private void onSyEmptyKey() {
        syInitial = SyllableLayout.EMPTY_KEY;
        buildKeys();
    }

    /**
     * 第二页：顶部「声母 x · 选韵母 + 取消」或「零声母 · 选韵母 + 取消」，
     * 下面列韵母。声母页固定 3 行，列数按韵母数量取 3..9；零声母页固定 2 行 × 5 键。
     * 总高与第一页对齐（24+50×3+58=232dp），两页切换时键盘不跳。选完拼成
     * 「声母+韵母」或「韵母」整串送进会话并切回第一页，方便连续打下一个音节。
     */
    private void buildSyFinalKeys() {
        final String initial = syInitial;
        if (initial == null) {
            buildSyInitialKeys();
            return;
        }
        final boolean zero = SyllableLayout.EMPTY_KEY.equals(initial);
        String[] finals = zero ? SyllableLayout.ZERO_FINALS : SyllableLayout.finalsFor(initial);
        keyArea.addView(buildSyHeader(zero ? null : initial), rowParams(24));
        final int cols;
        if (zero) {
            cols = 5;   /* 零声母页固定 2 行 × 5 键 */
        } else {
            cols = Math.min(9, Math.max(1, (finals.length + 2) / 3));
        }
        final int rows = (finals.length + cols - 1) / cols;
        for (int r = 0; r < rows; ++r) {
            LinearLayout row = new LinearLayout(getContext());
            row.setOrientation(HORIZONTAL);
            int from = r * cols;
            int to = Math.min(finals.length, from + cols);
            for (int i = from; i < to; ++i) {
                final String finalKey = finals[i];
                String label = SyllableLayout.label(finalKey);
                TextView tv = newKeyView(label);
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, syKeyTextSize(label));
                tv.setTextColor(Color.rgb(28, 60, 120));
                tv.setBackground(keyBg(Color.rgb(240, 245, 255),
                        Color.rgb(212, 226, 252), 8));
                bindKey(tv, () -> chooseSyFinal(initial, finalKey), null);
                row.addView(tv, new LayoutParams(0, LayoutParams.MATCH_PARENT, 1f));
            }
            for (int i = to - from; i < cols; ++i) row.addView(makeSpacer(1f));
            keyArea.addView(row, rowParams(50));
        }
        keyArea.addView(buildSyBottomRow(), rowParams());
    }

    private View buildSyHeader(final String initial) {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(px(8), 0, px(4), 0);
        TextView title = new TextView(getContext());
        title.setText(initial == null ? "零声母  ·  选韵母" : "声母 " + initial + "  ·  选韵母");
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        title.setTextColor(Color.rgb(54, 88, 160));
        title.setSingleLine(true);
        title.setGravity(Gravity.CENTER_VERTICAL);
        row.addView(title, new LayoutParams(0, LayoutParams.MATCH_PARENT, 1f));

        TextView cancel = new TextView(getContext());
        cancel.setText("取消");
        cancel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        cancel.setTextColor(Color.rgb(74, 124, 255));
        cancel.setGravity(Gravity.CENTER);
        cancel.setPadding(px(14), 0, px(14), 0);
        cancel.setClickable(true);
        cancel.setFocusable(true);
        cancel.setOnClickListener(v -> cancelSyInitial());
        row.addView(cancel, new LayoutParams(LayoutParams.WRAP_CONTENT,
                LayoutParams.MATCH_PARENT));
        return row;
    }

    private void chooseSyFinal(String initial, String finalKey) {
        if (initial == null) return;
        syInitial = null;
        buildKeys();                          /* 立刻回第一页，准备下一个音节 */
        if (SyllableLayout.EMPTY_KEY.equals(initial)) {
            listener.onSyllable(finalKey);   /* 零声母：韵母即完整音节 */
        } else {
            listener.onSyllable(initial + finalKey);
        }
    }

    private void cancelSyInitial() {
        if (syInitial == null) return;
        syInitial = null;
        buildKeys();
    }

    /**
     * 双拼退格按上下文分派：声母页上永远是普通退格；韵母页上缓冲里还有
     * 拼音就先删拼音（与全键盘同语义、可长按连删），缓冲空了才回第一页
     * 重选声母。状态在按键那一刻读取：删光拼音后 refresh() 的空缓冲分支
     * 会自动 resetSyllablePending 回第一页，按键不必等重建就跟上状态。
     */
    private void onSyBackspace() {
        if (syInitial != null && composing.isEmpty()) {
            cancelSyInitial();
            return;
        }
        listener.onBackspace();
    }

    /** 声韵双拼底行：符(1) 123(1) ，(1) 空格(2.5) 。(1) 中/英(1) 退格(1.5) 回车(1) = 10 */
    private LinearLayout buildSyBottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.addView(makeFuncKey("符", 1f, () -> showPage(PAGE_SYMBOLS)));
        row.addView(makeFuncKey("123", 1f, () -> showPage(PAGE_NUMBERS)));
        String[] punct = chinese ? PUNCT_BOTTOM_CN : PUNCT_BOTTOM_EN;
        row.addView(makeKey(punct[0], 1f, () -> listener.onPunct(punct[0])));
        TextView space = newKeyView("空格");
        space.setLayoutParams(new LayoutParams(0, LayoutParams.MATCH_PARENT, 2.5f));
        bindKey(space, listener::onSpace, null);
        row.addView(space);
        row.addView(makeKey(punct[1], 1f, () -> listener.onPunct(punct[1])));
        TextView lang = makeFuncKey("中/英", 1f, listener::onToggleLang);
        lang.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        bindKey(lang, listener::onToggleLang, this::showLayoutPicker);
        row.addView(lang);
        /* 退格统一走上下文分派（onSyBackspace）：声母页、缓冲有拼音时删字，
           只有等韵母且缓冲空了才回第一页重选声母 */
        row.addView(makeRepeatKey("⌫", 1.5f, this::onSyBackspace));
        row.addView(makeAccentKey("↵", 1f, listener::onEnter));
        return row;
    }

    /** 中英文模式：字母行为由外壳决定，键盘这边同步换掉标点键 */
    public void setChineseMode(boolean chinese) {
        if (this.chinese == chinese) return;
        this.chinese = chinese;
        syInitial = null;
        buildKeys();
    }

    /* ---------------- 布局菜单（长按中/英） ---------------- */

    /**
     * 布局菜单：占候选栏那一行，左起「26 键 / 9 键 / 声韵双拼」，当前布局高亮。
     * 按钮不登记进 keyActions —— buildKeys() 会清空那张表，而菜单属于
     * 候选栏、不随键区重建；不登记就由 View 自己的 click 分发，反而更稳。
     */
    private LinearLayout buildLayoutPicker() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(px(6), px(4), px(6), px(4));
        row.setVisibility(GONE);

        picker26Key = pickerButton("26 键", 1.0f);
        picker9Key = pickerButton("9 键", 1.0f);
        pickerSyKey = pickerButton("声韵双拼", 1.35f);
        TextView close = pickerButton("✕", 0.45f);

        picker26Key.setOnClickListener(v -> pickLayout(LAYOUT_26));
        picker9Key.setOnClickListener(v -> pickLayout(LAYOUT_T9));
        pickerSyKey.setOnClickListener(v -> pickLayout(LAYOUT_SY));
        close.setOnClickListener(v -> hideLayoutPicker());

        row.addView(picker26Key);
        row.addView(picker9Key);
        row.addView(pickerSyKey);
        row.addView(close);
        return row;
    }

    private TextView pickerButton(String label, float weight) {
        TextView tv = new TextView(getContext());
        tv.setText(label);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        tv.setTextColor(Color.rgb(28, 30, 36));
        tv.setGravity(Gravity.CENTER);
        tv.setBackground(keyBg(Color.WHITE, Color.rgb(226, 231, 240), 8));
        tv.setClickable(true);
        tv.setFocusable(true);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                0, LayoutParams.MATCH_PARENT, weight);
        lp.setMargins(px(3), 0, px(3), 0);
        tv.setLayoutParams(lp);
        return tv;
    }

    /** 长按中/英时调用：把候选栏换成布局菜单 */
    private void showLayoutPicker() {
        if (pickerShown) return;
        collapse();                 /* 候选展开时先收回单行 */
        cancelTouches();            /* 旧手指还按着中/英，别让抬起的 tap 反向切语言 */
        pickerShown = true;
        candidateScroll.setVisibility(GONE);
        clipChip.setVisibility(GONE);
        expandKey.setVisibility(GONE);
        layoutPicker.setVisibility(VISIBLE);
        paintPicker();
    }

    private void hideLayoutPicker() {
        if (!pickerShown) return;
        pickerShown = false;
        layoutPicker.setVisibility(GONE);
        /* 交还给 setCandidates：它会按候选数量决定 clipChip / 展开箭头该不该露 */
        setCandidates(lastCandidates);
    }

    /** 当前布局的按钮描蓝，其余白底 —— 一眼能看出现在在哪一档 */
    private void paintPicker() {
        paintPickerKey(picker26Key, layoutMode == LAYOUT_26);
        paintPickerKey(picker9Key, layoutMode == LAYOUT_T9);
        paintPickerKey(pickerSyKey, layoutMode == LAYOUT_SY);
    }

    private void paintPickerKey(TextView tv, boolean current) {
        tv.setTextColor(current ? Color.WHITE : Color.rgb(28, 30, 36));
        tv.setBackground(keyBg(current ? Color.rgb(74, 124, 255) : Color.WHITE,
                current ? Color.rgb(54, 104, 235) : Color.rgb(226, 231, 240), 8));
    }

    private void pickLayout(int mode) {
        hideLayoutPicker();
        if (mode == layoutMode) return;   /* 选的就是当前布局，菜单关掉即可 */
        listener.onLayoutPicked(mode);
    }

    /* ---------------- 九宫格（T9） ---------------- */

    /** 九宫格的一行：三个数字键，键帽上大字是数字、小字是字母组 */
    private LinearLayout buildT9Row(int a, int b, int c) {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.addView(buildT9Key(a));
        row.addView(buildT9Key(b));
        row.addView(buildT9Key(c));
        return row;
    }

    /**
     * 单个九宫格键：上面大字是键号，下面小字是这一键上的字母。
     * 中文模式下按 2..9 往会话里插数字——引擎会把数字串展开成所有可能的
     * 拼音（7464 = ping/qing…）再出候选；英文模式没法猜字母，直接打数字。
     */
    private View buildT9Key(final int digit) {
        LinearLayout cell = new LinearLayout(getContext());
        cell.setOrientation(VERTICAL);
        cell.setGravity(Gravity.CENTER);
        cell.setClickable(true);
        cell.setFocusable(true);
        cell.setBackground(keyBg(Color.WHITE, Color.rgb(226, 231, 240), 8));

        final String punct = chinese ? "，" : ",";
        TextView big = new TextView(getContext());
        big.setText(digit == 1 ? punct : String.valueOf(digit));
        big.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        big.setTextColor(Color.rgb(28, 30, 36));
        big.setGravity(Gravity.CENTER);
        cell.addView(big);

        final String letters = (digit >= 2 && digit <= 9) ? T9_LETTERS[digit] : "";
        if (!letters.isEmpty()) {
            TextView small = new TextView(getContext());
            small.setText(letters);
            small.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
            small.setTextColor(Color.rgb(122, 130, 145));
            small.setGravity(Gravity.CENTER);
            cell.addView(small);
        }

        if (digit == 1) {
            bindKey(cell, () -> listener.onPunct(punct), null);
        } else {
            final char c = (char) ('0' + digit);
            bindKey(cell, () -> {
                if (chinese) listener.onLetter(c);
                else listener.onPunct(String.valueOf(c));
            }, null);
        }
        cell.setLayoutParams(new LayoutParams(0, LayoutParams.MATCH_PARENT, 1f));
        return cell;
    }

    /** 九宫格底行：中/英(1.2) + 符(1) + 空格(3) + 退格(1.2) + 回车(1.5) */
    private LinearLayout buildT9BottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);

        TextView lang = makeFuncKey("中/英", 1.2f, listener::onToggleLang);
        lang.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        bindKey(lang, listener::onToggleLang, this::showLayoutPicker);
        row.addView(lang);
        row.addView(makeFuncKey("符", 1f, () -> showPage(PAGE_SYMBOLS)));

        TextView space = newKeyView("空格");
        space.setLayoutParams(new LayoutParams(0, LayoutParams.MATCH_PARENT, 3f));
        bindKey(space, listener::onSpace, null);
        row.addView(space);

        row.addView(makeRepeatKey("⌫", 1.2f, listener::onBackspace));
        row.addView(makeAccentKey("↵", 1.5f, listener::onEnter));
        return row;
    }

    private LinearLayout buildSymbolRow(String[] keys) {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        for (String sym : keys) {
            row.addView(makeKey(sym, 1f, () -> listener.onPunct(sym)));
        }
        return row;
    }

    /** 符号页底行：ABC(1.5) + 空格(4) + 退格(1.5) + 回车(3) = 10 */
    private LinearLayout buildSymbolBottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        /* 从九宫格/声韵双拼进来的要回原布局，否则用户按完一个标点就被踢回全键盘 */
        row.addView(makeKey("ABC", 1.5f, () -> showPage(rootPage())));
        row.addView(makeKey("空格", 4f, listener::onSpace));
        row.addView(makeRepeatKey("⌫", 1.5f, listener::onBackspace));
        row.addView(makeKey("↵", 3f, listener::onEnter));
        return row;
    }

    /** 数字页一行：最左运算符（浅灰）+ 3 个数字（白）+ 右侧符号键 */
    private LinearLayout buildNumberRow(String[] keys, String right, boolean backspace) {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.addView(makeFuncKey(keys[0], 1f, () -> listener.onPunct(keys[0])));
        for (int i = 1; i < keys.length; ++i) {
            final String k = keys[i];
            row.addView(makeKey(k, 1f, () -> listener.onPunct(k)));
        }
        if (backspace) row.addView(makeRepeatKey(right, 1f, listener::onBackspace));
        else row.addView(makeFuncKey(right, 1f, () -> listener.onPunct(right)));
        return row;
    }

    /** 数字页底行：符(1) + 返回(1) + 0(1) + 空格(2) + 回车(1) */
    private LinearLayout buildNumberBottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        row.addView(makeFuncKey("符", 1f, () -> showPage(PAGE_SYMBOLS)));
        row.addView(makeFuncKey("返回", 1f, () -> showPage(rootPage())));
        row.addView(makeKey("0", 1f, () -> listener.onPunct("0")));
        row.addView(makeKey("空格", 2f, listener::onSpace));
        row.addView(makeAccentKey("↵", 1f, listener::onEnter));
        return row;
    }

    /** 当前布局的根页面（符号页 / 数字页返回用） */
    private int rootPage() {
        if (layoutMode == LAYOUT_T9) return PAGE_T9;
        if (layoutMode == LAYOUT_SY) return PAGE_SY;
        return PAGE_LETTERS;
    }

    private void showPage(int target) {
        if (page == target) return;
        page = target;
        buildKeys();
    }

    /** 键的统一外观：白底圆角，背景内缩 2/3dp（视觉上的键间距），触控区域是整个格子 */
    private TextView newKeyView(String label) {
        TextView tv = new TextView(getContext());
        tv.setText(label);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        tv.setTextColor(Color.rgb(28, 30, 36));
        tv.setGravity(Gravity.CENTER);
        tv.setBackground(keyBg(Color.WHITE, Color.rgb(226, 231, 240), 8));
        tv.setClickable(true);
        tv.setFocusable(true);
        return tv;
    }

    private TextView makeKey(String label, float weight, Runnable action) {
        TextView tv = newKeyView(label);
        LinearLayout.LayoutParams lp = new LayoutParams(0, LayoutParams.MATCH_PARENT, weight);
        tv.setLayoutParams(lp);
        bindKey(tv, action, null);
        return tv;
    }

    /** 功能键（Shift / 退格 / 符 / 123 / 中英）：浅灰底 */
    private TextView makeFuncKey(String label, float weight, Runnable action) {
        TextView tv = makeKey(label, weight, action);
        tv.setBackground(keyBg(Color.rgb(221, 225, 232), Color.rgb(203, 209, 219), 8));
        return tv;
    }

    /** 强调键（回车）：蓝底白字 */
    private TextView makeAccentKey(String label, float weight, Runnable action) {
        TextView tv = makeKey(label, weight, action);
        tv.setTextColor(Color.WHITE);
        tv.setBackground(keyBg(Color.rgb(74, 124, 255), Color.rgb(54, 104, 235), 8));
        return tv;
    }

    /** 圆角底色 + 四周内缩：视觉上有间距，但热区仍是整格 */
    private Drawable keyBg(int normal, int pressed, int radiusDp) {
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[]{android.R.attr.state_pressed}, insetRound(pressed, radiusDp));
        s.addState(new int[0], insetRound(normal, radiusDp));
        return s;
    }

    private Drawable insetRound(int color, int radiusDp) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(color);
        g.setCornerRadius(px(radiusDp));
        return new InsetDrawable(g, px(2), px(3), px(2), px(3));
    }

    private void bindKey(View v, Runnable tap, Runnable longPress) {
        bindKey(v, tap, longPress, null);
    }

    /**
     * 按键行为登记：真正的触摸由键盘统一分发（见 dispatchTouchEvent），
     * 按“抬起位置/最近键”决定上屏键，而不是按按下位置。
     */
    private void bindKey(View v, Runnable tap, Runnable longPress, Runnable longRelease) {
        keyActions.put(v, new KeyAction(tap, longPress, longRelease));
        /* 无障碍 / 键盘导航：走 performClick */
        v.setOnClickListener(view -> tap.run());
        v.setOnTouchListener(null);
    }

    /** 找到触摸点命中（或最近）的已登记按键；margin 用于滑动时的容差 */
    private View hitTest(float rawX, float rawY, float margin) {
        View best = null;
        double bestDist = Double.MAX_VALUE;
        int[] loc = new int[2];
        for (View v : keyActions.keySet()) {
            if (!v.isShown()) continue;
            v.getLocationOnScreen(loc);
            int l = loc[0], t = loc[1], r = l + v.getWidth(), b = t + v.getHeight();
            if (rawX < l - margin || rawX > r + margin
                    || rawY < t - margin || rawY > b + margin) continue;
            float cx = l + v.getWidth() / 2f, cy = t + v.getHeight() / 2f;
            double d = (rawX - cx) * (rawX - cx) + (rawY - cy) * (rawY - cy);
            if (d < bestDist) {
                bestDist = d;
                best = v;
            }
        }
        return best;
    }

    /**
     * 键盘级触摸分发：按下/滑动按最近键高亮，抬起按抬起位置所在的键上屏。
     * 长按（字母标点）与长按释放保持原有语义；
     * 退格、候选等未登记的视图仍走默认分发。
     *
     * 快速输入时多根手指可能重叠：DOWN 之后的第二根手指是
     * ACTION_POINTER_DOWN、先抬起的那根是 ACTION_POINTER_UP。
     * 这里按 pointerId 逐个跟踪，每根手指各自判定命中的键和长按，
     * 不会因为“上一个键还没抬起”而吞掉下一个键。
     */
    @Override
    public boolean dispatchTouchEvent(MotionEvent ev) {
        final int action = ev.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            swiped = false;
            PointerState st = beginPointer(ev, 0);
            if (st == null) {
                capturing = false;
                return super.dispatchTouchEvent(ev);
            }
            capturing = true;
            return true;
        }
        if (!capturing) return super.dispatchTouchEvent(ev);

        switch (action) {
            case MotionEvent.ACTION_POINTER_DOWN: {
                beginPointer(ev, ev.getActionIndex());
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                for (int i = 0; i < ev.getPointerCount(); ++i) {
                    PointerState st = pointers.get(ev.getPointerId(i));
                    if (st == null) continue;
                    final float x = rawX(ev, i), y = rawY(ev, i);
                    /* 符号页左右滑动翻屏：判定成滑动后键区已重建，本轮手势作废 */
                    if (!swiped && pointers.size() == 1
                            && swipedTo(x - st.downRawX, y - st.downRawY)) {
                        return true;
                    }
                    View k = hitTest(x, y, px(5));
                    /* 退格只接受直接按下，不能作为滑动的落点：
                       否则快速打字时手指从 n/m 往右偏一点就误删一个字；
                       按住退格时也不改高亮，避免滑动后看起来像按了别的键 */
                    if (!st.repeating && k != null && k != st.key
                            && !isRepeatKey(k)) {
                        if (st.key != null) st.key.setPressed(false);
                        st.key = k;
                        k.setPressed(true);
                    }
                    if (!st.longFired) {
                        double dx = x - st.downRawX, dy = y - st.downRawY;
                        if (dx * dx + dy * dy > (double) px(14) * px(14)) {
                            cancelLongPress(st);
                        }
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_UP: {
                endPointer(ev, ev.getActionIndex(), !swiped);
                capturing = false;
                return true;
            }
            case MotionEvent.ACTION_POINTER_UP: {
                endPointer(ev, ev.getActionIndex(), !swiped);
                return true;
            }
            case MotionEvent.ACTION_CANCEL: {
                for (PointerState st : new ArrayList<>(pointers.values())) {
                    cancelLongPress(st);
                    if (st.key != null) st.key.setPressed(false);
                    if (st.longFired && st.key != null) {
                        KeyAction a = keyActions.get(st.key);
                        if (a != null && a.longRelease != null) a.longRelease.run();
                    }
                }
                pointers.clear();
                stopRepeat();
                repeatPointerId = -1;
                capturing = false;
                swiped = false;
                return true;
            }
            default:
                return true;
        }
    }

    /** 一根手指按下：命中按键就登记，并起长按计时 */
    private PointerState beginPointer(MotionEvent ev, int index) {
        final float x = rawX(ev, index), y = rawY(ev, index);
        View k = hitTest(x, y, 0);
        /* 按在键缝/边缘上：空间模型按后验概率兜底，置信不够才放弃 */
        if (k == null) {
            k = spatialRescue(x, y);
        } else {
            /* 命中了，但手指明显偏向某字母邻键：边界纠偏（只字母↔字母） */
            k = spatialCorrect(k, x, y);
        }
        if (k == null) return null;
        /* 菜单开着时按到键区：先收起菜单，这一下照常上屏。
           点在菜单按钮上时 hitTest 为空（没登记进 keyActions），不会误收。 */
        if (pickerShown) hideLayoutPicker();
        PointerState st = new PointerState(ev.getPointerId(index), x, y, k);
        k.setPressed(true);
        KeyAction a = keyActions.get(k);
        if (a != null && a.repeat) {
            /* 退格也走统一分发：这样按住退格时另一根手指还能正常打字 */
            st.repeating = true;
            repeatPointerId = st.id;
            a.tap.run();
            startRepeat(a.tap);
        } else if (a != null && a.longPress != null) {
            st.longFire = () -> {
                /* 抬起时已经移除；双保险，避免旧手指的计时打到新状态上 */
                if (pointers.get(st.id) != st) return;
                st.longFired = true;
                if (st.key != null) {
                    KeyAction ka = keyActions.get(st.key);
                    if (ka != null && ka.longPress != null) ka.longPress.run();
                }
            };
            repeatHandler.postDelayed(st.longFire, 380);
        }
        pointers.put(st.id, st);
        return st;
    }

    /** 一根手指抬起：按抬起位置最终确认键位；长按过则只走 longRelease */
    private void endPointer(MotionEvent ev, int index, boolean allowTap) {
        PointerState st = pointers.remove(ev.getPointerId(index));
        if (st == null) return;
        cancelLongPress(st);
        if (st.key != null) st.key.setPressed(false);
        if (st.repeating) {
            if (repeatPointerId == st.id) {
                stopRepeat();
                repeatPointerId = -1;
            }
            return;
        }
        if (st.longFired) {
            if (st.key != null) {
                KeyAction a = keyActions.get(st.key);
                if (a != null && a.longRelease != null) a.longRelease.run();
            }
            return;
        }
        if (!allowTap) return;
        /* 抬手瞬间可能已经滑到相邻键，以抬起位置为准（滑动纠正）；
           但退格不是滑动落点，手指滑到退格上仍按原字母上屏 */
        View k = hitTest(rawX(ev, index), rawY(ev, index), 0);
        /* 抬在键缝/边缘上：同样交给空间模型兜底；置信不够才按取消处理 */
        if (k == null) {
            k = spatialRescue(rawX(ev, index), rawY(ev, index));
        } else {
            /* 命中了，但手指明显偏向某字母邻键：边界纠偏（只字母↔字母） */
            k = spatialCorrect(k, rawX(ev, index), rawY(ev, index));
        }
        if (k != null && !isRepeatKey(k)) {
            st.key = k;
        } else if (k == null) {
            /* 手指滑出了键盘（候选栏/键盘外），当作取消，不再补上原字母 */
            return;
        }
        KeyAction a = st.key == null ? null : keyActions.get(st.key);
        if (a != null && a.tap != null) a.tap.run();
    }

    /**
     * 符号页左右滑动翻屏：左滑进第二屏（更多符号），右滑回第一屏。
     * 横向位移超过 36dp 且明显大于纵向才认，避免打字时手指抖动误翻页。
     * 返回 true 表示已经翻页（键区被重建，本次手势作废）。
     */
    private boolean swipedTo(float dx, float dy) {
        if (page != PAGE_SYMBOLS && page != PAGE_SYMBOLS2) return false;
        if (Math.abs(dx) < px(36) || Math.abs(dx) < Math.abs(dy) * 1.4f) return false;
        if (dx < 0 && page == PAGE_SYMBOLS) {
            swiped = true;
            showPage(PAGE_SYMBOLS2);
            return true;
        }
        if (dx > 0 && page == PAGE_SYMBOLS2) {
            swiped = true;
            showPage(PAGE_SYMBOLS);
            return true;
        }
        return false;
    }

    private boolean isRepeatKey(View v) {
        KeyAction a = keyActions.get(v);
        return a != null && a.repeat;
    }

    /**
     * 空间模型救援：几何命中落空（键缝/边缘/滑出）时，用高斯键目标后验概率
     * 选出最可能想按的键；置信不够、或最可能的竟是退格，都返回 null
     * （退格永不救援——宁可漏上屏，不可误删字，与 MOVE 不认退格的语义一致）。
     *
     * 只在键区（keyArea）范围内救援：候选栏/布局菜单/剪贴板条都在键区上方
     * 且没登记进 keyActions，高斯尾（D_MAX=1.6σ，够到整条 50dp 候选栏）会把
     * 这些点击吸进最近的键——dispatchTouchEvent 随即吞掉 DOWN，候选词、菜单
     * 按钮、剪贴板条的点击永远到不了控件手里。滑出键区抬起同样按取消处理，
     * 与 endPointer「滑出键盘当取消」的语义一致。
     */
    private View spatialRescue(float x, float y) {
        int[] loc = new int[2];
        keyArea.getLocationOnScreen(loc);
        if (x < loc[0] || x > loc[0] + keyArea.getWidth()
                || y < loc[1] || y > loc[1] + keyArea.getHeight()) {
            return null;
        }
        View k = SpatialModel.bestKey(keyActions, x, y);
        if (k != null && isRepeatKey(k)) return null;
        return k;
    }

    /**
     * 边界纠偏：几何已命中 hitKey，但若手指落点明显偏向某字母邻键（后验达阈值），
     * 纠正到那个键。只在字母↔字母之间纠，空格/退格/符号永不参与（退格被纠成字母
     * 会误上屏、字母被纠成退格会误删）。不需要纠时原样返回 hitKey，绝不返回 null。
     */
    private View spatialCorrect(View hitKey, float x, float y) {
        View k = SpatialModel.overrideKey(keyActions, hitKey, x, y);
        if (k == null) return hitKey;
        if (isRepeatKey(k)) return hitKey;   /* 保险：退格永不做纠偏目标 */
        return k;
    }

    private void cancelLongPress(PointerState st) {
        if (st.longFire != null) {
            repeatHandler.removeCallbacks(st.longFire);
            st.longFire = null;
        }
    }

    /**
     * 切换输入框或键盘视图重建时清掉按住的指针和计时。
     * 否则长按/连发的计时可能在切换后落到新输入框里（比如长按 q
     * 期间切到别的应用，380ms 后把「1」打进新输入框）。
     */
    public void cancelTouches() {
        for (PointerState st : new ArrayList<>(pointers.values())) {
            cancelLongPress(st);
            if (st.key != null) st.key.setPressed(false);
        }
        pointers.clear();
        capturing = false;
        stopRepeat();
        repeatPointerId = -1;
    }

    /** 多指事件里按 pointer 下标取屏幕坐标（getRawX(int) 要 API 29） */
    private float rawX(MotionEvent ev, int index) {
        return ev.getX(index) + (ev.getRawX() - ev.getX());
    }

    private float rawY(MotionEvent ev, int index) {
        return ev.getY(index) + (ev.getRawY() - ev.getY());
    }

    /** 给主键套一个带左上角小字的容器（数字 / 符号角标）；热区仍是整格 */
    private View wrapWithHint(TextView main, String hint, float weight) {
        FrameLayout frame = new FrameLayout(getContext());
        LinearLayout.LayoutParams flp = new LayoutParams(0, LayoutParams.MATCH_PARENT, weight);
        frame.setLayoutParams(flp);
        frame.addView(main, new FrameLayout.LayoutParams(
                LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));

        TextView tag = new TextView(getContext());
        tag.setText(hint);
        tag.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        tag.setTextColor(Color.rgb(110, 116, 130));
        tag.setPadding(px(8), px(5), 0, 0);
        tag.setClickable(false);
        tag.setFocusable(false);
        frame.addView(tag, new FrameLayout.LayoutParams(
                LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.START));
        return frame;
    }

    /** 按住立即触发并连续触发，抬起停止（退格用）；同样走统一触摸分发 */
    private TextView makeRepeatKey(String label, float weight, Runnable action) {
        TextView tv = makeFuncKey(label, weight, action);
        keyActions.put(tv, new KeyAction(action, null, null, true));
        /* 保留 click 回调给无障碍/键盘导航；触摸事件由根视图统一处理 */
        tv.setOnTouchListener(null);
        return tv;
    }

    private void startRepeat(Runnable action) {
        stopRepeat();
        repeatRunnable = new Runnable() {
            @Override
            public void run() {
                action.run();
                repeatHandler.postDelayed(this, 45);
            }
        };
        repeatHandler.postDelayed(repeatRunnable, 350);
    }

    private void stopRepeat() {
        if (repeatRunnable != null) {
            repeatHandler.removeCallbacks(repeatRunnable);
            repeatRunnable = null;
        }
    }

    private LayoutParams rowParams() {
        /* 行高 58dp，键高 52dp（上下各 3dp 间距），四行合计约 232dp */
        return rowParams(58);
    }

    /** 自定义行高（符号页行多，压到 46dp 才不会把键盘撑高一大截） */
    private LayoutParams rowParams(int dp) {
        return new LayoutParams(LayoutParams.MATCH_PARENT, px(dp));
    }

    private GradientDrawable roundRect(int fill, int radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(radius);
        return d;
    }

    private int px(int dp) {
        return Math.round(dp * density);
    }

    /** 展开候选：固定列数等宽网格，超出高度由外层 ScrollView 滚动 */
    private static class CandidateGrid extends ViewGroup {
        private final int columns;   /* <=0 表示流式：按候选宽度横向排、放不下换行 */
        private final int cellHeight;

        CandidateGrid(Context context, int cellHeight, int columns) {
            super(context);
            this.columns = columns;
            this.cellHeight = cellHeight;
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            int width = MeasureSpec.getSize(widthMeasureSpec);
            int avail = Math.max(1, width - getPaddingLeft() - getPaddingRight());
            int h;
            if (columns <= 0) {
                int x = 0, rows = 1;
                for (int i = 0; i < getChildCount(); ++i) {
                    View child = getChildAt(i);
                    ViewGroup.MarginLayoutParams lp =
                            (ViewGroup.MarginLayoutParams) child.getLayoutParams();
                    child.measure(MeasureSpec.makeMeasureSpec(avail, MeasureSpec.AT_MOST),
                            MeasureSpec.makeMeasureSpec(
                                    Math.max(1, cellHeight - lp.topMargin - lp.bottomMargin),
                                    MeasureSpec.EXACTLY));
                    int cw = child.getMeasuredWidth() + lp.leftMargin + lp.rightMargin;
                    if (x > 0 && x + cw > avail) {
                        rows++;
                        x = 0;
                    }
                    x += cw;
                }
                h = rows * cellHeight + getPaddingTop() + getPaddingBottom();
            } else {
                int cellW = avail / columns;
                for (int i = 0; i < getChildCount(); ++i) {
                    View child = getChildAt(i);
                    ViewGroup.MarginLayoutParams lp =
                            (ViewGroup.MarginLayoutParams) child.getLayoutParams();
                    child.measure(MeasureSpec.makeMeasureSpec(
                                    Math.max(1, cellW - lp.leftMargin - lp.rightMargin),
                                    MeasureSpec.EXACTLY),
                            MeasureSpec.makeMeasureSpec(
                                    Math.max(1, cellHeight - lp.topMargin - lp.bottomMargin),
                                    MeasureSpec.EXACTLY));
                }
                int rows = (getChildCount() + columns - 1) / columns;
                h = rows * cellHeight + getPaddingTop() + getPaddingBottom();
            }
            setMeasuredDimension(width, resolveSize(h, heightMeasureSpec));
        }

        @Override
        protected void onLayout(boolean changed, int l, int t, int r, int b) {
            if (columns <= 0) {
                int avail = Math.max(1, getWidth() - getPaddingLeft() - getPaddingRight());
                int x = getPaddingLeft(), y = getPaddingTop();
                for (int i = 0; i < getChildCount(); ++i) {
                    View child = getChildAt(i);
                    ViewGroup.MarginLayoutParams lp =
                            (ViewGroup.MarginLayoutParams) child.getLayoutParams();
                    int cw = child.getMeasuredWidth() + lp.leftMargin + lp.rightMargin;
                    if (x > getPaddingLeft() && x + cw > getPaddingLeft() + avail) {
                        x = getPaddingLeft();
                        y += cellHeight;
                    }
                    child.layout(x + lp.leftMargin, y + lp.topMargin,
                            x + lp.leftMargin + child.getMeasuredWidth(),
                            y + lp.topMargin + child.getMeasuredHeight());
                    x += cw;
                }
                return;
            }
            int cellW = (getWidth() - getPaddingLeft() - getPaddingRight()) / columns;
            for (int i = 0; i < getChildCount(); ++i) {
                View child = getChildAt(i);
                ViewGroup.MarginLayoutParams lp =
                        (ViewGroup.MarginLayoutParams) child.getLayoutParams();
                int row = i / columns;
                int col = i % columns;
                int left = getPaddingLeft() + col * cellW + lp.leftMargin;
                int top = getPaddingTop() + row * cellHeight + lp.topMargin;
                child.layout(left, top,
                        left + child.getMeasuredWidth(),
                        top + child.getMeasuredHeight());
            }
        }
    }
}
