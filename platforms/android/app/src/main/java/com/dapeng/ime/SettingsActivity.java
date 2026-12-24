package com.dapeng.ime;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.Locale;

/**
 * 大鹏拼音的设置页：
 *   - 清空用户词库（只删 user.txt / user.dat，不动词典和语音模型）
 *   - 英文词库管理：eng.bin 按需下载/删除（下载后英文词才进候选）
 *   - 语音包管理：查看是否已装、按需下载、删除（模型不随 APK 分发）
 */
public class SettingsActivity extends Activity {

    private TextView voiceStatus;
    private Button voiceButton;

    private TextView engStatus;
    private Button engButton;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER_HORIZONTAL);
        int pad = dp(24);
        root.setPadding(pad, pad, pad, pad);

        TextView hint = new TextView(this);
        hint.setText("清空后，已学习到的词频和自定义词都会删除，\n词典本身与语音包不受影响。");
        hint.setTextSize(14);
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(0, 0, 0, dp(20));

        Button clear = new Button(this);
        clear.setText("清空用户词库");
        clear.setOnClickListener(v -> confirmClear());

        root.addView(hint, matchWrap());
        root.addView(clear, matchWrap());

        /* 键盘布局：26 键全键盘 / 9 键九宫格 / 声韵双拼。
           九宫格一个键压四个字母，靠引擎把数字串展开成所有可能拼音再出候选；
           声韵双拼是「声母页 → 只列可拼韵母的第二页」，两键出一个音节，不背字母映射。 */
        TextView layoutTitle = new TextView(this);
        layoutTitle.setText("键盘布局");
        layoutTitle.setTextSize(16);
        layoutTitle.setPadding(0, dp(28), 0, dp(6));
        root.addView(layoutTitle, matchWrap());

        SharedPreferences sp = getSharedPreferences("dapeng_ime", MODE_PRIVATE);
        int layoutMode = sp.getInt("layout_mode", -1);
        if (layoutMode < KeyboardLayout.LAYOUT_26 || layoutMode > KeyboardLayout.LAYOUT_SY) {
            layoutMode = sp.getBoolean("t9_layout", false)
                    ? KeyboardLayout.LAYOUT_T9 : KeyboardLayout.LAYOUT_26;
        }
        RadioGroup layoutGroup = new RadioGroup(this);
        layoutGroup.setOrientation(RadioGroup.VERTICAL);
        String[] layoutNames = {
                "26 键全键盘",
                "9 键九宫格（拼音九键）",
                "声韵双拼（声母 + 韵母两页）"
        };
        for (int i = 0; i < layoutNames.length; ++i) {
            RadioButton rb = new RadioButton(this);
            rb.setId(100 + i);
            rb.setText(layoutNames[i]);
            rb.setTextSize(15);
            layoutGroup.addView(rb);
        }
        layoutGroup.check(100 + layoutMode);
        layoutGroup.setOnCheckedChangeListener((group, checkedId) -> {
            int mode = checkedId - 100;
            if (mode < KeyboardLayout.LAYOUT_26 || mode > KeyboardLayout.LAYOUT_SY) return;
            getSharedPreferences("dapeng_ime", MODE_PRIVATE).edit()
                    .putInt("layout_mode", mode)
                    .putBoolean("t9_layout", mode == KeyboardLayout.LAYOUT_T9)
                    .apply();
        });
        root.addView(layoutGroup, matchWrap());

        TextView layoutHint = new TextView(this);
        layoutHint.setText("键盘上长按左下角「中/英」也能随时切布局；这里定默认布局，"
                + "改完收起键盘再点输入框生效。\n"
                + "· 九宫格：2~9 是字母键（标着 ABC/DEF），1 是标点，空格长按说话，"
                + "打数字走「符」→「123」。\n"
                + "· 声韵双拼：第一页按声母（b p m f…zh ch sh…）或零声母成字韵母"
                + "（a o e ai ang…），点声母后第二页只列它能拼的韵母，两键出一个音节，"
                + "不用背字母映射；英文模式自动退回 26 键字母。");
        layoutHint.setTextSize(13);
        layoutHint.setPadding(0, 0, 0, dp(20));
        root.addView(layoutHint, matchWrap());

        /* 英文候选：eng.bin 不随 APK 分发，从 GitHub Release 按需下载。
           下载完 core 的 ensure_fresh 下一次按键就会发现，不用重启输入法。 */
        TextView engTitle = new TextView(this);
        engTitle.setText("英文候选");
        engTitle.setTextSize(16);
        engTitle.setGravity(Gravity.CENTER);
        engTitle.setPadding(0, dp(28), 0, dp(6));

        engStatus = new TextView(this);
        engStatus.setTextSize(14);
        engStatus.setGravity(Gravity.CENTER);
        engStatus.setPadding(0, 0, 0, dp(10));

        engButton = new Button(this);
        engButton.setOnClickListener(v -> onEngButton());

        TextView engHint = new TextView(this);
        engHint.setText("英文词库约 400KB，不随安装包分发，需要时从 GitHub 下载\n（直连不通会自动换镜像）；下载后下一次输入英文词就会进候选，\n不下载时英文输入没有候选，中文输入不受影响。");
        engHint.setTextSize(12);
        engHint.setGravity(Gravity.CENTER);
        engHint.setPadding(0, dp(8), 0, 0);

        root.addView(engTitle, matchWrap());
        root.addView(engStatus, matchWrap());
        root.addView(engButton, matchWrap());
        root.addView(engHint, matchWrap());

        TextView voiceTitle = new TextView(this);
        voiceTitle.setText("语音输入");
        voiceTitle.setTextSize(16);
        voiceTitle.setGravity(Gravity.CENTER);
        voiceTitle.setPadding(0, dp(28), 0, dp(6));

        voiceStatus = new TextView(this);
        voiceStatus.setTextSize(14);
        voiceStatus.setGravity(Gravity.CENTER);
        voiceStatus.setPadding(0, 0, 0, dp(10));

        voiceButton = new Button(this);
        voiceButton.setOnClickListener(v -> onVoiceButton());

        TextView voiceHint = new TextView(this);
        voiceHint.setText("语音模型约 30MB，不随安装包分发，用到时才从 GitHub 下载\n（直连不通会自动换镜像）；只下载模型，不上传任何输入内容。");
        voiceHint.setTextSize(12);
        voiceHint.setGravity(Gravity.CENTER);
        voiceHint.setPadding(0, dp(8), 0, 0);

        root.addView(voiceTitle, matchWrap());
        root.addView(voiceStatus, matchWrap());
        root.addView(voiceButton, matchWrap());
        root.addView(voiceHint, matchWrap());

        setContentView(root);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshEng();
        refreshVoice();
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    // ------------------------------------------------------------------
    // 词库
    // ------------------------------------------------------------------

    private void confirmClear() {
        new AlertDialog.Builder(this)
                .setTitle("清空用户词库")
                .setMessage("确定要删除所有学习到的词频和自定义词吗？")
                .setPositiveButton("清空", (d, w) -> doClear())
                .setNegativeButton("取消", null)
                .show();
    }

    private void doClear() {
        /* 输入法服务与设置页同属一个应用，getFilesDir() 相同 */
        new File(getFilesDir(), "user.txt").delete();
        new File(getFilesDir(), "user.dat").delete();
        DapengImeService.notifyUserDictCleared();
        Toast.makeText(this, "已清空用户词库", Toast.LENGTH_SHORT).show();
    }

    // ------------------------------------------------------------------
    // 语音包
    // ------------------------------------------------------------------

    private void refreshVoice() {
        if (VoicePack.isDownloading()) {
            voiceStatus.setText("语音包：下载中…");
            voiceButton.setText("正在下载");
            voiceButton.setEnabled(false);
            return;
        }
        voiceButton.setEnabled(true);
        if (VoicePack.isReady(this)) {
            voiceStatus.setText(String.format(Locale.US, "语音包：已安装（%.1fMB）",
                    VoicePack.installedBytes(this) / 1048576.0));
            voiceButton.setText("删除语音包");
        } else {
            voiceStatus.setText("语音包：未安装");
            voiceButton.setText("下载语音包（约 30MB）");
        }
    }

    private void onVoiceButton() {
        if (VoicePack.isReady(this)) {
            new AlertDialog.Builder(this)
                    .setTitle("删除语音包")
                    .setMessage("删除后语音输入暂时不可用，下次长按空格会重新下载。")
                    .setPositiveButton("删除", (d, w) -> {
                        VoicePack.remove(this);
                        Toast.makeText(this, "已删除语音包", Toast.LENGTH_SHORT).show();
                        refreshVoice();
                    })
                    .setNegativeButton("取消", null)
                    .show();
            return;
        }
        downloadVoice();
    }

    private void downloadVoice() {
        voiceStatus.setText("语音包：下载中…");
        voiceButton.setText("正在下载");
        voiceButton.setEnabled(false);
        VoicePack.download(this, new VoicePack.Listener() {
            @Override
            public void onProgress(long done, long total) {
                String pct = total > 0
                        ? String.format(Locale.US, " %d%%", done * 100 / total) : "";
                voiceStatus.setText(String.format(Locale.US, "语音包：下载中%s（%.1fMB）",
                        pct, done / 1048576.0));
            }

            @Override
            public void onReady() {
                refreshVoice();
                Toast.makeText(SettingsActivity.this,
                        "语音包已安装，可以长按空格说话", Toast.LENGTH_LONG).show();
            }

            @Override
            public void onError(String message) {
                refreshVoice();
                Toast.makeText(SettingsActivity.this,
                        "下载失败：" + message, Toast.LENGTH_LONG).show();
            }
        });
    }

    // ------------------------------------------------------------------
    // 英文词库
    // ------------------------------------------------------------------

    private void refreshEng() {
        if (EngDict.isDownloading()) {
            engStatus.setText("英文词库：下载中…");
            engButton.setText("正在下载");
            engButton.setEnabled(false);
            return;
        }
        engButton.setEnabled(true);
        if (EngDict.isReady(this)) {
            engStatus.setText(String.format(Locale.US, "英文词库：已安装（%.0fKB）",
                    EngDict.file(this).length() / 1024.0));
            engButton.setText("删除英文词库");
        } else {
            engStatus.setText("英文词库：未安装");
            engButton.setText("下载英文词库（约 400KB）");
        }
    }

    private void onEngButton() {
        if (EngDict.isReady(this)) {
            new AlertDialog.Builder(this)
                    .setTitle("删除英文词库")
                    .setMessage("删除后英文词不再进候选，中文输入不受影响；\n随时可以在这里重新下载。")
                    .setPositiveButton("删除", (d, w) -> {
                        EngDict.remove(this);
                        Toast.makeText(this, "已删除英文词库", Toast.LENGTH_SHORT).show();
                        refreshEng();
                    })
                    .setNegativeButton("取消", null)
                    .show();
            return;
        }
        downloadEng();
    }

    private void downloadEng() {
        engStatus.setText("英文词库：下载中…");
        engButton.setText("正在下载");
        engButton.setEnabled(false);
        EngDict.download(this, new EngDict.Listener() {
            @Override
            public void onProgress(long done, long total) {
                String pct = total > 0
                        ? String.format(Locale.US, " %d%%", done * 100 / total) : "";
                engStatus.setText(String.format(Locale.US, "英文词库：下载中%s（%.0fKB）",
                        pct, done / 1024.0));
            }

            @Override
            public void onReady() {
                refreshEng();
                Toast.makeText(SettingsActivity.this,
                        "英文词库已安装，下一次输入英文词就会进候选",
                        Toast.LENGTH_LONG).show();
            }

            @Override
            public void onError(String message) {
                refreshEng();
                Toast.makeText(SettingsActivity.this,
                        "下载失败：" + message, Toast.LENGTH_LONG).show();
            }
        });
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
