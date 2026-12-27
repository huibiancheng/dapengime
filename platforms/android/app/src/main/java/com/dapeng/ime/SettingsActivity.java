package com.dapeng.ime;

import android.content.SharedPreferences;

import androidx.annotation.NonNull;

import java.io.File;
import java.util.HashMap;
import java.util.Map;

import io.flutter.embedding.android.FlutterFragmentActivity;
import io.flutter.embedding.engine.FlutterEngine;
import io.flutter.plugin.common.EventChannel;
import io.flutter.plugin.common.MethodCall;
import io.flutter.plugin.common.MethodChannel;

/**
 * 大鹏拼音的设置页 —— Flutter 宿主（add-to-app）。
 *
 * UI 在 apps/settings_embed（Flutter module 薄壳），Dart 代码与桌面端共用
 * apps/settings 那一份；这个类只负责两件事：
 *   1. 拉起 Flutter 引擎，把设置页画出来；
 *   2. 当原生能力的桥：键盘布局、英文词库/语音包的下载与删除、清空用户词库、
 *      沙盒目录，全部转发给 EngDict / VoicePack / SharedPreferences 这些既有
 *      Java API；下载进度经 EventChannel 推回 Dart 侧。
 *
 * 通道协议与 apps/settings/lib/src/android_channel.dart 的 AndroidNativeBridge
 * 一一对应，改任何一边都必须同步改另一边：
 *
 *   MethodChannel 'dapeng_settings/native'
 *     getLayoutMode()            -> int（0=26键 1=九宫格 2=声韵双拼）
 *     setLayoutMode(int mode)
 *     getEngStatus()             -> {installed: bool, bytes: long, downloading: bool}
 *     getVoiceStatus()           -> 同上
 *     downloadEng() / removeEng()
 *     downloadVoice() / removeVoice()
 *     clearUserDict()
 *     getSandboxDir()            -> String（getFilesDir 绝对路径）
 *
 *   EventChannel 'dapeng_settings/events'
 *     {kind: 'eng'|'voice', phase: 'progress'|'ready'|'error',
 *      done: long, total: long, message: String?}
 *     total 未知时推 0（EngDict/VoicePack 用 -1 表示未知）。
 */
public class SettingsActivity extends FlutterFragmentActivity {

    private static final String METHOD_CHANNEL = "dapeng_settings/native";
    private static final String EVENT_CHANNEL = "dapeng_settings/events";
    private static final String PREFS = "dapeng_ime";

    /** 当前下载进度的接收端；页面不在前台/没监听时为 null。 */
    private EventChannel.EventSink progressSink;

    @Override
    public void configureFlutterEngine(@NonNull FlutterEngine flutterEngine) {
        super.configureFlutterEngine(flutterEngine);

        new MethodChannel(
                flutterEngine.getDartExecutor().getBinaryMessenger(), METHOD_CHANNEL)
                .setMethodCallHandler(this::onMethodCall);

        new EventChannel(
                flutterEngine.getDartExecutor().getBinaryMessenger(), EVENT_CHANNEL)
                .setStreamHandler(new EventChannel.StreamHandler() {
                    @Override
                    public void onListen(Object arguments, EventChannel.EventSink events) {
                        progressSink = events;
                    }

                    @Override
                    public void onCancel(Object arguments) {
                        progressSink = null;
                    }
                });
    }

    // ------------------------------------------------------------------
    // MethodChannel：全部跑在主线程，直接调既有 Java API
    // ------------------------------------------------------------------

