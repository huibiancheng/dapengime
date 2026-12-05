package com.dapeng.ime;

import android.app.Application;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * 离线崩溃护栏：
 * - Java 未捕获异常写到 filesDir/crash.log（超过 256KB 自动清空重写）；
 * - 启动时检查语音初始化面包屑：若上次停在 start 没到 ok，说明原生层可能直接杀了进程，
 *   把这条线索也记进 crash.log，方便下次排查“键盘反复弹出关闭”这类问题。
 * 全部写本机文件，不联网。
 */
public class App extends Application {

    private static final String CRASH_FILE = "crash.log";
    private static final long MAX_CRASH_BYTES = 256 * 1024L;

    @Override
    public void onCreate() {
        super.onCreate();
        checkLastVoiceInit();

        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, e) -> {
            appendCrash("Java 未捕获异常 @" + thread.getName(), e);
            if (prev != null) {
                prev.uncaughtException(thread, e);
            } else {
                android.os.Process.killProcess(android.os.Process.myPid());
                System.exit(1);
            }
        });
    }

    private void checkLastVoiceInit() {
        try {
            File f = new File(getFilesDir(), "voice_init.state");
            if (!f.exists()) return;
            String s = readAll(f).trim();
            if (s.startsWith("start")) {
                appendCrash("上次语音识别器初始化未完成，疑似原生层直接终止进程（面包屑=start）", null);
            } else if (s.startsWith("fail")) {
                appendCrash("上次语音识别器初始化失败：" + s, null);
            }
            f.delete();
        } catch (Throwable ignored) {
        }
    }

    private String readAll(File f) throws Exception {
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        try (FileInputStream in = new FileInputStream(f)) {
            byte[] buf = new byte[1024];
            int n;
            while ((n = in.read(buf)) > 0) bo.write(buf, 0, n);
        }
        return bo.toString("UTF-8");
    }

    private void appendCrash(String title, Throwable e) {
        try {
            File f = new File(getFilesDir(), CRASH_FILE);
            if (f.length() > MAX_CRASH_BYTES) f.delete();
            String ts = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date());
            StringBuilder sb = new StringBuilder();
            sb.append("\n==== ").append(ts).append(" ====\n").append(title).append('\n');
            if (e != null) {
                StringWriter sw = new StringWriter();
                e.printStackTrace(new PrintWriter(sw));
                sb.append(sw);
            }
            try (FileOutputStream out = new FileOutputStream(f, true)) {
                out.write(sb.toString().getBytes("UTF-8"));
            }
            Log.e("DapengCrash", title, e);
        } catch (Throwable ignored) {
        }
    }
}
