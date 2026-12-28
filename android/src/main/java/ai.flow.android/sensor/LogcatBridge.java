package ai.flow.android.sensor;

import android.content.Context;
import android.os.Process;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Unrooted Android equivalent of LegacyPilot's system/logcatd.
 *
 * Streams the app's main, system, and crash logcat buffers on a low-priority background
 * thread and publishes standard cereal AndroidLogEntry events onto the "androidLog" queue
 * (consumed by loggerd into rlog).
 *
 * Also exposes a CrashLogSink hook and getLogRootDir() helper so future Firebase Crashlytics
 * integration can receive live breadcrumbs/errors and locate archived rlog/qlog segments.
 */
public class LogcatBridge {
    private static final String TAG = "LogcatBridge";

    // Matches `logcat -v epoch` lines:
    //   1798443240.123  1234  5678 I TagName : log message
    private static final Pattern EPOCH_LINE = Pattern.compile(
            "^\\s*(\\d+)\\.(\\d+)\\s+(\\d+)\\s+(\\d+)\\s+([VDIWEFA])\\s+(.*?)\\s*:\\s?(.*)$");

    public interface LogCallback {
        void onLog(int bufferId, long tsNs, int priority, int pid, int tid, String tag, String message);
    }

    /**
     * Future Firebase Crashlytics / diagnostics sink hook.
     * Example wiring:
     *   LogcatBridge.setCrashLogSink(new LogcatBridge.CrashLogSink() {
     *     public void log(int priority, String tag, String msg) {
     *       FirebaseCrashlytics.getInstance().log(tag + ": " + msg);
     *     }
     *     public void recordNonFatal(String tag, String msg) {
     *       FirebaseCrashlytics.getInstance().recordException(new RuntimeException(tag + ": " + msg));
     *     }
     *   });
     */
    public interface CrashLogSink {
        void log(int priority, String tag, String message);
        void recordNonFatal(String tag, String message);
    }

    private static volatile CrashLogSink crashLogSink = null;

    public static void setCrashLogSink(CrashLogSink sink) {
        crashLogSink = sink;
    }

    public static CrashLogSink getCrashLogSink() {
        return crashLogSink;
    }

    /**
     * Returns the LegacyPilot realdata directory containing route rlog/qlog segments,
     * matching Path::log_root() and selfdrive/loggerd/config.py.
     */
    public static File getLogRootDir(Context ctx) {
        return new File(ctx.getFilesDir(), "app/.comma/media/0/realdata");
    }

    private final LogCallback callback;
    private volatile boolean running = false;
    private volatile java.lang.Process logcatProcess;
    private Thread readerThread;

    public LogcatBridge(LogCallback callback) {
        this.callback = callback;
    }

    public synchronized void start() {
        if (running) return;
        running = true;
        readerThread = new Thread(this::runLoop, "FlowpilotLogcatd");
        readerThread.setDaemon(true);
        readerThread.start();
    }

    public synchronized void stop() {
        running = false;
        java.lang.Process proc = logcatProcess;
        logcatProcess = null;
        if (proc != null) {
            try {
                proc.destroy();
            } catch (Throwable ignored) {
            }
        }
        Thread t = readerThread;
        readerThread = null;
        if (t != null) {
            t.interrupt();
            try {
                t.join(500);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
    }

    private static int mapPriority(char level) {
        switch (level) {
            case 'V': return Log.VERBOSE;
            case 'D': return Log.DEBUG;
            case 'I': return Log.INFO;
            case 'W': return Log.WARN;
            case 'E': return Log.ERROR;
            case 'F':
            case 'A': return Log.ASSERT;
            default:  return Log.INFO;
        }
    }

    private void runLoop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
        Log.i(TAG, "Starting Android logcatd stream");

        while (running) {
            java.lang.Process proc = null;
            try {
                // -T 1 starts from the most recent entry (avoids dumping huge stale history on every onroad start)
                ProcessBuilder pb = new ProcessBuilder(
                        "/system/bin/logcat", "-T", "1", "-v", "epoch", "-b", "main,system,crash");
                pb.redirectErrorStream(false);
                proc = pb.start();
                logcatProcess = proc;

                try (BufferedReader reader = new BufferedReader(
                        new InputStreamReader(proc.getInputStream(), StandardCharsets.UTF_8), 16 * 1024)) {
                    String line;
                    while (running && (line = reader.readLine()) != null) {
                        if (line.isEmpty() || line.startsWith("---------")) {
                            continue;
                        }
                        Matcher m = EPOCH_LINE.matcher(line);
                        if (!m.matches()) {
                            continue;
                        }
                        long sec = Long.parseLong(m.group(1));
                        String fracStr = m.group(2);
                        long fracNs = 0L;
                        if (fracStr.length() == 3) {
                            fracNs = Long.parseLong(fracStr) * 1_000_000L;
                        } else if (fracStr.length() == 6) {
                            fracNs = Long.parseLong(fracStr) * 1_000L;
                        } else if (fracStr.length() == 9) {
                            fracNs = Long.parseLong(fracStr);
                        } else {
                            fracNs = Long.parseLong(fracStr) * 1_000_000L;
                        }
                        long tsNs = sec * 1_000_000_000L + fracNs;
                        int pid = Integer.parseInt(m.group(3));
                        int tid = Integer.parseInt(m.group(4));
                        int prio = mapPriority(m.group(5).charAt(0));
                        String tag = m.group(6).trim();
                        String msg = m.group(7);

                        if (callback != null) {
                            callback.onLog(0, tsNs, prio, pid, tid, tag, msg);
                        }

                        CrashLogSink sink = crashLogSink;
                        if (sink != null && prio >= Log.WARN) {
                            try {
                                sink.log(prio, tag, msg);
                                if (prio >= Log.ERROR && "AndroidRuntime".equals(tag)) {
                                    sink.recordNonFatal(tag, msg);
                                }
                            } catch (Throwable ignored) {
                            }
                        }
                    }
                }
            } catch (Throwable t) {
                if (running) {
                    Log.w(TAG, "logcatd reader interrupted/restarting: " + t.getMessage());
                }
            } finally {
                if (proc != null) {
                    try {
                        proc.destroy();
                    } catch (Throwable ignored) {
                    }
                }
                if (logcatProcess == proc) {
                    logcatProcess = null;
                }
            }

            if (running) {
                try {
                    Thread.sleep(1000);
                } catch (InterruptedException e) {
                    break;
                }
            }
        }
        Log.i(TAG, "Android logcatd stream stopped");
    }
}
