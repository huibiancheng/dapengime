package com.dapeng.ime;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * 语音包安装逻辑的回归测试（纯 JVM，不需要模拟器、不需要网络）。
 *
 * <p>守住的东西：
 * <ul>
 *   <li>合法的语音包能解开并通过 manifest 校验、打上安装标记</li>
 *   <li>校验和不匹配 → 必须报错，不能把坏模型留在目录里让 native 层崩进程</li>
 *   <li>缺少模型文件 → 报错</li>
 *   <li>zip 里出现 ../ 路径 → 拒绝解压（防 zip-slip）</li>
 * </ul>
 *
 * <p>跑法：test/run_android_tests.sh（需要 android.jar 仅用于编译期）。
 */
public final class VoicePackTest {

    private static int passed = 0;
    private static final List<String> failures = new ArrayList<>();

    private static void check(String name, boolean ok, String detail) {
        if (ok) {
            passed++;
            System.out.println("  PASS  " + name);
        } else {
            failures.add(name + "  ←  " + detail);
            System.out.println("  FAIL  " + name + "  ←  " + detail);
        }
    }

    private static final String[] REQUIRED = {
            "encoder-epoch-99-avg-1.int8.onnx",
            "decoder-epoch-99-avg-1.onnx",
            "joiner-epoch-99-avg-1.int8.onnx",
            "tokens.txt",
    };

    /* ---------------------------------------------------------------- */
    /* 造包工具                                                         */
    /* ---------------------------------------------------------------- */

