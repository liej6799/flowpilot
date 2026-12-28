package ai.flow.android.sensor;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.Uri;
import android.os.Build;
import android.os.Process;
import android.provider.Settings;
import android.util.Log;

import com.google.android.gms.tasks.Tasks;
import com.google.firebase.FirebaseApp;
import com.google.firebase.auth.FirebaseAuth;
import com.google.firebase.crashlytics.FirebaseCrashlytics;
import com.google.firebase.storage.FirebaseStorage;
import com.google.firebase.storage.StorageMetadata;
import com.google.firebase.storage.StorageReference;
import com.google.firebase.storage.UploadTask;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CancellationException;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.TimeUnit;
import java.util.zip.GZIPOutputStream;

import org.json.JSONObject;

import ai.flow.common.ParamsInterface;

/**
 * Android offroad Firebase uploader + Crashlytics bridge matching LegacyPilot's
 * selfdrive/loggerd/uploader.py semantics:
 *
 * 1. Firebase Crashlytics:
 *    - Attaches device/version/branch/commit custom keys and DongleId user ID.
 *    - Registers as LogcatBridge.CrashLogSink for live WARN/ERROR breadcrumbs & non-fatals.
 * 2. Firebase Cloud Storage (strictly offroad + Wi-Fi only):
 *    - Scans realdata/<route>--<seg> chronologically, skipping active *.lock segments.
 *    - Uploads qlog first, then rlog, gzipped on the fly to:
 *        routes/<dongleId>/<route>--<seg>/{qlog.gz,rlog.gz}
 *    - Marks completed files with sibling <name>.uploaded markers (Android-safe equivalent
 *      of LegacyPilot's user.upload xattr) so they are never re-uploaded and deleter.py
 *      can reclaim space cleanly when needed.
 *    - Immediately cancels any in-flight upload if the device transitions onroad.
 *    - Gracefully idles if android/google-services.json was not bundled into the APK.
 */
public class FirebaseLogUploader {
    private static final String TAG = "FirebaseLogUploader";
    private static final String UPLOADED_SUFFIX = ".uploaded";
    private static final String TMP_GZ_SUFFIX = ".gz.tmp";
    private static final long IDLE_SLEEP_MS = 15_000L;
    private static final long MIN_BACKOFF_MS = 2_000L;
    private static final long MAX_BACKOFF_MS = 120_000L;
    private static final long PYTHON_ERR_DEDUPE_MS = 30_000L;

    private static volatile boolean sFirebaseReady = false;
    private static final Map<String, Long> sRecentPythonErrors = new ConcurrentHashMap<>();

    public static final class PythonDaemonException extends RuntimeException {
        public PythonDaemonException(String message) {
            super(message);
        }
    }

