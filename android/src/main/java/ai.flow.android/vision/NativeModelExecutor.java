package ai.flow.android.vision;

import android.app.Application;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * Thin Android bridge that extracts supercombo.dlc + OpenCL kernels and manages the
 * lifecycle of LegacyPilot's C++ hybrid_modeld (libhybrid_modeld.so).
 * Frame delivery runs directly in C++ from NDK Camera2 (libcamerad.so) to libhybrid_modeld.so.
 */
public class NativeModelExecutor {
    private static final String TAG = "NativeModelExecutor";
    private static final float DEFAULT_FOCAL_X = 930f;
    private static final float DEFAULT_FOCAL_Y = 930f;
    private static final float DEFAULT_CENTER_X = 640f;
    private static final float DEFAULT_CENTER_Y = 360f;

    private static final String[] MODEL_ASSETS = {
            "hybrid_modeld/models/supercombo.dlc",
            "hybrid_modeld/transforms/transform.cl",
            "hybrid_modeld/transforms/loadyuv.cl",
    };

    private final Application app;
    private volatile boolean stopped = true;
    private volatile boolean initialized = false;

    private static native boolean nativeInit(
            String modelDir, float focalX, float focalY, float cx, float cy);

    private static native void nativeDispose();

    public NativeModelExecutor(Application app) {
        this.app = app;
    }

    private void extractAssetIfNeeded(AssetManager assets, String assetPath, File dst) throws IOException {
        File parent = dst.getParentFile();
        if (parent != null && !parent.exists()) {
            parent.mkdirs();
        }

        long expectedSize = -1;
        try (AssetFileDescriptor afd = assets.openFd(assetPath)) {
            expectedSize = afd.getLength();
        } catch (IOException ignored) {
            // Asset may be compressed in APK; fall through to length check / copy
        }

        if (dst.exists() && expectedSize > 0 && dst.length() == expectedSize) {
            return;
        }
        if (dst.exists() && expectedSize < 0 && dst.length() > 0) {
            return;
        }

        Log.i(TAG, "Extracting " + assetPath + " -> " + dst.getAbsolutePath());
        File tmp = new File(dst.getAbsolutePath() + ".tmp");
        try (InputStream in = assets.open(assetPath);
             FileOutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[64 * 1024];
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
            throw new IOException("Failed to rename extracted asset " + tmp + " -> " + dst);
        }
    }

    public void init() {
        if (initialized) return;

        File modelRoot = new File(app.getFilesDir(), "hybrid_modeld");
        AssetManager assets = app.getAssets();
        try {
            for (String rel : MODEL_ASSETS) {
                String sub = rel.substring("hybrid_modeld/".length());
                extractAssetIfNeeded(assets, rel, new File(modelRoot, sub));
            }
        } catch (IOException e) {
            throw new RuntimeException("Failed to extract LegacyPilot hybrid_modeld assets", e);
        }

        System.loadLibrary("SNPE");
        System.loadLibrary("hybrid_modeld");

        boolean ok = nativeInit(
                modelRoot.getAbsolutePath(),
                DEFAULT_FOCAL_X,
                DEFAULT_FOCAL_Y,
                DEFAULT_CENTER_X,
                DEFAULT_CENTER_Y);
        if (!ok) {
            throw new RuntimeException("nativeInit failed for C++ hybrid_modeld");
        }
        initialized = true;
    }

    public boolean isRunning() {
        return !stopped;
    }

    public boolean isInitialized() {
        return initialized;
    }

    public void start() {
        stopped = false;
    }

    public void stop() {
        stopped = true;
    }

    public void dispose() {
        stopped = true;
        if (initialized) {
            nativeDispose();
            initialized = false;
        }
    }
}
