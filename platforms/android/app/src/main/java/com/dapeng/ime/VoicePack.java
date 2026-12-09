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
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * 语音包（模型文件）的按需下载与校验。
 *
 * 模型约 30MB，打进 APK 会让每个用户都白背这份体积。现在 APK 里只有 sherpa 的
 * native 库，模型放在 GitHub Release（tag {@code voice}）里，第一次长按空格说话时
 * 才下载，解压到 {@code filesDir/voice/}，之后一直复用。
 *
 * 语音包自带 {@code manifest.txt}（每行「sha256 大小 文件名」），下载完逐个校验，
 * 校验不过就整包作废，不会留下半截模型让 native 层崩进程。
 *
 * 只从 GitHub 下载模型，不上传任何东西——输入法本身依旧不联网。
 */
public final class VoicePack {

    private static final String TAG = "DapengVoice";

    /** 语音包地址：挂在固定 tag 上，不随 App 版本变化 */
    public static final String URL =
            "https://github.com/huibiancheng/dapengime/releases/download/voice/dapeng-voice-zh.zip";

    /** 直连不通时依次尝试的镜像（国内访问 github.com 经常超时） */
    private static final String[] MIRROR_PREFIXES = {
            "https://gh-proxy.com/",
            "https://ghfast.top/",
            "https://ghproxy.net/",
    };

    /** 下载提示用的体积（实际以服务端 Content-Length 为准） */
    public static final long SIZE_HINT = 30L * 1024 * 1024;

    private static final String[] REQUIRED = {
            "encoder-epoch-99-avg-1.int8.onnx",
            "decoder-epoch-99-avg-1.onnx",
            "joiner-epoch-99-avg-1.int8.onnx",
            "tokens.txt",
    };

    private static final String MANIFEST = "manifest.txt";
    private static final String MARKER = ".installed";

    /** 同一时间只允许一个下载线程 */
    private static volatile boolean downloading = false;

    public interface Listener {
        /** 进度回调（主线程）。total 未知时为 -1 */
        void onProgress(long done, long total);

        void onReady();

        void onError(String message);
    }

    private VoicePack() {
    }

    /** 模型目录 */
    public static File dir(Context context) {
        return new File(context.getFilesDir(), "voice");
    }

    /** 模型是否已装好（文件齐 + 有安装标记） */
    public static boolean isReady(Context context) {
        File d = dir(context);
        if (!new File(d, MARKER).isFile()) return false;
        for (String name : REQUIRED) {
            File f = new File(d, name);
            if (!f.isFile() || f.length() == 0) return false;
        }
        return true;
    }

    /** 已占用的磁盘体积（设置页展示用） */
    public static long installedBytes(Context context) {
        long sum = 0;
        File d = dir(context);
        File[] files = d.listFiles();
        if (files == null) return 0;
        for (File f : files) sum += f.length();
        return sum;
    }

    public static boolean isDownloading() {
        return downloading;
    }

