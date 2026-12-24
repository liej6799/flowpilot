package ai.flow.android.sensor;

import android.Manifest;
import android.content.Context;
import android.content.pm.PackageManager;
import android.util.Log;

import androidx.core.app.ActivityCompat;

/**
 * Thin JNI lifecycle wrapper around C++ Android NDK Camera2 (system/camerad/cameras/camera_ndk.cc).
 * All frame capture, YUV plane handling, VisionIPC delivery to Qt UI, SNPE hybrid_modeld
 * dispatch, and cereal wideRoadCameraState publishing run natively in C++ with zero Java copies.
 */
public class CameraHandler {
    private static final String TAG = "CameraHandler";
    private static final String DEFAULT_CAMERA_ID = "0";
    private static final int TARGET_FPS = 20;

    static {
        System.loadLibrary("camerad");
    }

    private final Context context;
    public final int W = 1280;
    public final int H = 720;

    private static native boolean nativeStart(String cameraId, int width, int height, int targetFps);
    private static native void nativeStop();
    private static native void nativeSetModelEnabled(boolean enabled);
    private static native void nativeDispose();

    public CameraHandler(Context context) {
        this.context = context;
    }

    public void start() {
        if (ActivityCompat.checkSelfPermission(context, Manifest.permission.CAMERA)
                != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "CAMERA permission not granted; skipping NDK camera start");
            return;
        }
        if (!nativeStart(DEFAULT_CAMERA_ID, W, H, TARGET_FPS)) {
            Log.e(TAG, "Failed to start NDK Camera2 (" + W + "x" + H + " @ " + TARGET_FPS + "fps)");
        }
    }

    public void setModelEnabled(boolean enabled) {
        nativeSetModelEnabled(enabled);
    }

    public void stop() {
        nativeStop();
    }

    public void dispose() {
        nativeDispose();
    }
}
