package ai.flow.android.vision;

import java.nio.ByteBuffer;

/**
 * Feeds live Android Camera2 YUV frames directly into LegacyPilot's C++ Qt UI
 * VisionIPC ring buffer (cereal/visionipc/visionipc_android.cc inside libflowpilot_ui_arm64-v8a.so).
 */
public class NativeCameraBridge {
    private static volatile boolean uiLoaded = false;

    public static void markUiLoaded() {
        uiLoaded = true;
    }

    private static native void nativePushFrame(
            ByteBuffer yuvBuf,
            int width, int height,
            int yRowStride, int uvPixelStride,
            int uOffset, int vOffset,
            int frameId, long timestampEofNs);

    public static void pushFrame(
            ByteBuffer yuvBuf,
            int width, int height,
            int yRowStride, int uvPixelStride,
            int uOffset, int vOffset,
            int frameId, long timestampEofNs) {
        if (!uiLoaded || yuvBuf == null) {
            return;
        }
        try {
            nativePushFrame(
                    yuvBuf, width, height, yRowStride, uvPixelStride,
                    uOffset, vOffset, frameId, timestampEofNs);
        } catch (UnsatisfiedLinkError ignored) {
            // Qt UI native library not yet loaded by QtLoader
        }
    }
}
