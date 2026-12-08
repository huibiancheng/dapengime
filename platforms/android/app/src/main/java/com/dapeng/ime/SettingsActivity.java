package com.dapeng.ime;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;

/**
 * 大鹏拼音的设置页：目前只提供「清空用户词库」。
 * 只删 user.txt（学习日志）与 user.dat（快照），不动词典和语音模型。
 * 删完通知正在运行的输入法服务重建引擎，使清空立即生效。
 */
public class SettingsActivity extends Activity {

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER_HORIZONTAL);
        int pad = dp(24);
        root.setPadding(pad, pad, pad, pad);

        TextView hint = new TextView(this);
        hint.setText("清空后，已学习到的词频和自定义词都会删除，\n词典本身与语音不受影响。");
        hint.setTextSize(14);
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(0, 0, 0, dp(20));

        Button clear = new Button(this);
        clear.setText("清空用户词库");
        clear.setOnClickListener(v -> confirmClear());

        root.addView(hint, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(clear, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        setContentView(root);
    }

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

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