    /**
     * 后台下载并安装语音包。回调都在主线程。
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
            main.post(() -> listener.onError("语音包正在下载中"));
            return;
        }
        downloading = true;

        new Thread(() -> {
            File tmpZip = new File(app.getCacheDir(), "voice-pack.zip");
            File tmpDir = new File(app.getFilesDir(), "voice.part");
            try {
                deleteTree(tmpDir);
                long total = fetch(tmpZip, listener, main);
                Log.i(TAG, "语音包下载完成 " + tmpZip.length() + " 字节（total=" + total + "）");
                unpack(tmpZip, tmpDir);

                File dst = dir(app);
                deleteTree(dst);
                if (!tmpDir.renameTo(dst)) {
                    /* 跨目录 rename 偶发失败：退化成逐个搬 */
                    copyTree(tmpDir, dst);
                    deleteTree(tmpDir);
                }

                main.post(listener::onReady);
            } catch (Throwable t) {
                Log.e(TAG, "语音包安装失败", t);
                String msg = t.getMessage();
                if (msg == null || msg.isEmpty()) msg = t.toString();
                final String err = msg;
                deleteTree(tmpDir);
                main.post(() -> listener.onError(err));
            } finally {
                //noinspection ResultOfMethodCallIgnored
                tmpZip.delete();
                downloading = false;
            }
        }, "dapeng-voice-download").start();
    }

    /** 删除已安装的语音包（下次使用时重新下载） */
    public static void remove(Context context) {
        deleteTree(dir(context));
    }

    // ------------------------------------------------------------------
    // 下载
    // ------------------------------------------------------------------

    /**
     * 依次尝试直连与镜像，全都不通才报错。
     * 换源时从头下载（临时文件先删掉），进度会重新从 0 开始。
     */
    private static long fetch(File out, Listener listener, Handler main) throws IOException {
        IOException last = null;
        for (String url : candidateUrls()) {
            try {
                return fetchOnce(url, out, listener, main);
            } catch (IOException e) {
                Log.w(TAG, "语音包下载失败（" + url + "）：" + e.getMessage());
                last = e;
                //noinspection ResultOfMethodCallIgnored
                out.delete();
            }
        }
        String detail = last == null ? "" : "（" + last.getMessage() + "）";
        throw new IOException("语音包下载失败，请检查网络后重试" + detail);
    }

    private static String[] candidateUrls() {
        String[] urls = new String[MIRROR_PREFIXES.length + 1];
        urls[0] = URL;
        for (int i = 0; i < MIRROR_PREFIXES.length; ++i) {
            urls[i + 1] = MIRROR_PREFIXES[i] + URL;
        }
        return urls;
    }

    private static long fetchOnce(String url, File out, Listener listener, Handler main)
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
            if (done == 0) throw new IOException("下载到的语音包是空的");
            if (total > 0 && done != total) {
                throw new IOException("下载不完整（" + done + "/" + total + " 字节）");
            }
            return total;
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    // ------------------------------------------------------------------
    // 解压与校验
    // ------------------------------------------------------------------

    /** 解压 → 按 manifest 校验 → 打安装标记。下载流程用它，测试也用它跑真实 zip。 */
    static void unpack(File zip, File dir) throws IOException {
        extract(zip, dir);
        verify(dir);
        writeMarker(dir);
    }

    private static void extract(File zip, File dir) throws IOException {
        if (!dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("无法创建语音包目录");
        }
        try (ZipInputStream in = new ZipInputStream(new BufferedInputStream(new FileInputStream(zip)))) {
            ZipEntry e;
            byte[] buf = new byte[64 * 1024];
            while ((e = in.getNextEntry()) != null) {
                String name = e.getName();
                if (e.isDirectory()) continue;
                if (name.contains("/") || name.contains("\\") || name.startsWith("..")) {
                    throw new IOException("语音包里有意外的路径：" + name);
                }
                File f = new File(dir, name);
                try (OutputStream out = new FileOutputStream(f)) {
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                }
            }
        }
    }

    /** 按 manifest.txt 校验每个文件的 sha256 与大小，缺一个都不算数 */
    private static void verify(File dir) throws IOException {
        File manifest = new File(dir, MANIFEST);
        if (!manifest.isFile()) throw new IOException("语音包缺少 manifest.txt");
        Map<String, String[]> expected = new LinkedHashMap<>();
        for (String line : readLines(manifest)) {
            String s = line.trim();
            if (s.isEmpty() || s.startsWith("#")) continue;
            String[] parts = s.split("\\s+");
            if (parts.length != 3) throw new IOException("manifest.txt 格式不对：" + s);
            expected.put(parts[2], new String[]{parts[0], parts[1]});
        }
        List<String> missing = new ArrayList<>();
        for (String name : REQUIRED) {
            String[] want = expected.get(name);
            if (want == null) {
                missing.add(name);
                continue;
            }
            File f = new File(dir, name);
            if (!f.isFile()) {
                missing.add(name);
                continue;
            }
            long size = Long.parseLong(want[1]);
            if (f.length() != size) {
                throw new IOException(name + " 大小不对（" + f.length() + " ≠ " + size + "）");
            }
            String sha = sha256(f);
            if (!sha.equalsIgnoreCase(want[0])) {
                throw new IOException(name + " 校验和不匹配");
            }
        }
        if (!missing.isEmpty()) {
            throw new IOException("语音包缺少文件：" + String.join("、", missing));
        }
    }

    private static void writeMarker(File dir) throws IOException {
        try (OutputStream out = new FileOutputStream(new File(dir, MARKER))) {
            out.write(String.format(Locale.US, "%d\n", System.currentTimeMillis()).getBytes("UTF-8"));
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
            for (byte b : md.digest()) sb.append(String.format(Locale.US, "%02x", b));
            return sb.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException("设备不支持 SHA-256", e);
        }
    }

    private static List<String> readLines(File f) throws IOException {
        List<String> out = new ArrayList<>();
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.InputStreamReader(new FileInputStream(f), "UTF-8"))) {
            String line;
            while ((line = r.readLine()) != null) out.add(line);
        }
        return out;
    }

    // ------------------------------------------------------------------
    // 文件工具
    // ------------------------------------------------------------------

    static void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File k : kids) deleteTree(k);
            }
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }

    private static void copyTree(File src, File dst) throws IOException {
        if (!dst.isDirectory() && !dst.mkdirs()) throw new IOException("无法创建 " + dst);
        File[] kids = src.listFiles();
        if (kids == null) throw new IOException("读取 " + src + " 失败");
        byte[] buf = new byte[128 * 1024];
        for (File k : kids) {
            File target = new File(dst, k.getName());
            if (k.isDirectory()) {
                copyTree(k, target);
                continue;
            }
            try (InputStream in = new BufferedInputStream(new FileInputStream(k));
                 OutputStream out = new FileOutputStream(target)) {
                int n;
                while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            }
        }
    }
}