    private static byte[] fakeModel(String name) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 300; ++i) sb.append(name).append('-').append(i).append('\n');
        return sb.toString().getBytes();
    }

    private static String sha256(byte[] data) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            StringBuilder sb = new StringBuilder(64);
            for (byte b : md.digest(data)) sb.append(String.format(Locale.US, "%02x", b));
            return sb.toString();
        } catch (Exception e) {
            throw new RuntimeException(e);
        }
    }

    /** 按 manifest 规则拼出清单：每行「sha256  大小  文件名」 */
    private static String manifestFor(Map<String, byte[]> files) {
        StringBuilder sb = new StringBuilder();
        for (Map.Entry<String, byte[]> e : files.entrySet()) {
            sb.append(sha256(e.getValue())).append("  ")
                    .append(e.getValue().length).append("  ")
                    .append(e.getKey()).append('\n');
        }
        return sb.toString();
    }

    private static void writeZip(File zip, Map<String, byte[]> entries) throws IOException {
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            for (Map.Entry<String, byte[]> e : entries.entrySet()) {
                out.putNextEntry(new ZipEntry(e.getKey()));
                out.write(e.getValue());
                out.closeEntry();
            }
        }
    }

    private static Map<String, byte[]> goodEntries() {
        Map<String, byte[]> files = new LinkedHashMap<>();
        for (String name : REQUIRED) files.put(name, fakeModel(name));
        return files;
    }

    private static File buildPack(File dir, Map<String, byte[]> files,
                                  String manifest, boolean withManifest) throws IOException {
        Map<String, byte[]> entries = new LinkedHashMap<>(files);
        if (withManifest) entries.put("manifest.txt", manifest.getBytes("UTF-8"));
        File zip = new File(dir, "pack-" + System.nanoTime() + ".zip");
        writeZip(zip, entries);
        return zip;
    }

    /** 期望 unpack 抛 IOException，且消息里含关键字 */
    private static void expectFail(String name, File zip, File target, String keyword) {
        try {
            VoicePack.unpack(zip, target);
            check(name, false, "本应抛异常，实际解包成功了");
        } catch (IOException e) {
            String msg = e.getMessage() == null ? "" : e.getMessage();
            check(name, msg.contains(keyword), "异常信息里没有「" + keyword + "」：" + msg);
            check(name + "（不留安装标记）", !new File(target, ".installed").isFile(),
                    "校验失败后仍写了 .installed");
        }
    }

    /* ---------------------------------------------------------------- */
    /* 用例                                                             */
    /* ---------------------------------------------------------------- */

    private static void testGoodPack() throws Exception {
        System.out.println("[1] 合法语音包：解压 + 校验 + 安装标记");
        File work = new File(System.getProperty("java.io.tmpdir"), "voicepack-good-" + System.nanoTime());
        File target = new File(work, "installed");
        //noinspection ResultOfMethodCallIgnored
        work.mkdirs();

        Map<String, byte[]> files = goodEntries();
        File zip = buildPack(work, files, manifestFor(files), true);

        VoicePack.unpack(zip, target);
        check("unpack 不抛异常", true, "");
        boolean allThere = true;
        for (String name : REQUIRED) {
            if (!new File(target, name).isFile()) {
                allThere = false;
                System.out.println("    缺少 " + name);
            }
        }
        check("4 个模型文件都在", allThere, "目录内容不全");
        check("manifest.txt 也解出来了", new File(target, "manifest.txt").isFile(), "清单没解出来");
        check(".installed 标记存在", new File(target, ".installed").isFile(), "标记没写");
        check("tokens.txt 大小一致",
                new File(target, "tokens.txt").length() == files.get("tokens.txt").length,
                "大小对不上");
    }

    private static void testShaMismatch() throws Exception {
        System.out.println("[2] 校验和不匹配必须拒绝安装");
        File work = new File(System.getProperty("java.io.tmpdir"), "voicepack-sha-" + System.nanoTime());
        File target = new File(work, "installed");
        //noinspection ResultOfMethodCallIgnored
        work.mkdirs();

        Map<String, byte[]> files = goodEntries();
        /* 清单里把 tokens.txt 的校验和写成另一个文件的（大小保持一致，只有 sha 不对） */
        StringBuilder sb = new StringBuilder();
        for (Map.Entry<String, byte[]> e : files.entrySet()) {
            String sha = "tokens.txt".equals(e.getKey())
                    ? sha256(fakeModel("别的模型")) : sha256(e.getValue());
            sb.append(sha).append("  ").append(e.getValue().length).append("  ")
                    .append(e.getKey()).append('\n');
        }
        File zip = buildPack(work, files, sb.toString(), true);
        expectFail("sha 不匹配报错", zip, target, "校验和不匹配");
    }

    private static void testMissingFile() throws Exception {
        System.out.println("[3] 包内缺模型文件必须拒绝安装");
        File work = new File(System.getProperty("java.io.tmpdir"), "voicepack-miss-" + System.nanoTime());
        File target = new File(work, "installed");
        //noinspection ResultOfMethodCallIgnored
        work.mkdirs();

        Map<String, byte[]> files = goodEntries();
        files.remove("tokens.txt");
        File zip = buildPack(work, files, manifestFor(files), true);
        expectFail("缺文件报错", zip, target, "缺少文件");
    }

    private static void testNoManifest() throws Exception {
        System.out.println("[4] 没有 manifest.txt 的包必须拒绝");
        File work = new File(System.getProperty("java.io.tmpdir"), "voicepack-nomani-" + System.nanoTime());
        File target = new File(work, "installed");
        //noinspection ResultOfMethodCallIgnored
        work.mkdirs();

        Map<String, byte[]> files = goodEntries();
        File zip = buildPack(work, files, "", false);
        expectFail("缺 manifest 报错", zip, target, "manifest.txt");
    }

    private static void testZipSlip() throws Exception {
        System.out.println("[5] zip 里的 ../ 路径必须拒绝（zip-slip）");
        File work = new File(System.getProperty("java.io.tmpdir"), "voicepack-slip-" + System.nanoTime());
        File target = new File(work, "installed");
        //noinspection ResultOfMethodCallIgnored
        work.mkdirs();

        Map<String, byte[]> files = goodEntries();
        Map<String, byte[]> entries = new LinkedHashMap<>(files);
        entries.put("manifest.txt", manifestFor(files).getBytes("UTF-8"));
        entries.put("../evil.txt", "should not escape".getBytes());
        File zip = new File(work, "slip.zip");
        writeZip(zip, entries);

        expectFail("zip-slip 报错", zip, target, "意外的路径");
        check("父目录没被写入", !new File(work, "evil.txt").exists(), "evil.txt 被写出到目标目录外");
    }

    private static int countFiles(File dir) {
        File[] list = dir.listFiles(f -> !f.getName().startsWith("."));
        return list == null ? 0 : list.length;
    }

    public static void main(String[] args) throws Exception {
        testGoodPack();
        testShaMismatch();
        testMissingFile();
        testNoManifest();
        testZipSlip();

        System.out.println();
        if (failures.isEmpty()) {
            System.out.println("全部通过：" + passed + " 项");
        } else {
            System.out.println("失败 " + failures.size() + " 项：");
            for (String f : failures) System.out.println("  - " + f);
            System.exit(1);
        }
    }
}
