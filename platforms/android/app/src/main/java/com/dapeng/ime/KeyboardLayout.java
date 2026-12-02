package com.dapeng.ime;

import android.content.Context;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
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
        void onBackspace();
        void onSpace();
        void onEnter();
        void onPunct(String text);
        void onCandidate(int index);
        void onShift();
        void onShiftLong();
        void onToggleLang();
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

    /* 标点跟随中英模式：英文模式必须是 ASCII，否则英文输入会打出全角逗号 */
    private static final String[] PUNCT_BOTTOM_CN = {"，", "。", "、"};
    private static final String[] PUNCT_BOTTOM_EN = {",", ".", "'"};
    private static final String[] SYM_ROW2_CN = {
            "@", "#", "￥", "%", "&", "*", "（", "）", "-", "+"};
    private static final String[] SYM_ROW2_EN = {
            "@", "#", "￥", "%", "&", "*", "(", ")", "-", "+"};
    private static final String[] SYM_ROW3_CN = {
            "、", "。", "，", "？", "！", "：", "；", "“", "”", "‘"};
    private static final String[] SYM_ROW3_EN = {
            ",", ".", "?", "!", ":", ";", "\"", "'", "/", "~"};

    private final Listener listener;
    private final float density;
    private final LinearLayout candidateRow;
    private final HorizontalScrollView candidateScroll;
    private final LinearLayout keyArea;
    private final List<TextView> letterViews = new ArrayList<>();
    private TextView shiftKey;
    private TextView langKey;
    private String composing = "";
    private boolean symbolMode = false;
    private boolean chinese = true;
    private boolean shiftOneShot = false;
    private boolean caps = false;

    /** 长按连删 */
    private final Handler repeatHandler = new Handler(Looper.getMainLooper());
    private Runnable repeatRunnable;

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
        addView(scroll, new LayoutParams(LayoutParams.MATCH_PARENT, px(50)));

        keyArea = new LinearLayout(context);
        keyArea.setOrientation(VERTICAL);
        addView(keyArea, new LayoutParams(LayoutParams.MATCH_PARENT,
                LayoutParams.WRAP_CONTENT));
        buildKeys();

        setCandidates(Collections.emptyList());
    }

    /** 按当前模式重建按键区（字母 / 符号） */
    private void buildKeys() {
        keyArea.removeAllViews();
        letterViews.clear();
        shiftKey = null;
        if (symbolMode) {
            keyArea.addView(buildSymbolRow(new String[]{
                    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"}), rowParams());
            keyArea.addView(buildSymbolRow(chinese ? SYM_ROW2_CN : SYM_ROW2_EN),
                    rowParams());
            keyArea.addView(buildSymbolRow(chinese ? SYM_ROW3_CN : SYM_ROW3_EN),
                    rowParams());
            keyArea.addView(buildSymbolBottomRow(), rowParams());
        } else {
            keyArea.addView(buildSymbolRow(new String[]{
                    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"}), rowParams());
            keyArea.addView(buildLetterRow(ROW1), rowParams());
            keyArea.addView(buildLetterRow(ROW2), rowParams());
            keyArea.addView(buildLetterRowZxc(), rowParams());
            keyArea.addView(buildBottomRow(), rowParams());
            setShiftState(shiftOneShot, caps);
        }
    }

    /** 候选栏内容；index 与传入列表下标一致 */
    public void setCandidates(List<ImeEngine.Candidate> candidates) {
        candidateRow.removeAllViews();
        candidateScroll.scrollTo(0, 0);   /* 选完/换词后回到最左 */
        if (candidates == null || candidates.isEmpty()) {
            if (!composing.isEmpty()) {
                candidateRow.addView(makeStatus(composing));
            }
            return;
        }
        for (int i = 0; i < candidates.size(); ++i) {
            final int index = i;
            ImeEngine.Candidate c = candidates.get(i);
            TextView tv = new TextView(getContext());
            tv.setText(c.word);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
            tv.setTextColor(Color.rgb(28, 30, 36));
            tv.setGravity(Gravity.CENTER);
            tv.setPadding(px(14), 0, px(14), 0);
            tv.setBackground(roundRect(Color.WHITE, px(8), Color.rgb(210, 214, 222)));
            tv.setOnClickListener(v -> listener.onCandidate(index));

            LayoutParams lp = new LayoutParams(
                    LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT);
            lp.setMargins(px(4), px(4), px(4), px(4));
            candidateRow.addView(tv, lp);
        }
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
            shiftKey.setBackground(roundRect(
                    upper ? Color.rgb(198, 219, 255) : Color.WHITE,
                    px(8), Color.rgb(210, 214, 222)));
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

    /** 统一十列网格：行内按键等分整宽，键与键之间不留空隙 */
    private LinearLayout buildLetterRow(String[] keys) {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        for (String label : keys) {
            final char c = label.charAt(0);
            TextView key = makeKey(label, 1f, () -> listener.onLetter(c));
            key.setTag(label);
            letterViews.add(key);
            row.addView(key);
        }
        return row;
    }

    /** 第三行：Shift(1.2) + zxcvbnm(7) + 退格(1.2) = 9.4，剩余宽度均分给字母键 */
    private LinearLayout buildLetterRowZxc() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        shiftKey = makeKey("⇧", 1.2f, listener::onShift);
        shiftKey.setOnLongClickListener(v -> {
            listener.onShiftLong();
            return true;
        });
        row.addView(shiftKey);
        for (String label : ROW3) {
            final char c = label.charAt(0);
            TextView key = makeKey(label, 1f, () -> listener.onLetter(c));
            key.setTag(label);
            letterViews.add(key);
            row.addView(key);
        }
        row.addView(makeRepeatKey("⌫", 1.2f, listener::onBackspace));
        return row;
    }

    /** 底行：中(1) + 符(1) + ，(1) + 空格(3) + 。(1) + 、(1) + 回车(2) = 10 */
    private LinearLayout buildBottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        langKey = makeKey(chinese ? "中" : "EN", 1f, listener::onToggleLang);
        row.addView(langKey);
        row.addView(makeKey("符", 1f, this::toggleSymbolMode));
        String[] punct = chinese ? PUNCT_BOTTOM_CN : PUNCT_BOTTOM_EN;
        row.addView(makeKey(punct[0], 1f, () -> listener.onPunct(punct[0])));
        row.addView(makeKey("空格", 3f, listener::onSpace));
        row.addView(makeKey(punct[1], 1f, () -> listener.onPunct(punct[1])));
        row.addView(makeKey(punct[2], 1f, () -> listener.onPunct(punct[2])));
        row.addView(makeKey("↵", 2f, listener::onEnter));
        return row;
    }

    /** 中英文模式：字母行为由外壳决定，键盘这边同步换掉标点键 */
    public void setChineseMode(boolean chinese) {
        if (this.chinese == chinese) return;
        this.chinese = chinese;
        buildKeys();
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
        row.addView(makeKey("ABC", 1.5f, this::toggleSymbolMode));
        row.addView(makeKey("空格", 4f, listener::onSpace));
        row.addView(makeRepeatKey("⌫", 1.5f, listener::onBackspace));
        row.addView(makeKey("↵", 3f, listener::onEnter));
        return row;
    }

    private void toggleSymbolMode() {
        symbolMode = !symbolMode;
        buildKeys();
    }

    private TextView makeKey(String label, float weight, Runnable action) {
        TextView tv = new TextView(getContext());
        tv.setText(label);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 19);
        tv.setTextColor(Color.rgb(30, 33, 40));
        tv.setGravity(Gravity.CENTER);
        tv.setBackground(roundRect(Color.WHITE, px(8), Color.rgb(210, 214, 222)));
        tv.setClickable(true);
        tv.setFocusable(true);
        tv.setOnClickListener(v -> action.run());

        LayoutParams lp = new LayoutParams(0, LayoutParams.MATCH_PARENT, weight);
        tv.setLayoutParams(lp);
        return tv;
    }

    /** 按住立即触发并连续触发，抬起停止（退格用） */
    private TextView makeRepeatKey(String label, float weight, Runnable action) {
        TextView tv = makeKey(label, weight, action);
        tv.setOnClickListener(null);
        tv.setOnTouchListener((v, event) -> {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    v.setPressed(true);
                    action.run();
                    startRepeat(action);
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    v.setPressed(false);
                    stopRepeat();
                    return true;
                default:
                    return false;
            }
        });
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
        /* 行高 56dp：按键高度直接等于行高，键盘总高约 338dp（候选栏 50 + 5×56 + 8） */
        LayoutParams lp = new LayoutParams(LayoutParams.MATCH_PARENT, px(56));
        return lp;
    }

    private GradientDrawable roundRect(int fill, int radius, int stroke) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(radius);
        d.setStroke(Math.max(1, px(1) / 2), stroke);
        return d;
    }

    private int px(int dp) {
        return Math.round(dp * density);
    }
}
