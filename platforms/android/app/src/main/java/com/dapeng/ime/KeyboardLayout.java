package com.dapeng.ime;

import android.content.Context;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.util.TypedValue;
import android.view.Gravity;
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

    private final Listener listener;
    private final float density;
    private final LinearLayout candidateRow;
    private final List<TextView> letterViews = new ArrayList<>();
    private TextView shiftKey;
    private String composing = "";

    public KeyboardLayout(Context context, Listener listener) {
        super(context);
        this.listener = listener;
        this.density = context.getResources().getDisplayMetrics().density;

        setOrientation(VERTICAL);
        setBackgroundColor(Color.rgb(232, 235, 241));
        setPadding(px(4), px(4), px(4), px(4));

        HorizontalScrollView scroll = new HorizontalScrollView(context);
        scroll.setHorizontalScrollBarEnabled(false);
        candidateRow = new LinearLayout(context);
        candidateRow.setOrientation(HORIZONTAL);
        candidateRow.setGravity(Gravity.CENTER_VERTICAL);
        scroll.addView(candidateRow,
                new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT));
        addView(scroll, new LayoutParams(LayoutParams.MATCH_PARENT, px(50)));

        addView(buildLetterRow(ROW1), rowParams());
        addView(buildLetterRow(ROW2), rowParams());
        addView(buildLetterRow(ROW3), rowParams());
        addView(buildBottomRow(), rowParams());

        setCandidates(Collections.emptyList());
    }

    /** 候选栏内容；index 与传入列表下标一致 */
    public void setCandidates(List<ImeEngine.Candidate> candidates) {
        candidateRow.removeAllViews();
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

    private LinearLayout buildBottomRow() {
        LinearLayout row = new LinearLayout(getContext());
        row.setOrientation(HORIZONTAL);
        shiftKey = makeKey("⇧", 1.5f, listener::onShift);
        shiftKey.setOnLongClickListener(v -> {
            listener.onShiftLong();
            return true;
        });
        row.addView(shiftKey);
        row.addView(makeKey("，", 1f, () -> listener.onPunct("，")));
        row.addView(makeKey("空格", 4f, listener::onSpace));
        row.addView(makeKey("。", 1f, () -> listener.onPunct("。")));
        row.addView(makeKey("⌫", 1.5f, listener::onBackspace));
        row.addView(makeKey("↵", 1.5f, listener::onEnter));
        return row;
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
        lp.setMargins(px(2), px(2), px(2), px(2));
        tv.setLayoutParams(lp);
        return tv;
    }

    private LayoutParams rowParams() {
        LayoutParams lp = new LayoutParams(LayoutParams.MATCH_PARENT, px(46));
        lp.setMargins(0, px(3), 0, 0);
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
