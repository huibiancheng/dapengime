package com.dapeng.ime;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.Locale;

/**
 * 英文词库（eng.bin）的按需下载与校验。
 *
 * eng.bin（约 400KB，30119 个英文词）不随 APK 分发，放在 GitHub Release
 * （tag {@code dicts-eng-1}）。用户在设置页点「下载」后下到
 * {@code filesDir/ime/eng.bin}——和引擎其它词典同一个目录。下载完 core 的
 * ensure_fresh 会在下一次按键时发现新文件并即时载入，不用重启输入法；
 * 文件不在时英文候选自动关闭，中文输入完全不受影响。
 *
 * 下载完校验大小与 sha256（与 {@code data/dicts.json} 的 english 条目一致），
 * 校验不过就整份作废，不会留半截 eng.bin 给引擎读。
 *
 * 只从 GitHub 下载，不上传任何东西——输入法本身依旧不联网。
 */
public final class EngDict {

    private static final String TAG = "DapengEngDict";

    /** 英文词库地址：挂在固定 tag 上，不随 App 版本变化 */
    public static final String URL =
            "https://github.com/huibiancheng/dapengime/releases/download/dicts-eng-1/eng.bin";

    /** 直连不通时依次尝试的镜像（与 VoicePack 同一组） */
    private static final String[] MIRROR_PREFIXES = {
            "https://gh-proxy.com/",
            "https://ghfast.top/",
            "https://ghproxy.net/",
    };

    /** 与 data/dicts.json 的 english 条目保持一致；重建词库时同步更新 */
    public static final long EXPECT_SIZE = 408991L;
    public static final String EXPECT_SHA256 =
            "567dc3d3a77bc1cc7ace73cf6aeeffc8bf5b76b85ac31d4a60e1591a94ed5857";

    /** 同一时间只允许一个下载线程 */
    private static volatile boolean downloading = false;

    public interface Listener {
        /** 进度回调（主线程）。total 未知时为 -1 */
        void onProgress(long done, long total);

        void onReady();

        void onError(String message);
    }

    private EngDict() {
    }

    /** 引擎词典目录（与 base.fst / candidates.bin 同目录） */
    public static File dir(Context context) {
        return new File(context.getFilesDir(), "ime");
    }

    public static File file(Context context) {
        return new File(dir(context), "eng.bin");
    }

    /** 是否已装好（文件在且大小正确；sha256 在下载时已校验过） */
    public static boolean isReady(Context context) {
        File f = file(context);
        return f.isFile() && f.length() == EXPECT_SIZE;
    }

    public static boolean isDownloading() {
        return downloading;
    }

    /**
     * 后台下载并安装英文词库。回调都在主线程。
     * 已装好会直接回调 onReady。
     */
    public static void download(Context context, Listener listener) {
        final Context app = context.getApplicationContext();
        final Handler main = new Handler(Looper.getMainLooper());
        if (isReady(app)) {
            main.post(listener::onReady);
            return;
        }
        if (downloading) {
            main.post(() -> listener.onError("英文词库正在下载"));
            return;
        }
        downloading = true;

        new Thread(() -> {
            File tmp = new File(app.getCacheDir(), "eng.bin.download");
            try {
                fetch(tmp, listener, main);
                if (tmp.length() != EXPECT_SIZE) {
                    throw new IOException(
                            "大小不对（" + tmp.length() + " ≠ " + EXPECT_SIZE + "）");
                }
                String sha = sha256(tmp);
                if (!sha.equalsIgnoreCase(EXPECT_SHA256)) {
                    throw new IOException("校验和不符，文件可能损坏");
                }
                /* 落到引擎目录：先在目标目录内用临时名写好再 rename 顶上
                   （同目录 rename 是原子的，引擎不会读到半截文件；
                   ensure_fresh 下一次按键就会发现变化并载入） */
                File dir = dir(app);
                if (!dir.isDirectory() && !dir.mkdirs()) {
                    throw new IOException("无法创建词典目录");
                }
                File dst = file(app);
                File staging = new File(dir, "eng.bin.download");
                if (!tmp.renameTo(staging)) {
                    copy(tmp, staging);   /* 跨目录 rename 失败时兜底 */
                }
                if (!staging.renameTo(dst)) {
                    //noinspection ResultOfMethodCallIgnored
                    dst.delete();         /* 个别文件系统不允许覆盖已存在文件 */
                    if (!staging.renameTo(dst)) {
                        throw new IOException("无法写入 eng.bin");
                    }
                }
                main.post(listener::onReady);
            } catch (Throwable t) {
                Log.e(TAG, "英文词库安装失败", t);
                String msg = t.getMessage();
                if (msg == null || msg.isEmpty()) msg = t.toString();
                final String err = msg;
                main.post(() -> listener.onError(err));
            } finally {
                //noinspection ResultOfMethodCallIgnored
                tmp.delete();
                //noinspection ResultOfMethodCallIgnored
                new File(dir(app), "eng.bin.download").delete();
                downloading = false;
            }
        }, "dapeng-engdict-download").start();
    }

