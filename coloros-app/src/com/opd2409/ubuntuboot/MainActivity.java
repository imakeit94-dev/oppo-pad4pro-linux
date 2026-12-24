package com.opd2409.ubuntuboot;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

import java.io.BufferedReader;
import java.io.InputStreamReader;

public class MainActivity extends Activity {
    private static final String SCRIPT = "/data/adb/opd-ubuntu/boot-ubuntu.sh";
    private AlertDialog currentDialog;
    private boolean launching = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        showConfirmDialog();
    }

    private void showConfirmDialog() {
        currentDialog = new AlertDialog.Builder(this)
                .setTitle("切换至 Ubuntu 26.04")
                .setMessage("零闪存安全热启动，不修改 ColorOS 分区。\n\n"
                        + "• 日常模式：无时间限制，支持拓展坞、外放与双麦克风\n"
                        + "• 安全体验：10 分钟后自动重启回 ColorOS\n\n"
                        + "在 Ubuntu 中选择「重启」或长按电源键即可回到 ColorOS。")
                .setPositiveButton("日常模式（无限时）", (d, w) -> launchUbuntu("--dock"))
                .setNeutralButton("安全体验（10 分钟）", (d, w) -> launchUbuntu("--dock-session-600"))
                .setNegativeButton("取消", (d, w) -> finish())
                .setOnCancelListener(d -> {
                    if (!launching) {
                        finish();
                    }
                })
                .show();
    }

    private void launchUbuntu(final String modeArg) {
        launching = true;
        if (currentDialog != null && currentDialog.isShowing()) {
            currentDialog.dismiss();
        }

        currentDialog = new AlertDialog.Builder(this)
                .setTitle("正在切换至 Ubuntu...")
                .setMessage("正在整理 Stage-2 安全内存并准备热启动（约需 2~4 秒），请勿熄屏...")
                .setCancelable(false)
                .show();

        final Handler mainHandler = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            StringBuilder out = new StringBuilder();
            int exitCode = -1;
            try {
                String cmd = "if [ ! -x " + SCRIPT + " ]; then "
                        + "echo 'MISSING_LAUNCHER: " + SCRIPT + "' >&2; exit 127; fi; "
                        + "sh " + SCRIPT + " " + modeArg;
                ProcessBuilder pb = new ProcessBuilder("su", "-c", cmd);
                pb.redirectErrorStream(true);
                Process p = pb.start();
                try (BufferedReader br = new BufferedReader(
                        new InputStreamReader(p.getInputStream()))) {
                    String line;
                    while ((line = br.readLine()) != null) {
                        if (out.length() < 2048) {
                            out.append(line).append('\n');
                        }
                    }
                }
                exitCode = p.waitFor();
            } catch (Exception e) {
                out.append(e.getClass().getSimpleName()).append(": ").append(e.getMessage());
            }

            final int code = exitCode;
            final String log = out.toString().trim();
            mainHandler.post(() -> {
                if (isFinishing() || isDestroyed()) {
                    return;
                }
                if (currentDialog != null && currentDialog.isShowing()) {
                    currentDialog.dismiss();
                }
                String hint = (code == 1 || code == 13 || log.isEmpty())
                        ? "请先打开 KernelSU 管理器，在「超级用户」中授予「切换 Ubuntu」Root 权限后再重试。"
                        : "启动器返回错误（退出码 " + code + "）：";
                String detail = log.isEmpty() ? hint : (hint + "\n\n" + log);
                currentDialog = new AlertDialog.Builder(MainActivity.this)
                        .setTitle("未能切换至 Ubuntu")
                        .setMessage(detail)
                        .setPositiveButton("知道了", (d, w) -> finish())
                        .setOnCancelListener(d -> finish())
                        .show();
            });
        }).start();
    }

    @Override
    protected void onDestroy() {
        if (currentDialog != null && currentDialog.isShowing()) {
            currentDialog.dismiss();
        }
        super.onDestroy();
    }
}