    /**
     * Called from libloggerd.so whenever logmessaged publishes an ERROR/CRITICAL/exception
     * record on cereal "errorLogMessage" (from any Python daemon: controlsd, plannerd,
     * paramsd, navd, thermald, manager, etc.). Forwards it to Firebase Crashlytics as a
     * structured non-fatal exception grouped by (daemon, filename, lineno).
     */
    public static void onPythonErrorLog(String jsonRecord) {
        if (!sFirebaseReady || jsonRecord == null || jsonRecord.isEmpty()) {
            return;
        }
        try {
            String daemon = "python";
            String msg = jsonRecord;
            String filename = "unknown.py";
            String funcName = "unknown";
            int lineno = 0;
            String excInfo = "";

            try {
                JSONObject obj = new JSONObject(jsonRecord);
                msg = obj.optString("msg", jsonRecord);
                filename = obj.optString("filename", filename);
                funcName = obj.optString("funcName", funcName);
                lineno = obj.optInt("lineno", 0);
                excInfo = obj.optString("exc_info", "");
                JSONObject ctxObj = obj.optJSONObject("ctx");
                if (ctxObj != null) {
                    daemon = ctxObj.optString("daemon", daemon);
                }
            } catch (Throwable ignored) {
            }

            String shortMsg = msg.length() > 240 ? msg.substring(0, 240) : msg;
            String sig = daemon + "|" + filename + ":" + lineno + "|" + shortMsg;
            long now = System.currentTimeMillis();
            Long prev = sRecentPythonErrors.get(sig);
            if (prev != null && (now - prev) < PYTHON_ERR_DEDUPE_MS) {
                return;
            }
            sRecentPythonErrors.put(sig, now);
            if (sRecentPythonErrors.size() > 128) {
                sRecentPythonErrors.clear();
            }

            FirebaseCrashlytics crashlytics = FirebaseCrashlytics.getInstance();
            crashlytics.log("Python[" + daemon + "] " + filename + ":" + lineno + " " + shortMsg);
            if (excInfo != null && !excInfo.isEmpty()) {
                String tb = excInfo.length() > 4000 ? excInfo.substring(0, 4000) : excInfo;
                crashlytics.log(tb);
            }

            PythonDaemonException ex = new PythonDaemonException("[" + daemon + "] " + shortMsg);
            ex.setStackTrace(new StackTraceElement[]{
                    new StackTraceElement("python." + daemon, funcName, filename, Math.max(1, lineno))
            });
            crashlytics.recordException(ex);
            Log.i(TAG, "Reported Python error to Crashlytics: [" + daemon + "] " + filename + ":" + lineno + " " + shortMsg);
        } catch (Throwable t) {
            Log.w(TAG, "Failed reporting Python error to Crashlytics: " + t.getMessage());
        }
    }

    private final Context ctx;
    private final ParamsInterface params;
    private volatile boolean firebaseReady = false;
    private volatile boolean running = false;
    private volatile UploadTask activeUploadTask = null;
    private Thread workerThread;
    private boolean authAttempted = false;
    private String lastReportedError = null;

    public FirebaseLogUploader(Context ctx, ParamsInterface params) {
        this.ctx = ctx.getApplicationContext();
        this.params = params;
        initFirebase();
    }

    public boolean isFirebaseReady() {
        return firebaseReady;
    }

    private void initFirebase() {
        try {
            FirebaseApp app = null;
            List<FirebaseApp> apps = FirebaseApp.getApps(ctx);
            if (apps != null && !apps.isEmpty()) {
                app = apps.get(0);
            } else {
                app = FirebaseApp.initializeApp(ctx);
            }
            if (app == null) {
                Log.i(TAG, "Firebase not configured (no google-services.json); Crashlytics & offroad Storage uploader idle");
                firebaseReady = false;
                sFirebaseReady = false;
                return;
            }
            firebaseReady = true;
            sFirebaseReady = true;

            String dongleId = readDongleId();
            String version = readParamFile("Version", "unknown");
            String branch = readParamFile("GitBranch", "unknown");
            String commit = readParamFile("GitCommit", "unknown");

            FirebaseCrashlytics crashlytics = FirebaseCrashlytics.getInstance();
            crashlytics.setCrashlyticsCollectionEnabled(true);
            crashlytics.setUserId(dongleId);
            crashlytics.setCustomKey("version", version);
            crashlytics.setCustomKey("git_branch", branch);
            crashlytics.setCustomKey("git_commit", commit);
            crashlytics.setCustomKey("device_model", Build.MODEL);
            crashlytics.setCustomKey("device_manufacturer", Build.MANUFACTURER);

            LogcatBridge.setCrashLogSink(new LogcatBridge.CrashLogSink() {
                @Override
                public void log(int priority, String tag, String message) {
                    try {
                        crashlytics.log(priorityChar(priority) + "/" + tag + ": " + message);
                    } catch (Throwable ignored) {
                    }
                }

                @Override
                public void recordNonFatal(String tag, String message) {
                    try {
                        crashlytics.recordException(new RuntimeException(tag + ": " + message));
                    } catch (Throwable ignored) {
                    }
                }
            });

            Log.i(TAG, "Firebase Crashlytics & Storage initialized (dongleId=" + dongleId + ")");
        } catch (Throwable t) {
            firebaseReady = false;
            Log.w(TAG, "Firebase initialization skipped/failed: " + t.getMessage());
        }
    }

