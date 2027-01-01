package ai.flow.android;

import ai.flow.android.sensor.CameraHandler;
import ai.flow.android.sensor.FirebaseLogUploader;
import ai.flow.android.sensor.LogcatBridge;
import ai.flow.android.sensor.OnroadManager;
import ai.flow.android.sensor.PandaManager;
import ai.flow.android.vision.NativeModelExecutor;
import ai.flow.common.ParamsInterface;
import ai.flow.hardware.HardwareManager;
import ai.flow.launcher.Launcher;
import ai.flow.modeld.ModelExecutor;
import ai.flow.sensor.SensorInterface;
import android.Manifest;
import android.annotation.SuppressLint;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.hardware.usb.UsbManager;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Looper;
import android.os.Process;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.telephony.TelephonyManager;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.Toast;

import androidx.core.content.ContextCompat;
import androidx.core.content.FileProvider;

import org.acra.ACRA;
import org.acra.ErrorReporter;
import org.qtproject.qt5.android.bindings.QtActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;

/**
 * Launches LegacyPilot's real Qt C++ UI (selfdrive/ui/ui.cc + MainWindow) via QtActivity,
 * alongside Android Camera2, SNPE 2.32 C++ hybrid_modeld, PandaManager, and OnroadManager.
 */
public class AndroidLauncher extends QtActivity {
    private static final String TAG = "AndroidLauncher";

    public static Map<String, SensorInterface> sensors;
    public static Map<String, SensorInterface> managers;
    public static Context appContext;
    public static ParamsInterface params;

    private Launcher launcher;
    private ModelExecutor modelExecutor;
    private volatile boolean running = true;
    private volatile boolean activityVisible = false;
    private Thread servicesThread;
    private LocationManager locationManager;
    private LocationListener gpsListener;
    private LocationListener fallbackLocationListener;
    private volatile long lastRealGpsMonoMs = 0L;
    private static volatile boolean nativeEstimatorsLoaded = false;
    private static volatile boolean nativeLoggerLoaded = false;
    private LogcatBridge logcatBridge;
    private FirebaseLogUploader firebaseUploader;

    private static native void nativeStartSensord(int rotation);
    private static native void nativeSetDisplayRotation(int rotation);
    private static native void nativeStopSensord();
    private static native void nativeStartLocationd();
    private static native void nativeStopLocationd();
    private static native void nativePublishGps(
            double lat, double lon, double alt,
            float speed, float bearingDeg,
            float accuracy, float verticalAccuracy,
            float speedAccuracy, float bearingAccuracyDeg,
            long unixTimestampMillis);
    private static native void nativeStartLoggerd();
    private static native void nativeStopLoggerd();
    private static native void nativeStartProclogd();
    private static native void nativeStopProclogd();
    private static native void nativePublishAndroidLog(
            int id, long tsNs, int priority, int pid, int tid,
            String tag, String message);
    private static native void nativeResetLogcatPublisher();
    private static native void nativeStartErrorLogWatcher();
    private static native void nativeStopErrorLogWatcher();

    private static void ensureNativeEstimatorsLoaded() {
        if (nativeEstimatorsLoaded) return;
        try {
            System.loadLibrary("messaging");
            System.loadLibrary("sensord");
            System.loadLibrary("locationd");
            nativeEstimatorsLoaded = true;
            Log.i(TAG, "Loaded native libsensord.so and liblocationd.so");
        } catch (Throwable t) {
            Log.e(TAG, "Failed to load native sensord/locationd libraries", t);
        }
    }

    private static void ensureNativeLoggerLoaded() {
        if (nativeLoggerLoaded) return;
        try {
            System.loadLibrary("messaging");
            System.loadLibrary("loggerd");
            nativeLoggerLoaded = true;
            Log.i(TAG, "Loaded native libloggerd.so (loggerd + proclogd + logcatd)");
        } catch (Throwable t) {
            Log.e(TAG, "Failed to load native libloggerd.so", t);
        }
    }

    private int getCurrentDisplayRotation() {
        try {
            WindowManager wm = (WindowManager) getSystemService(Context.WINDOW_SERVICE);
            Display d = wm != null ? wm.getDefaultDisplay() : null;
            if (d != null) return d.getRotation();
        } catch (Throwable ignored) {
        }
        return Surface.ROTATION_90;
    }

