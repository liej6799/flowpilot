package ai.flow.android;

import ai.flow.android.sensor.CameraHandler;
import ai.flow.android.vision.NativeModelExecutor;
import ai.flow.flowy.ServicePandad;
import android.Manifest;
import android.annotation.SuppressLint;
import android.content.pm.PackageManager;
import android.location.Location;
import android.location.LocationListener;
import android.content.Context;
import android.content.Intent;
import android.content.res.AssetManager;
import android.hardware.usb.UsbManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Process;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.telephony.TelephonyManager;
import android.util.Log;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;

import org.qtproject.qt5.android.bindings.QtActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * Minimal Android Activity bridge that boots LegacyPilot's Qt C++ UI (selfdrive/ui/ui.cc),
 * C++ NDK Camera2 (libcamerad.so), C++ SNPE hybrid_modeld (libhybrid_modeld.so),
 * and C++ boardd/pandaflash (ServicePandad).
 */
public class AndroidLauncher extends QtActivity implements LocationListener {
    private static final String TAG = "AndroidLauncher";

    public static Context appContext;

    private CameraHandler cameraHandler;
    private NativeModelExecutor modelExecutor;
    private volatile boolean running = true;
    private Thread servicesThread;

    private static native void setSensordRunning(boolean onroad);
    private static native void setLocationdRunning(boolean onroad);
    private static volatile AndroidLauncher sensorOwner;
    private static final int LOCATION_PERMISSION = 730;
    private boolean visible, locationRequested, locationReady;

    // Android delivers LocationListener callbacks on the main thread.
    @Override public native void onLocationChanged(Location location);
    private native void setGpsEnabled(boolean enabled);

    private void refreshLocationPermission() {
        boolean granted = checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
                == PackageManager.PERMISSION_GRANTED;
        if (locationReady) setGpsEnabled(visible && granted && sensorOwner == this);
        if (visible && !granted && !locationRequested) {
            locationRequested = true;
            requestPermissions(new String[]{Manifest.permission.ACCESS_COARSE_LOCATION,
                    Manifest.permission.ACCESS_FINE_LOCATION}, LOCATION_PERMISSION);
        }
    }

    @Override protected void onStart() {
        super.onStart();
        visible = true;
        refreshLocationPermission();
    }

    @Override protected void onStop() {
        visible = false;
        refreshLocationPermission();
        super.onStop();
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        super.onRequestPermissionsResult(code, names, results);
        if (code == LOCATION_PERMISSION) refreshLocationPermission();
    }

    // An old activity may finish shutting down after its replacement starts.
    private void updateMotionServices(boolean onroad) {
        synchronized (AndroidLauncher.class) {
            if (onroad && running) {
                setSensordRunning(true);
                if (sensorOwner != this) {
                    setLocationdRunning(true);
                    sensorOwner = this;
                    runOnUiThread(() -> {
                        locationReady = true;
                        refreshLocationPermission();
                    });
                }
            } else if (sensorOwner == this) {
                runOnUiThread(() -> setGpsEnabled(false));
                setLocationdRunning(false);
                setSensordRunning(false);
                sensorOwner = null;
            }
        }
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
        File stamp = new File(selfdriveDir, ".qt_assets_v3");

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

        final AndroidParams params = new AndroidParams(appContext);

        TelephonyManager telephonyManager = (TelephonyManager) getSystemService(Context.TELEPHONY_SERVICE);
        String dongleID = "";
        if (telephonyManager != null) {
            dongleID = Settings.Secure.getString(appContext.getContentResolver(), Settings.Secure.ANDROID_ID);
        }

        params.put("DongleId", dongleID);
        params.put("DeviceManufacturer", Build.MANUFACTURER);
        params.put("DeviceModel", Build.MODEL);
        params.putInt("FlowpilotPID", Process.myPid());

        // Manage C++ NDK camera, C++ SNPE hybrid_modeld, and Panda USB service off the UI thread.
        servicesThread = new Thread(() -> {
            try {
                cameraHandler = new CameraHandler(appContext);
                modelExecutor = new NativeModelExecutor(getApplication());

                ServicePandad.start(appContext);

                System.loadLibrary("sensord");
                System.loadLibrary("locationd");
                boolean cameraRunning = false;
                boolean modelRunning = false;
                while (running) {
                    boolean isOnroad = params.existsAndCompare("IsOnroad", true);
                    updateMotionServices(isOnroad);
                    boolean isDriverView = params.existsAndCompare("IsDriverViewEnabled", true);
                    boolean needCamera = isOnroad || isDriverView;

                    if (needCamera && !cameraRunning) {
                        cameraHandler.start();
                        cameraRunning = true;
                    } else if (!needCamera && cameraRunning) {
                        cameraHandler.stop();
                        cameraRunning = false;
                    }

                    if (isOnroad && !modelRunning) {
                        if (!modelExecutor.isInitialized()) {
                            modelExecutor.init();
                        }
                        modelExecutor.start();
                        cameraHandler.setModelEnabled(true);
                        modelRunning = true;
                    } else if (!isOnroad && modelRunning) {
                        cameraHandler.setModelEnabled(false);
                        modelExecutor.stop();
                        modelRunning = false;
                    }

                    Thread.sleep(200);
                }
            } catch (InterruptedException ignored) {
            } catch (Throwable t) {
                Log.e(TAG, "Error in Flowpilot native services loop", t);
            } finally {
                updateMotionServices(false);
            }
        }, "FlowpilotServices");
        servicesThread.start();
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
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (intent != null && UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(intent.getAction())) {
            ai.flow.flowy.ServicePandad.start(appContext != null ? appContext : getApplicationContext());
        }
    }

    @Override
    protected void onDestroy() {
        running = false;
        updateMotionServices(false);
        if (cameraHandler != null) {
            try {
                cameraHandler.dispose();
            } catch (Throwable ignored) {
            }
        }
        if (modelExecutor != null) {
            try {
                modelExecutor.dispose();
            } catch (Throwable ignored) {
            }
        }
        super.onDestroy();
    }
}
