package com.dapeng.ime;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.Locale;

/**
 * 大鹏拼音的设置页：
 *   - 清空用户词库（只删 user.txt / user.dat，不动词典和语音模型）
 *   - 语音包管理：查看是否已装、按需下载、删除（模型不随 APK 分发）
 */
public class SettingsActivity extends Activity {

    private TextView voiceStatus;
    private Button voiceButton;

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

        /* 键盘布局：全键盘 / 九宫格。九宫格是移动端专属——
           一个键压四个字母，靠引擎把数字串展开成所有可能拼音再出候选。 */
        TextView layoutTitle = new TextView(this);
        layoutTitle.setText("键盘布局");
        layoutTitle.setTextSize(16);
        layoutTitle.setPadding(0, dp(28), 0, dp(6));
        root.addView(layoutTitle, matchWrap());

        Switch t9 = new Switch(this);
        t9.setText("九宫格（拼音九键）");
        t9.setTextSize(15);
        t9.setChecked(getSharedPreferences("dapeng_ime", MODE_PRIVATE)
                .getBoolean("t9_layout", false));
        t9.setOnCheckedChangeListener((b, checked) ->
                getSharedPreferences("dapeng_ime", MODE_PRIVATE).edit()
                        .putBoolean("t9_layout", checked).apply());
        root.addView(t9, matchWrap());

        TextView layoutHint = new TextView(this);
        layoutHint.setText("键盘上长按左下角「中/英」就能随时切 26 键 / 九宫格，不必进这里；"
                + "这个开关只用来定默认布局，改完收起键盘再点输入框生效。"
                + "九宫格里 2~9 是字母键（标着 ABC/DEF），1 是标点，空格长按说话，"
                + "打数字走「符」→「123」。");
        layoutHint.setTextSize(13);
        layoutHint.setPadding(0, 0, 0, dp(20));
        root.addView(layoutHint, matchWrap());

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

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
