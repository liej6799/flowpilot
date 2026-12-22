package ai.flow.android.sensor;

import android.media.Image;

import androidx.camera.core.ImageProxy;

import java.nio.ByteBuffer;

public class Utils {
    public static void fillYUVBuffer(ImageProxy image, ByteBuffer yuvBuffer){
        yuvBuffer.rewind();
        ImageProxy.PlaneProxy yPlane = image.getPlanes()[0];
        yuvBuffer.put(yPlane.getBuffer());

        // interleaved uv pixels, nv12 or nv21
        if (image.getPlanes()[1].getPixelStride() == 2) {
            ImageProxy.PlaneProxy uvPlane = image.getPlanes()[2];
            yuvBuffer.put(uvPlane.getBuffer());
        }
        else{
            ImageProxy.PlaneProxy uPlane = image.getPlanes()[1];
            ImageProxy.PlaneProxy vPlane = image.getPlanes()[2];
            yuvBuffer.put(uPlane.getBuffer());
            yuvBuffer.put(vPlane.getBuffer());
        }
    }

    public static void fillYUVBuffer(Image image, ByteBuffer yuvBuffer){
        yuvBuffer.rewind();
        final int width = image.getWidth();
        final int height = image.getHeight();
        Image.Plane yPlane = image.getPlanes()[0];
        ByteBuffer yBuf = yPlane.getBuffer();
        int yRowStride = yPlane.getRowStride();

        if (yRowStride == width && yBuf.remaining() >= width * height) {
            ByteBuffer dup = yBuf.duplicate();
            dup.limit(dup.position() + width * height);
            yuvBuffer.put(dup);
        } else {
            byte[] row = new byte[width];
            ByteBuffer dup = yBuf.duplicate();
            for (int r = 0; r < height; r++) {
                dup.position(r * yRowStride);
                dup.get(row, 0, width);
                yuvBuffer.put(row);
            }
        }

        // interleaved uv pixels, nv12 or nv21
        Image.Plane uPlane = image.getPlanes()[1];
        Image.Plane vPlane = image.getPlanes()[2];
        int uvHeight = height / 2;
        if (uPlane.getPixelStride() == 2) {
            ByteBuffer uvBuf = vPlane.getBuffer();
            int uvRowStride = vPlane.getRowStride();
            int uvBytesNeeded = width * uvHeight;
            if (uvRowStride == width && uvBuf.remaining() <= uvBytesNeeded) {
                yuvBuffer.put(uvBuf);
            } else {
                byte[] row = new byte[width];
                ByteBuffer dup = uvBuf.duplicate();
                for (int r = 0; r < uvHeight; r++) {
                    int pos = r * uvRowStride;
                    int len = Math.min(width, dup.capacity() - pos);
                    if (len > 0) {
                        dup.position(pos);
                        dup.get(row, 0, len);
                        yuvBuffer.put(row, 0, len);
                    }
                }
            }
        } else {
            int uvWidth = width / 2;
            for (Image.Plane p : new Image.Plane[]{uPlane, vPlane}) {
                ByteBuffer pBuf = p.getBuffer();
                int pStride = p.getRowStride();
                if (pStride == uvWidth && pBuf.remaining() == uvWidth * uvHeight) {
                    yuvBuffer.put(pBuf);
                } else {
                    byte[] row = new byte[uvWidth];
                    ByteBuffer dup = pBuf.duplicate();
                    for (int r = 0; r < uvHeight; r++) {
                        dup.position(r * pStride);
                        dup.get(row, 0, uvWidth);
                        yuvBuffer.put(row);
                    }
                }
            }
        }
    }
}