    private void publishAndroidLocation(Location loc) {
        if (loc == null || !nativeEstimatorsLoaded) return;
        float vAcc = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && loc.hasVerticalAccuracy()
                ? loc.getVerticalAccuracyMeters() : 10.0f;
        float sAcc = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && loc.hasSpeedAccuracy()
                ? loc.getSpeedAccuracyMetersPerSecond() : 1.0f;
        float bAcc = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && loc.hasBearingAccuracy()
                ? loc.getBearingAccuracyDegrees() : 10.0f;
        nativePublishGps(
                loc.getLatitude(), loc.getLongitude(), loc.getAltitude(),
                loc.getSpeed(), loc.getBearing(),
                loc.getAccuracy(), vAcc, sAcc, bAcc, loc.getTime());
    }

    @SuppressLint("MissingPermission")
    private void startPhoneGps() {
        if (!nativeEstimatorsLoaded) return;
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION)
                != PackageManager.PERMISSION_GRANTED) {
            return;
        }
        runOnUiThread(() -> {
            try {
                if (locationManager == null) {
                    locationManager = (LocationManager) getSystemService(Context.LOCATION_SERVICE);
                }
                if (locationManager == null || gpsListener != null) return;
                gpsListener = new LocationListener() {
                    @Override
                    public void onLocationChanged(Location loc) {
                        if (loc == null) return;
                        lastRealGpsMonoMs = android.os.SystemClock.elapsedRealtime();
                        publishAndroidLocation(loc);
                    }
                    @Override public void onStatusChanged(String provider, int status, Bundle extras) {}
                    @Override public void onProviderEnabled(String provider) {}
                    @Override public void onProviderDisabled(String provider) {}
                };
                if (locationManager.isProviderEnabled(LocationManager.GPS_PROVIDER)) {
                    locationManager.requestLocationUpdates(
                            LocationManager.GPS_PROVIDER, 1000L, 0.0f, gpsListener, Looper.getMainLooper());
                    Log.i(TAG, "Subscribed to Android GPS_PROVIDER for locationd");
                }

                // Fallback to FUSED_PROVIDER (Android 12+) / NETWORK_PROVIDER when indoors without satellite lock
                fallbackLocationListener = new LocationListener() {
                    @Override
                    public void onLocationChanged(Location loc) {
                        if (loc == null) return;
                        long nowMs = android.os.SystemClock.elapsedRealtime();
                        if (nowMs - lastRealGpsMonoMs > 5000L) {
                            publishAndroidLocation(loc);
                        }
                    }
                    @Override public void onStatusChanged(String provider, int status, Bundle extras) {}
                    @Override public void onProviderEnabled(String provider) {}
                    @Override public void onProviderDisabled(String provider) {}
                };
                String fallbackProvider = null;
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                        && locationManager.isProviderEnabled(LocationManager.FUSED_PROVIDER)) {
                    fallbackProvider = LocationManager.FUSED_PROVIDER;
                } else if (locationManager.isProviderEnabled(LocationManager.NETWORK_PROVIDER)) {
                    fallbackProvider = LocationManager.NETWORK_PROVIDER;
                }
                if (fallbackProvider != null) {
                    locationManager.requestLocationUpdates(
                            fallbackProvider, 2000L, 0.0f, fallbackLocationListener, Looper.getMainLooper());
                    Log.i(TAG, "Subscribed to fallback " + fallbackProvider + " provider (used when GPS has no lock)");
                }

                // Publish recent last known location once immediately so maps lock right away
                Location lastLoc = locationManager.getLastKnownLocation(LocationManager.GPS_PROVIDER);
                if (lastLoc == null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                    lastLoc = locationManager.getLastKnownLocation(LocationManager.FUSED_PROVIDER);
                }
                if (lastLoc == null) {
                    lastLoc = locationManager.getLastKnownLocation(LocationManager.NETWORK_PROVIDER);
                }
                if (lastLoc != null) {
                    publishAndroidLocation(lastLoc);
                    if (params != null && !params.exists("LastGPSPosition")) {
                        String posJson = String.format(java.util.Locale.US,
                                "{\"latitude\":%.7f,\"longitude\":%.7f}",
                                lastLoc.getLatitude(), lastLoc.getLongitude());
                        params.put("LastGPSPosition", posJson);
                        Log.i(TAG, "Seeded LastGPSPosition from Android last known location: " + posJson);
                    }
                }
            } catch (Throwable t) {
                Log.w(TAG, "Unable to subscribe to Android GPS", t);
            }
        });
    }

    private void stopPhoneGps() {
        runOnUiThread(() -> {
            try {
                if (locationManager != null) {
                    if (gpsListener != null) {
                        locationManager.removeUpdates(gpsListener);
                        gpsListener = null;
                    }
                    if (fallbackLocationListener != null) {
                        locationManager.removeUpdates(fallbackLocationListener);
                        fallbackLocationListener = null;
                    }
                }
            } catch (Throwable ignored) {
            }
        });
    }

    private static void extractAssetTree(AssetManager assets, String assetPath, File dst) throws IOException {
        String[] children = assets.list(assetPath);
        if (children != null && children.length > 0) {
            if (!dst.exists() && !dst.mkdirs()) {
                throw new IOException("Failed to create dir " + dst);
            }
            for (String child : children) {
                extractAssetTree(assets, assetPath + "/" + child, new File(dst, child));
            }
        } else {
            File parent = dst.getParentFile();
            if (parent != null && !parent.exists()) {
                parent.mkdirs();
            }
            if (dst.exists() && dst.length() > 0) {
                return;
            }
            File tmp = new File(dst.getAbsolutePath() + ".tmp");
            try (InputStream in = assets.open(assetPath);
                 FileOutputStream out = new FileOutputStream(tmp)) {
                byte[] buf = new byte[32 * 1024];
                int n;
                while ((n = in.read(buf)) > 0) {
                    out.write(buf, 0, n);
                }
                out.flush();
            }
            if (dst.exists()) {
                dst.delete();
            }
            if (!tmp.renameTo(dst)) {
                throw new IOException("Failed to rename " + tmp + " -> " + dst);
            }
        }
    }

    private void prepareQtAssets() {
        File filesDir = getFilesDir();
        File selfdriveDir = new File(filesDir, "selfdrive");
        File uiDir = new File(selfdriveDir, "ui");
        File assetsDir = new File(selfdriveDir, "assets");
        File controlsDir = new File(selfdriveDir, "controls");
        File stamp = new File(selfdriveDir, ".qt_assets_v4");

        if (!stamp.exists()) {
            AssetManager am = getAssets();
            try {
                extractAssetTree(am, "qt_ui/assets", assetsDir);
                extractAssetTree(am, "qt_ui/ui", uiDir);
                extractAssetTree(am, "qt_ui/controls", controlsDir);
                stamp.createNewFile();
            } catch (IOException e) {
                Log.e(TAG, "Failed to extract Qt UI assets", e);
            }
        }

        try {
            Os.setenv("FLOWPILOT_UI_DIR", uiDir.getAbsolutePath(), true);
        } catch (ErrnoException e) {
            Log.e(TAG, "Failed to set Qt env vars", e);
        }
    }

    @SuppressLint("HardwareIds")
    @Override
    public void onCreate(Bundle savedInstanceState) {
        // If Android launched AndroidLauncher directly (e.g. via USB_DEVICE_ATTACHED
        // before the app was opened, or after process death), route through LoadingActivity
        // first so Python assets and ServiceManager (manager/thermald/controlsd) are started.
        if (!LoadingActivity.bootCompleted) {
            super.onCreate(savedInstanceState);
            Intent bootIntent = new Intent(getApplicationContext(), LoadingActivity.class);
            if (getIntent() != null && getIntent().getExtras() != null) {
                bootIntent.putExtras(getIntent().getExtras());
            }
            bootIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP);
            startActivity(bootIntent);
            finish();
            return;
        }

        appContext = getApplicationContext();

        // Set environment variables from intent extras
        Bundle bundle = getIntent() != null ? getIntent().getExtras() : null;
        if (bundle != null) {
            for (String key : bundle.keySet()) {
                if (bundle.get(key) == null) continue;
                try {
                    Os.setenv(key, String.valueOf(bundle.get(key)), true);
                } catch (Exception ignored) {
                }
            }
        }

        try {
            Os.setenv("USE_GPU", "1", true);
        } catch (ErrnoException e) {
            throw new RuntimeException(e);
        }

        // Extract LegacyPilot assets/translations/QML BEFORE QtActivity spawns Qt main()
        prepareQtAssets();

        // Boot QtActivity (loads Qt5 libraries + libflowpilot_ui_arm64-v8a.so and starts LegacyPilot main())
        super.onCreate(savedInstanceState);

        Window activity = getWindow();
        HardwareManager androidHardwareManager = new AndroidHardwareManager(activity);
        androidHardwareManager.enableScreenWakeLock(true);
        // Do NOT enable setSustainedPerformanceMode(true): on Snapdragon 7s Gen 2 / HyperOS
        // it hard-caps BIG Cortex-A78 cores at 1.34 GHz (56% of 2.40 GHz) even when cool.
        activity.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = activity.getAttributes();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        }
        // Cap 120 Hz panels to 60 Hz to cut display + GPU heat while keeping 20 Hz camera/UI smooth.
        lp.preferredRefreshRate = 60.0f;
        activity.setAttributes(lp);
        applyFullscreenFlags();

        params = ParamsInterface.getInstance();

        TelephonyManager telephonyManager = (TelephonyManager) getSystemService(Context.TELEPHONY_SERVICE);
        String dongleID = "";
        if (telephonyManager != null) {
            dongleID = Settings.Secure.getString(appContext.getContentResolver(), Settings.Secure.ANDROID_ID);
        }

        params.put("DongleId", dongleID);
        params.put("DeviceManufacturer", Build.MANUFACTURER);
        params.put("DeviceModel", Build.MODEL);
        params.putInt("FlowpilotPID", Process.myPid());

        ErrorReporter acra = ACRA.getErrorReporter();
        acra.putCustomData("DongleId", dongleID);
        acra.putCustomData("FlowpilotVersion", params.getString("Version"));
        acra.putCustomData("GitCommit", params.getString("GitCommit"));
        acra.putCustomData("GitBranch", params.getString("GitBranch"));
        acra.putCustomData("GitRemote", params.getString("GitRemote"));

        // Manage camera, panda, and SNPE GPU hybrid_modeld off the UI thread.
        // Only run camera + SNPE GPU inference when onroad or in driver view (like LegacyPilot),
        // keeping the CPU/GPU completely free for smooth offroad Qt UI performance.
        servicesThread = new Thread(() -> {
            try {
                CameraHandler cameraManager = new CameraHandler(appContext);
                PandaManager pandaManager = new PandaManager(appContext);
                OnroadManager onroadManager = new OnroadManager(appContext);

                managers = new HashMap<String, SensorInterface>() {{
                    put("panda", pandaManager);
                    put("onroad", onroadManager);
                }};
                sensors = new HashMap<String, SensorInterface>() {{
                    put("roadCamera", cameraManager);
                }};

                modelExecutor = new NativeModelExecutor(getApplication());
                launcher = new Launcher(sensors, modelExecutor, managers);

                // Start PandaManager (lightweight USB monitor)
                pandaManager.start();

                // Initialize Firebase Crashlytics + offroad Storage uploader (safe no-op without google-services.json)
                firebaseUploader = new FirebaseLogUploader(appContext, params);
                if (firebaseUploader.isFirebaseReady()) {
                    ensureNativeLoggerLoaded();
                    if (nativeLoggerLoaded) {
                        nativeStartErrorLogWatcher();
                    }
                }

                boolean cameraRunning = false;
                boolean modelRunning = false;
                boolean estimatorsRunning = false;
                boolean loggingRunning = false;
                boolean uploaderRunning = false;
                long lastCameraRetryMs = 0L;
                int lastDisplayRotation = -1;
                while (running) {
                    int displayRot = getCurrentDisplayRotation();
                    if (displayRot != lastDisplayRotation) {
                        lastDisplayRotation = displayRot;
                        cameraManager.setDisplayRotation(displayRot);
                        if (nativeEstimatorsLoaded) {
                            nativeSetDisplayRotation(displayRot);
                        }
                    }

                    boolean isOnroad = params.existsAndCompare("IsOnroad", true);
                    boolean isDriverView = params.existsAndCompare("IsDriverViewEnabled", true);
                    // Only hold Android Camera2 while the activity is in the foreground; releasing
                    // cleanly on background lets the user use other apps/Camera without conflicts,
                    // and checking cameraManager.isRunning() automatically recovers from eviction.
                    boolean needCamera = activityVisible && (isOnroad || isDriverView);

                    if (cameraRunning && !cameraManager.isRunning()) {
                        Log.w(TAG, "Camera stopped/evicted unexpectedly; tearing down for clean recovery");
                        cameraManager.setModelEnabled(false);
                        cameraManager.stop();
                        cameraRunning = false;
                        lastCameraRetryMs = 0L;
                    }

                    if (needCamera && !cameraRunning) {
                        long nowMs = android.os.SystemClock.elapsedRealtime();
                        if (nowMs - lastCameraRetryMs >= 800L) {
                            lastCameraRetryMs = nowMs;
                            cameraManager.setDisplayRotation(displayRot);
                            cameraRunning = cameraManager.startCamera();
                            if (cameraRunning && modelRunning) {
                                cameraManager.setModelEnabled(true);
                            }
                        }
                    } else if (!needCamera && cameraRunning) {
                        cameraManager.setModelEnabled(false);
                        cameraManager.stop();
                        cameraRunning = false;
                        lastCameraRetryMs = 0L;
                    }

                    if (isOnroad && !estimatorsRunning) {
                        ensureNativeEstimatorsLoaded();
                        if (nativeEstimatorsLoaded) {
                            nativeStartSensord(displayRot);
                            nativeStartLocationd();
                            startPhoneGps();
                            estimatorsRunning = true;
                        }
                    } else if (!isOnroad && estimatorsRunning) {
                        stopPhoneGps();
                        if (nativeEstimatorsLoaded) {
                            nativeStopLocationd();
                            nativeStopSensord();
                        }
                        estimatorsRunning = false;
                    }

                    boolean dpLogging = !params.exists("dp_logging") || params.existsAndCompare("dp_logging", true);
                    boolean disableLogging = params.existsAndCompare("DisableLogging", true);
                    boolean needLogging = isOnroad && dpLogging && !disableLogging;

                    if (needLogging && !loggingRunning) {
                        ensureNativeLoggerLoaded();
                        if (nativeLoggerLoaded) {
                            nativeStartLoggerd();
                            nativeStartProclogd();
                            if (logcatBridge == null) {
                                logcatBridge = new LogcatBridge(AndroidLauncher::nativePublishAndroidLog);
                            }
                            logcatBridge.start();
                            loggingRunning = true;
                        }
                    } else if (!needLogging && loggingRunning) {
                        if (logcatBridge != null) {
                            logcatBridge.stop();
                        }
                        if (nativeLoggerLoaded) {
                            nativeStopProclogd();
                            nativeResetLogcatPublisher();
                            nativeStopLoggerd();
                        }
                        loggingRunning = false;
                    }

                    // Run Firebase Storage uploader strictly offroad (like LegacyPilot's only_offroad uploader)
                    if (!isOnroad && !uploaderRunning) {
                        firebaseUploader.start();
                        uploaderRunning = true;
                    } else if (isOnroad && uploaderRunning) {
                        firebaseUploader.stop();
                        uploaderRunning = false;
                    }

                    if (isOnroad && !modelRunning) {
                        if (!modelExecutor.isInitialized()) {
                            modelExecutor.init();
                        }
                        onroadManager.start();
                        modelExecutor.start();
                        if (cameraRunning) {
                            cameraManager.setModelEnabled(true);
                        }
                        modelRunning = true;
                    } else if (!isOnroad && modelRunning) {
                        cameraManager.setModelEnabled(false);
                        modelExecutor.stop();
                        onroadManager.stop();
                        modelRunning = false;
                    }

                    if (params.existsAndCompare("UpdaterInstallRequested", true)) {
                        params.putBool("UpdaterInstallRequested", false);
                        String apkPath = params.getString("UpdaterApkPath");
                        if (apkPath == null || apkPath.isEmpty()) {
                            apkPath = new File(getFilesDir(), "updates/flowpilot-update.apk").getAbsolutePath();
                        }
                        final String targetApkPath = apkPath;
                        Log.i(TAG, "UpdaterInstallRequested received, launching installer for " + targetApkPath);
                        runOnUiThread(() -> installUpdateApk(targetApkPath));
                    }

                    Thread.sleep(200);
                }
            } catch (InterruptedException ignored) {
            } catch (Throwable t) {
                Log.e(TAG, "Error in Flowpilot native services loop", t);
            }
        }, "FlowpilotServices");
        servicesThread.start();
    }

    private void installUpdateApk(String apkPath) {
        try {
            File apkFile = new File(apkPath);
            if (!apkFile.exists() || apkFile.length() == 0) {
                Toast.makeText(this, "Update APK not found", Toast.LENGTH_LONG).show();
                return;
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && !getPackageManager().canRequestPackageInstalls()) {
                Toast.makeText(this, "Allow Flowpilot to install unknown apps, then tap INSTALL again", Toast.LENGTH_LONG).show();
                Intent permIntent = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        Uri.parse("package:" + getPackageName()));
                permIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                startActivity(permIntent);
                return;
            }
            Uri apkUri = FileProvider.getUriForFile(this, getPackageName() + ".fileprovider", apkFile);
            Intent installIntent = new Intent(Intent.ACTION_VIEW);
            installIntent.setDataAndType(apkUri, "application/vnd.android.package-archive");
            installIntent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(installIntent);
        } catch (Throwable t) {
            Log.e(TAG, "Failed to launch APK installer for " + apkPath, t);
            Toast.makeText(this, "Failed to start update installer: " + t.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private void applyFullscreenFlags() {
        Window activity = getWindow();
        if (activity == null) return;
        activity.getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyFullscreenFlags();
        }
    }

    @Override
    protected void onStart() {
        super.onStart();
        activityVisible = true;
    }

    @Override
    protected void onResume() {
        super.onResume();
        activityVisible = true;
        applyFullscreenFlags();
        // Ensure ServicePandad is alive and scans for any connected Panda when returning
        // from background/normal phone usage (Android 12+ may stop idle background services).
        Context ctx = appContext != null ? appContext : getApplicationContext();
        if (ctx != null) {
            ai.flow.flowy.ServicePandad.start(ctx);
        }
    }

    @Override
    protected void onStop() {
        activityVisible = false;
        super.onStop();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (intent != null && UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(intent.getAction())) {
            android.hardware.usb.UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
            Context ctx = appContext != null ? appContext : getApplicationContext();
            if (ctx != null) {
                ai.flow.flowy.ServicePandad.start(ctx, device);
            }
        }
    }

    @Override
    protected void onDestroy() {
        activityVisible = false;
        running = false;
        if (servicesThread != null) {
            servicesThread.interrupt();
            try {
                servicesThread.join(1500);
            } catch (InterruptedException ignored) {
            }
            servicesThread = null;
        }
        stopPhoneGps();
        if (firebaseUploader != null) {
            try {
                firebaseUploader.stop();
            } catch (Throwable ignored) {
            }
        }
        if (logcatBridge != null) {
            try {
                logcatBridge.stop();
            } catch (Throwable ignored) {
            }
        }
        if (nativeLoggerLoaded) {
            try {
                nativeStopErrorLogWatcher();
                nativeStopProclogd();
                nativeResetLogcatPublisher();
                nativeStopLoggerd();
            } catch (Throwable ignored) {
            }
        }
        if (nativeEstimatorsLoaded) {
            try {
                nativeStopLocationd();
                nativeStopSensord();
            } catch (Throwable ignored) {
            }
        }
        if (launcher != null) {
            try {
                launcher.dispose();
            } catch (Throwable ignored) {
            }
        }
        if (params != null) {
            try {
                params.dispose();
            } catch (Throwable ignored) {
            }
        }
        super.onDestroy();
    }
}