    private static char priorityChar(int p) {
        switch (p) {
            case Log.WARN: return 'W';
            case Log.ERROR: return 'E';
            case Log.ASSERT: return 'F';
            default: return 'I';
        }
    }

    private File getParamsDir() {
        return new File(ctx.getFilesDir(), "app/.comma/params/d");
    }

    /**
     * Reads openpilot params directly from files/app/.comma/params/d/<key> instead of
     * sharing AndroidLauncher's single-threaded ZMQ ParamsClient socket across threads.
     */
    private String readParamFile(String key, String fallback) {
        try {
            File f = new File(getParamsDir(), key);
            if (!f.isFile() || f.length() <= 0 || f.length() > 4096) {
                return fallback;
            }
            byte[] buf = new byte[(int) f.length()];
            try (FileInputStream in = new FileInputStream(f)) {
                int off = 0;
                int n;
                while (off < buf.length && (n = in.read(buf, off, buf.length - off)) > 0) {
                    off += n;
                }
                String v = new String(buf, 0, off, StandardCharsets.UTF_8).trim();
                if (!v.isEmpty()) {
                    return v;
                }
            }
        } catch (Throwable ignored) {
        }
        return fallback;
    }

    private String readDongleId() {
        String id = readParamFile("DongleId", null);
        if (id != null && !id.isEmpty()) {
            return id;
        }
        try {
            String androidId = Settings.Secure.getString(ctx.getContentResolver(), Settings.Secure.ANDROID_ID);
            if (androidId != null && !androidId.trim().isEmpty()) {
                return androidId.trim();
            }
        } catch (Throwable ignored) {
        }
        return "unknown";
    }

    private boolean isOnroad() {
        return "1".equals(readParamFile("IsOnroad", "0"));
    }

    private boolean isLoggingEnabled() {
        String dp = readParamFile("dp_logging", "1");
        String dis = readParamFile("DisableLogging", "0");
        return "1".equals(dp) && !"1".equals(dis);
    }

