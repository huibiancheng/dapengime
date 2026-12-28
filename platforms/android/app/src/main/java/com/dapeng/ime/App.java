package com.dapeng.ime;

import android.app.Application;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * 离线崩溃护栏：
 * - Java 未捕获异常写到 filesDir/crash.log（超过 256KB 自动清空重写）。
 * 全部写本机文件，不联网。
 */
public class App extends Application {

    private static final String CRASH_FILE = "crash.log";
    private static final long MAX_CRASH_BYTES = 256 * 1024L;

    @Override
    public void onCreate() {
        super.onCreate();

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
