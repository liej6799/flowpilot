package ai.flow.android;

import android.content.Context;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

/**
 * Lightweight direct file-backed reader/writer for LegacyPilot's Params store
 * (files/app/.comma/params/d/<key>), replacing the legacy ZMQ ParamsClient + keyvald daemon.
 */
public final class AndroidParams {
    private final File paramsDir;

    public AndroidParams(Context context) {
        this.paramsDir = new File(context.getFilesDir(), "app/.comma/params/d");
    }

    private File keyFile(String key) {
        return new File(paramsDir, key);
    }

    public boolean exists(String key) {
        File f = keyFile(key);
        return f.exists() && f.isFile();
    }

    public byte[] getBytes(String key) {
        File f = keyFile(key);
        if (!f.exists() || !f.isFile()) {
            return null;
        }
        try (FileInputStream in = new FileInputStream(f)) {
            int len = (int) f.length();
            if (len <= 0) {
                return new byte[0];
            }
            byte[] buf = new byte[len];
            int off = 0;
            while (off < len) {
                int r = in.read(buf, off, len - off);
                if (r < 0) break;
                off += r;
            }
            return buf;
        } catch (IOException e) {
            return null;
        }
    }

    public String getString(String key) {
        byte[] data = getBytes(key);
        return data == null ? null : new String(data, StandardCharsets.UTF_8);
    }

    public boolean existsAndCompare(String key, boolean value) {
        String s = getString(key);
        if (s == null) {
            return false;
        }
        return s.trim().equals("1") == value;
    }

    public void put(String key, byte[] value) {
        if (!paramsDir.exists()) {
            paramsDir.mkdirs();
        }
        File dst = keyFile(key);
        File tmp = new File(paramsDir, ".tmp_" + key + "_" + Thread.currentThread().getId());
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(value);
            out.flush();
        } catch (IOException e) {
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(dst)) {
            tmp.delete();
        }
    }

    public void put(String key, String value) {
        put(key, (value == null ? "" : value).getBytes(StandardCharsets.UTF_8));
    }

    public void putInt(String key, int value) {
        byte[] buf = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(value).array();
        put(key, buf);
    }

    public void blockTillExists(String key) throws InterruptedException {
        while (!exists(key)) {
            Thread.sleep(50);
        }
    }
}