    private boolean isUnmeteredWifiConnected() {
        try {
            ConnectivityManager cm = (ConnectivityManager) ctx.getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm == null) return false;
            Network active = cm.getActiveNetwork();
            if (active == null) return false;
            NetworkCapabilities caps = cm.getNetworkCapabilities(active);
            if (caps == null) return false;
            return caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)
                    && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                    && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED);
        } catch (Throwable t) {
            return false;
        }
    }

    public synchronized void start() {
        if (running) return;
        running = true;
        workerThread = new Thread(this::runLoop, "FlowpilotFirebaseUploader");
        workerThread.setDaemon(true);
        workerThread.start();
    }

    public synchronized void stop() {
        running = false;
        UploadTask task = activeUploadTask;
        activeUploadTask = null;
        if (task != null) {
            try {
                task.cancel();
            } catch (Throwable ignored) {
            }
        }
        Thread t = workerThread;
        workerThread = null;
        if (t != null) {
            t.interrupt();
            try {
                t.join(500);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
    }

    private void ensureAuthIfAvailable() {
        if (authAttempted) return;
        authAttempted = true;
        try {
            FirebaseAuth auth = FirebaseAuth.getInstance();
            if (auth.getCurrentUser() == null) {
                Tasks.await(auth.signInAnonymously(), 10, TimeUnit.SECONDS);
                Log.i(TAG, "Firebase Anonymous Auth signed in for Storage uploads");
            }
        } catch (Throwable t) {
            // Anonymous auth is optional; Storage rules may allow direct project access or auth may be disabled.
            Log.d(TAG, "Firebase Anonymous Auth not active (" + t.getMessage() + "); continuing with Storage upload");
        }
    }

    private void cleanupStaleTmpFiles(File root) {
        if (!root.isDirectory()) return;
        File[] segs = root.listFiles();
        if (segs == null) return;
        for (File seg : segs) {
            if (!seg.isDirectory()) continue;
            File[] files = seg.listFiles();
            if (files == null) continue;
            for (File f : files) {
                if (f.getName().endsWith(TMP_GZ_SUFFIX)) {
                    f.delete();
                }
            }
        }
    }

    /**
     * Exact equivalent of LegacyPilot's uploader.py get_directory_sort + listdir_by_creation:
     * sorts route--segment directories chronologically, skips *.lock segments, and returns
     * qlog before rlog for each segment.
     */
    private File findNextFileToUpload(File root) {
        if (!root.isDirectory()) return null;
        File[] segDirs = root.listFiles(File::isDirectory);
        if (segDirs == null || segDirs.length == 0) return null;

        Arrays.sort(segDirs, Comparator.comparing(FirebaseLogUploader::routeSortKey));

        // Priority 1: upload all qlogs first across segments (matching LegacyPilot immediate_priority)
        // Priority 2: upload full rlogs across segments
        final String[] priorities = {"qlog", "rlog"};
        for (String targetName : priorities) {
            for (File segDir : segDirs) {
                if (hasLockFile(segDir)) continue;
                File candidate = new File(segDir, targetName);
                if (!candidate.isFile()) continue;
                File marker = new File(segDir, targetName + UPLOADED_SUFFIX);
                if (marker.exists()) continue;
                return candidate;
            }
        }
        return null;
    }

    private static String routeSortKey(File dir) {
        String name = dir.getName();
        int idx = name.lastIndexOf("--");
        if (idx < 0) return name;
        String prefix = name.substring(0, idx);
        String segStr = name.substring(idx + 2);
        return prefix + "--" + String.format(Locale.US, "%10s", segStr).replace(' ', '0');
    }

    private static boolean hasLockFile(File segDir) {
        File[] files = segDir.listFiles();
        if (files == null) return false;
        for (File f : files) {
            if (f.getName().endsWith(".lock")) {
                return true;
            }
        }
        return false;
    }

    private boolean gzipFile(File src, File dst) throws IOException {
        byte[] buf = new byte[64 * 1024];
        try (BufferedInputStream in = new BufferedInputStream(new FileInputStream(src), 64 * 1024);
             GZIPOutputStream gz = new GZIPOutputStream(new BufferedOutputStream(new FileOutputStream(dst), 64 * 1024))) {
            int n;
            while ((n = in.read(buf)) > 0) {
                if (!running || isOnroad()) {
                    return false;
                }
                gz.write(buf, 0, n);
            }
            gz.finish();
            gz.flush();
        }
        return running && !isOnroad();
    }

    private boolean uploadSingleFile(File file) {
        File segDir = file.getParentFile();
        if (segDir == null || hasLockFile(segDir)) {
            return false;
        }
        File marker = new File(segDir, file.getName() + UPLOADED_SUFFIX);
        long origSize = file.length();
        if (origSize == 0) {
            markUploaded(marker);
            return true;
        }

        File tmpGz = new File(segDir, file.getName() + TMP_GZ_SUFFIX);
        try {
            long t0 = System.nanoTime();
            if (!gzipFile(file, tmpGz)) {
                tmpGz.delete();
                return false;
            }
            long gzSize = tmpGz.length();

            ensureAuthIfAvailable();

            String dongleId = readDongleId();
            String segName = segDir.getName();
            String remotePath = "routes/" + dongleId + "/" + segName + "/" + file.getName() + ".gz";

            StorageMetadata metadata = new StorageMetadata.Builder()
                    .setContentType("application/gzip")
                    .setCustomMetadata("dongleId", dongleId)
                    .setCustomMetadata("routeSegment", segName)
                    .setCustomMetadata("originalFile", file.getName())
                    .setCustomMetadata("originalBytes", Long.toString(origSize))
                    .setCustomMetadata("version", readParamFile("Version", "unknown"))
                    .setCustomMetadata("gitBranch", readParamFile("GitBranch", "unknown"))
                    .setCustomMetadata("gitCommit", readParamFile("GitCommit", "unknown"))
                    .setCustomMetadata("deviceModel", Build.MODEL)
                    .build();

            StorageReference ref = FirebaseStorage.getInstance().getReference().child(remotePath);
            UploadTask task = ref.putFile(Uri.fromFile(tmpGz), metadata);
            activeUploadTask = task;

            Tasks.await(task, 5, TimeUnit.MINUTES);
            activeUploadTask = null;

            double elapsedSec = Math.max(0.001, (System.nanoTime() - t0) / 1e9);
            double mbps = (gzSize / 1e6) / elapsedSec;
            markUploaded(marker);
            lastReportedError = null;

            Log.i(TAG, String.format(Locale.US,
                    "Uploaded %s (%.1f KB -> %.1f KB gz in %.1fs, %.2f MB/s)",
                    remotePath, origSize / 1024.0, gzSize / 1024.0, elapsedSec, mbps));
            return true;
        } catch (CancellationException | InterruptedException e) {
            Log.i(TAG, "Offroad upload paused/cancelled for " + file.getName());
            if (e instanceof InterruptedException) {
                Thread.currentThread().interrupt();
            }
            return false;
        } catch (Throwable t) {
            String errMsg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
            Log.w(TAG, "Failed uploading " + segDir.getName() + "/" + file.getName() + ": " + errMsg);
            if (!errMsg.equals(lastReportedError)) {
                lastReportedError = errMsg;
                try {
                    FirebaseCrashlytics.getInstance().recordException(
                            new RuntimeException("FirebaseLogUploader failed: " + errMsg, t));
                } catch (Throwable ignored) {
                }
            }
            return false;
        } finally {
            activeUploadTask = null;
            if (tmpGz.exists()) {
                tmpGz.delete();
            }
        }
    }

    private static void markUploaded(File marker) {
        try {
            if (!marker.exists()) {
                marker.createNewFile();
            }
        } catch (IOException e) {
            Log.w(TAG, "Could not create uploaded marker " + marker + ": " + e.getMessage());
        }
    }

    private void runLoop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
        File logRoot = LogcatBridge.getLogRootDir(ctx);
        cleanupStaleTmpFiles(logRoot);

        if (!firebaseReady) {
            Log.i(TAG, "Offroad uploader idle (add android/google-services.json to enable Firebase Storage uploads)");
            return;
        }

        Log.i(TAG, "Started offroad Firebase Storage uploader (Wi-Fi only, qlog + rlog)");
        long backoffMs = MIN_BACKOFF_MS;

        while (running) {
            try {
                if (isOnroad() || !isLoggingEnabled()) {
                    sleepInterruptibly(IDLE_SLEEP_MS);
                    continue;
                }

                if (!isUnmeteredWifiConnected()) {
                    sleepInterruptibly(IDLE_SLEEP_MS);
                    continue;
                }

                File next = findNextFileToUpload(logRoot);
                if (next == null) {
                    backoffMs = MIN_BACKOFF_MS;
                    sleepInterruptibly(IDLE_SLEEP_MS);
                    continue;
                }

                boolean ok = uploadSingleFile(next);
                if (ok) {
                    backoffMs = MIN_BACKOFF_MS;
                } else if (running && !isOnroad()) {
                    sleepInterruptibly(backoffMs);
                    backoffMs = Math.min(backoffMs * 2L, MAX_BACKOFF_MS);
                }
            } catch (InterruptedException e) {
                break;
            } catch (Throwable t) {
                Log.w(TAG, "Unexpected error in offroad uploader loop: " + t.getMessage());
                try {
                    sleepInterruptibly(backoffMs);
                } catch (InterruptedException ie) {
                    break;
                }
                backoffMs = Math.min(backoffMs * 2L, MAX_BACKOFF_MS);
            }
        }
        Log.i(TAG, "Stopped offroad Firebase Storage uploader");
    }

    private void sleepInterruptibly(long ms) throws InterruptedException {
        long remaining = ms;
        while (running && remaining > 0) {
            long step = Math.min(remaining, 500L);
            Thread.sleep(step);
            remaining -= step;
        }
    }
}