    private void onMethodCall(MethodCall call, MethodChannel.Result result) {
        switch (call.method) {
            case "getLayoutMode":
                result.success(currentLayoutMode());
                return;

            case "setLayoutMode": {
                Object arg = call.arguments;
                if (!(arg instanceof Integer)) {
                    result.error("bad_args", "setLayoutMode 需要 int 参数", null);
                    return;
                }
                int mode = (Integer) arg;
                if (mode < KeyboardLayout.LAYOUT_26 || mode > KeyboardLayout.LAYOUT_SY) {
                    result.error("bad_args", "非法布局模式：" + mode, null);
                    return;
                }
                /* 与原 Java 设置页一致：layout_mode 和 t9_layout 都要写，
                   老代码路径只认 t9_layout */
                prefs().edit()
                        .putInt("layout_mode", mode)
                        .putBoolean("t9_layout", mode == KeyboardLayout.LAYOUT_T9)
                        .apply();
                result.success(null);
                return;
            }

            case "getEngStatus": {
                Map<String, Object> m = new HashMap<>();
                boolean ready = EngDict.isReady(this);
                m.put("installed", ready);
                m.put("bytes", ready ? EngDict.file(this).length() : 0L);
                m.put("downloading", EngDict.isDownloading());
                result.success(m);
                return;
            }

            case "getVoiceStatus": {
                Map<String, Object> m = new HashMap<>();
                boolean ready = VoicePack.isReady(this);
                m.put("installed", ready);
                m.put("bytes", ready ? VoicePack.installedBytes(this) : 0L);
                m.put("downloading", VoicePack.isDownloading());
                result.success(m);
                return;
            }

            case "downloadEng":
                EngDict.download(this, new EngDict.Listener() {
                    @Override
                    public void onProgress(long done, long total) {
                        emit("eng", "progress", done, total, null);
                    }

                    @Override
                    public void onReady() {
                        emit("eng", "ready", 0, 0, null);
                    }

                    @Override
                    public void onError(String message) {
                        emit("eng", "error", 0, 0, message);
                    }
                });
                result.success(null);
                return;

            case "removeEng":
                EngDict.remove(this);
                result.success(null);
                return;

            case "downloadVoice":
                VoicePack.download(this, new VoicePack.Listener() {
                    @Override
                    public void onProgress(long done, long total) {
                        emit("voice", "progress", done, total, null);
                    }

                    @Override
                    public void onReady() {
                        emit("voice", "ready", 0, 0, null);
                    }

                    @Override
                    public void onError(String message) {
                        emit("voice", "error", 0, 0, message);
                    }
                });
                result.success(null);
                return;

            case "removeVoice":
                VoicePack.remove(this);
                result.success(null);
                return;

            case "clearUserDict":
                clearUserDict();
                result.success(null);
                return;

            case "getSandboxDir":
                result.success(getFilesDir().getAbsolutePath());
                return;

            default:
                result.notImplemented();
        }
    }

    // ------------------------------------------------------------------
    // 原生侧的小工具
    // ------------------------------------------------------------------

    /** 沿用原 Java 设置页的读法：layout_mode 优先，老数据退回 t9_layout。 */
    private int currentLayoutMode() {
        SharedPreferences sp = prefs();
        int mode = sp.getInt("layout_mode", -1);
        if (mode < KeyboardLayout.LAYOUT_26 || mode > KeyboardLayout.LAYOUT_SY) {
            mode = sp.getBoolean("t9_layout", false)
                    ? KeyboardLayout.LAYOUT_T9 : KeyboardLayout.LAYOUT_26;
        }
        return mode;
    }

    private SharedPreferences prefs() {
        return getSharedPreferences(PREFS, MODE_PRIVATE);
    }

    private void clearUserDict() {
        /* 输入法服务与设置页同属一个应用，getFilesDir() 相同 */
        //noinspection ResultOfMethodCallIgnored
        new File(getFilesDir(), "user.txt").delete();
        //noinspection ResultOfMethodCallIgnored
        new File(getFilesDir(), "user.dat").delete();
        DapengImeService.notifyUserDictCleared();
    }

    /**
     * 把下载事件推给 Dart 侧。EngDict/VoicePack 的回调本来就在主线程；
     * 页面已销毁或引擎已断开时 sink 失效，宁可丢事件也不能让下载线程崩进程
     * ——Dart 侧回到前台会重拉状态，丢几条进度无所谓。
     */
    private void emit(String kind, String phase, long done, long total, String message) {
        final EventChannel.EventSink sink = progressSink;
        if (sink == null) return;
        Map<String, Object> event = new HashMap<>();
        event.put("kind", kind);
        event.put("phase", phase);
        event.put("done", done);
        // total 未知时 EngDict/VoicePack 传 -1，Dart 侧把 <=0 当未知
        event.put("total", total > 0 ? total : 0);
        if (message != null) event.put("message", message);
        try {
            sink.success(event);
        } catch (Throwable ignored) {
            progressSink = null;
        }
    }
}