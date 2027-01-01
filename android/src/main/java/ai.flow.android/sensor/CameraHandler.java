package ai.flow.android.sensor;

import android.Manifest;
import android.content.Context;
import android.content.pm.PackageManager;
import android.util.Log;

import androidx.core.app.ActivityCompat;

import ai.flow.common.transformations.Camera;
import ai.flow.sensor.SensorInterface;

/**
 * Thin JNI lifecycle wrapper around C++ Android NDK Camera2 (system/camerad/cameras/camera_ndk.cc).
 * All frame capture, YUV plane handling, VisionIPC delivery to Qt UI, SNPE hybrid_modeld
 * dispatch, and cereal wideRoadCameraState publishing run natively in C++ with zero Java copies.
 */
public class CameraHandler implements SensorInterface {
    private static final String TAG = "CameraHandler";
    private static final String DEFAULT_CAMERA_ID = "0";
    private static final int TARGET_FPS = 20;

    static {
        System.loadLibrary("camerad");
    }

    private final Context context;
    public final int W = Camera.frameSize[0];
    public final int H = Camera.frameSize[1];

    private static native boolean nativeStart(String cameraId, int width, int height, int targetFps);
    private static native boolean nativeIsRunning();
    private static native void nativeStop();
    private static native void nativeSetModelEnabled(boolean enabled);
    private static native void nativeSetDisplayRotation(int rotation);
    private static native void nativeDispose();

    public CameraHandler(Context context) {
        this.context = context;
    }

    public boolean startCamera() {
        if (ActivityCompat.checkSelfPermission(context, Manifest.permission.CAMERA)
                != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "CAMERA permission not granted; skipping NDK camera start");
            return false;
        }
        boolean ok = nativeStart(DEFAULT_CAMERA_ID, W, H, TARGET_FPS);
        if (!ok) {
            Log.e(TAG, "Failed to start NDK Camera2 (" + W + "x" + H + " @ " + TARGET_FPS + "fps)");
        }
        return ok;
    }

    @Override
    public void start() {
        startCamera();
    }

    public boolean isRunning() {
        return nativeIsRunning();
    }

    public void setModelEnabled(boolean enabled) {
        nativeSetModelEnabled(enabled);
    }

    public void setDisplayRotation(int rotation) {
        nativeSetDisplayRotation(rotation);
    }

    @Override
    public void stop() {
        nativeStop();
    }

    @Override
    public void dispose() {
        nativeDispose();
    }
}