    /** 删除已装的英文词库（core 的 ensure_fresh 会发现并立即停用） */
    public static void remove(Context context) {
        //noinspection ResultOfMethodCallIgnored
        file(context).delete();
    }

    // ------------------------------------------------------------------
    // 下载（与 VoicePack 同一套流程：直连 → 镜像、进度回调、完整性检查）
    // ------------------------------------------------------------------

    private static void fetch(File out, Listener listener, Handler main)
            throws IOException {
        IOException last = null;
        for (String url : candidateUrls()) {
            try {
                fetchOnce(url, out, listener, main);
                return;
            } catch (IOException e) {
                Log.w(TAG, "英文词库下载失败（" + url + "）：" + e.getMessage());
                last = e;
                //noinspection ResultOfMethodCallIgnored
                out.delete();
            }
        }
        String detail = last == null ? "" : "（" + last.getMessage() + "）";
        throw new IOException("英文词库下载失败，请检查网络后重试" + detail);
    }

    private static String[] candidateUrls() {
        String[] urls = new String[MIRROR_PREFIXES.length + 1];
        urls[0] = URL;
        for (int i = 0; i < MIRROR_PREFIXES.length; ++i) {
            urls[i + 1] = MIRROR_PREFIXES[i] + URL;
        }
        return urls;
    }

    private static void fetchOnce(String url, File out, Listener listener, Handler main)
            throws IOException {
        HttpURLConnection conn = null;
        try {
            conn = (HttpURLConnection) new URL(url).openConnection();
            conn.setConnectTimeout(20000);
            conn.setReadTimeout(30000);
            conn.setInstanceFollowRedirects(true);
            conn.setRequestProperty("User-Agent", "DapengIME-Android");
            int code = conn.getResponseCode();
            if (code != HttpURLConnection.HTTP_OK) {
                throw new IOException("HTTP " + code);
            }
            long total = conn.getContentLengthLong();
            long done = 0;
            long lastPct = -1;
            byte[] buf = new byte[64 * 1024];
            try (InputStream in = new BufferedInputStream(conn.getInputStream());
                 OutputStream file = new FileOutputStream(out)) {
                int n;
                while ((n = in.read(buf)) > 0) {
                    file.write(buf, 0, n);
                    done += n;
                    long pct = total > 0 ? done * 100 / total : -1;
                    if (pct != lastPct) {
                        lastPct = pct;
                        final long d = done;
                        final long t = total;
                        main.post(() -> listener.onProgress(d, t));
                    }
                }
            }
            if (done == 0) throw new IOException("下载的英文词库是空的");
            if (total > 0 && done != total) {
                throw new IOException("下载不完整（" + done + "/" + total + " 字节）");
            }
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    private static String sha256(File f) throws IOException {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[128 * 1024];
            try (InputStream in = new BufferedInputStream(new FileInputStream(f))) {
                int n;
                while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            }
            StringBuilder sb = new StringBuilder(64);
            for (byte b : md.digest()) {
                sb.append(String.format(Locale.US, "%02x", b));
            }
            return sb.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException("设备不支持 SHA-256", e);
        }
    }

    private static void copy(File src, File dst) throws IOException {
        try (InputStream in = new BufferedInputStream(new FileInputStream(src));
             OutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[128 * 1024];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
    }
}