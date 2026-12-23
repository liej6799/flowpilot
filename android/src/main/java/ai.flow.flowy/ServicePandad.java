package ai.flow.flowy;

import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.AssetManager;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;

public class ServicePandad extends Service {

    private static final String TAG = "ServicePandad";
    private static final String ACTION_USB_PERMISSION = "ai.flow.flowy.USB_PERMISSION";

    private static final int FLASH_UP_TO_DATE = 0;
    private static final int FLASH_ENTERED_BOOTSTUB = 1;
    private static final int FLASH_COMPLETED = 2;
    private static final int MAX_BOOTSTUB_FLASH_ATTEMPTS = 2;

    private final Object usbLock = new Object();
    private boolean receiverRegistered = false;
    private volatile boolean serviceRunning = false;
    private boolean pandaFlashLoaded = false;

    private UsbDevice activeDevice = null;
    private UsbDeviceConnection activeConnection = null;
    private Thread pandaThread = null;
    private Thread usbWatcherThread = null;
    private volatile String pendingPermissionDevice = null;
    private int bootstubFlashAttempts = 0;
    private long lastFlashAttemptMs = 0L;

    private static boolean isPandaDevice(UsbDevice device) {
        if (device == null) {
            return false;
        }
        int vid = device.getVendorId();
        int pid = device.getProductId();
        return (vid == 0xbbaa || vid == 0x3801) && (pid == 0xddcc || pid == 0xddee);
    }

    private static boolean isBootstubDevice(UsbDevice device) {
        return device != null && device.getProductId() == 0xddee;
    }

    private File preparePandaFirmwareDir() {
        File fwDir = new File(getFilesDir(), "panda_fw");
        if (!fwDir.exists()) {
            fwDir.mkdirs();
        }
        AssetManager assets = getAssets();
        String[] files = {"panda.bin.signed", "panda_h7.bin.signed"};
        for (String name : files) {
            File dst = new File(fwDir, name);
            File tmp = new File(fwDir, name + ".tmp");
            try (InputStream in = assets.open("panda_fw/" + name);
                 FileOutputStream out = new FileOutputStream(tmp)) {
                byte[] buf = new byte[16 * 1024];
                int n;
                while ((n = in.read(buf)) > 0) {
                    out.write(buf, 0, n);
                }
                out.flush();
                if (dst.exists()) {
                    dst.delete();
                }
                if (!tmp.renameTo(dst)) {
                    Log.w(TAG, "Failed to move firmware file into place: " + dst);
                }
            } catch (IOException e) {
                Log.w(TAG, "Unable to extract panda_fw/" + name + " from assets", e);
            }
        }
        return fwDir;
    }

    private final BroadcastReceiver usbReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String action = intent.getAction();
            Log.i(TAG, "USB intent received: " + action);

            if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(action)) {
                UsbDevice usbDevice = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                if (isPandaDevice(usbDevice)) {
                    pendingPermissionDevice = null;
                    handlePandaDevice(usbDevice);
                }
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(action)) {
                UsbDevice usbDevice = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                synchronized (usbLock) {
                    if (usbDevice != null && activeDevice != null &&
                            usbDevice.getDeviceName().equals(activeDevice.getDeviceName())) {
                        Log.i(TAG, "Panda detached: " + usbDevice.getDeviceName());
                        stopActivePandaLocked();
                    }
                    if (usbDevice != null && usbDevice.getDeviceName().equals(pendingPermissionDevice)) {
                        pendingPermissionDevice = null;
                    }
                    // Only reset bootstub retry counter if user physically unplugged (>4s after last flash)
                    if (System.currentTimeMillis() - lastFlashAttemptMs > 4000L) {
                        bootstubFlashAttempts = 0;
                    }
                }
            } else if (ACTION_USB_PERMISSION.equals(action)) {
                UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                boolean granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false);
                pendingPermissionDevice = null;
                if (granted && isPandaDevice(device)) {
                    openAndStartPanda(device);
                } else {
                    Log.w(TAG, "USB permission denied or invalid device: " + device);
                }
            }
        }
    };

    private void handlePandaDevice(UsbDevice device) {
        if (!isPandaDevice(device)) {
            return;
        }
        UsbManager usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
        if (usbManager == null) {
            return;
        }

        synchronized (usbLock) {
            if (activeDevice != null && pandaThread != null && pandaThread.isAlive()) {
                return;
            }
            if (isBootstubDevice(device) && bootstubFlashAttempts >= MAX_BOOTSTUB_FLASH_ATTEMPTS) {
                return;
            }
        }

        if (usbManager.hasPermission(device)) {
            openAndStartPanda(device);
        } else {
            String devName = device.getDeviceName();
            if (devName.equals(pendingPermissionDevice)) {
                return;
            }
            pendingPermissionDevice = devName;
            Log.i(TAG, "Requesting USB permission for Panda " + devName
                    + String.format(" (VID=0x%04x PID=0x%04x)", device.getVendorId(), device.getProductId()));
            Intent permIntent = new Intent(ACTION_USB_PERMISSION);
            permIntent.setPackage(getPackageName());
            int flags = PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                flags |= PendingIntent.FLAG_MUTABLE;
            }
            PendingIntent pendingIntent = PendingIntent.getBroadcast(this, 0, permIntent, flags);
            usbManager.requestPermission(device, pendingIntent);
        }
    }

    private void openAndStartPanda(UsbDevice device) {
        UsbManager usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
        if (usbManager == null || device == null) {
            return;
        }

        synchronized (usbLock) {
            if (activeDevice != null && pandaThread != null && pandaThread.isAlive()) {
                Log.i(TAG, "Panda already running on " + activeDevice.getDeviceName());
                return;
            }
            if (isBootstubDevice(device) && bootstubFlashAttempts >= MAX_BOOTSTUB_FLASH_ATTEMPTS) {
                Log.w(TAG, "Skipping bootstub flash after " + bootstubFlashAttempts
                        + " attempts (Panda may need debug bootstub via DFU); unplug and replug to retry");
                return;
            }

            UsbDeviceConnection conn = usbManager.openDevice(device);
            if (conn == null) {
                Log.w(TAG, "Failed to open USB device " + device.getDeviceName());
                return;
            }

            final int fd = conn.getFileDescriptor();
            if (fd < 0) {
                Log.w(TAG, "Invalid USB file descriptor for " + device.getDeviceName());
                conn.close();
                return;
            }

            final boolean bootstubPid = isBootstubDevice(device);
            activeDevice = device;
            activeConnection = conn;
            Log.i(TAG, "Opening Panda " + device.getDeviceName()
                    + String.format(" (VID=0x%04x PID=0x%04x)", device.getVendorId(), device.getProductId())
                    + " fd=" + fd + " serial=" + conn.getSerial());

            pandaThread = new Thread(() -> {
                try {
                    if (pandaFlashLoaded) {
                        File fwDir = new File(getFilesDir(), "panda_fw");
                        if (!new File(fwDir, "panda.bin.signed").exists()) {
                            fwDir = new File(getFilesDir(), "app/panda/board/obj");
                        }
                        int flashStatus = nativeCheckOrFlashPanda(fd, fwDir.getAbsolutePath());
                        if (flashStatus == FLASH_ENTERED_BOOTSTUB) {
                            lastFlashAttemptMs = System.currentTimeMillis();
                            Log.i(TAG, "Panda rebooting into bootstub for firmware update");
                            return;
                        } else if (flashStatus == FLASH_COMPLETED) {
                            synchronized (usbLock) {
                                bootstubFlashAttempts++;
                                lastFlashAttemptMs = System.currentTimeMillis();
                            }
                            Log.i(TAG, "Panda firmware flashed successfully; waiting for reboot into app mode");
                            return;
                        } else if (flashStatus == FLASH_UP_TO_DATE) {
                            synchronized (usbLock) {
                                bootstubFlashAttempts = 0;
                            }
                            Log.i(TAG, "Panda firmware verified up to date; starting boardd");
                        } else {
                            Log.w(TAG, "Panda firmware check/flash returned error (" + flashStatus + ")");
                            if (bootstubPid) {
                                synchronized (usbLock) {
                                    bootstubFlashAttempts++;
                                    lastFlashAttemptMs = System.currentTimeMillis();
                                }
                                return;
                            }
                        }
                    }
                    nativeStart(fd);
                } catch (Throwable t) {
                    Log.e(TAG, "boardd nativeStart failed", t);
                } finally {
                    synchronized (usbLock) {
                        if (activeConnection == conn) {
                            try {
                                conn.close();
                            } catch (Throwable ignored) {
                            }
                            activeConnection = null;
                            activeDevice = null;
                            pandaThread = null;
                        }
                    }
                    Log.i(TAG, "Panda thread exited for fd=" + fd);
                }
            }, "BoarddPanda");
            pandaThread.start();
        }
    }

    private void stopActivePandaLocked() {
        try {
            nativeStop();
        } catch (Throwable ignored) {
        }
        Thread t = pandaThread;
        if (t != null && t.isAlive()) {
            try {
                t.join(1500);
            } catch (InterruptedException ignored) {
            }
        }
        if (activeConnection != null) {
            try {
                activeConnection.close();
            } catch (Throwable ignored) {
            }
            activeConnection = null;
        }
        activeDevice = null;
        pandaThread = null;
    }

    private void scanConnectedPandas() {
        UsbManager manager = (UsbManager) getSystemService(Context.USB_SERVICE);
        if (manager == null) {
            return;
        }
        HashMap<String, UsbDevice> deviceList = manager.getDeviceList();
        for (UsbDevice usbDevice : deviceList.values()) {
            if (isPandaDevice(usbDevice)) {
                handlePandaDevice(usbDevice);
                break;
            }
        }
    }

    public int startType() {
        return START_STICKY;
    }

    @Override
    public IBinder onBind(Intent arg0) {
        return null;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        System.loadLibrary("pandad");
        try {
            System.loadLibrary("pandaflash");
            pandaFlashLoaded = true;
            preparePandaFirmwareDir();
            Log.i(TAG, "Loaded libpandaflash and prepared panda_fw assets");
        } catch (Throwable t) {
            pandaFlashLoaded = false;
            Log.w(TAG, "Failed to load libpandaflash; skipping auto-flash", t);
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (!receiverRegistered) {
            IntentFilter attachFilter = new IntentFilter();
            attachFilter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
            attachFilter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
            attachFilter.addAction(ACTION_USB_PERMISSION);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(usbReceiver, attachFilter, Context.RECEIVER_EXPORTED);
            } else {
                registerReceiver(usbReceiver, attachFilter);
            }
            receiverRegistered = true;
        }

        if (!serviceRunning) {
            serviceRunning = true;
            usbWatcherThread = new Thread(() -> {
                while (serviceRunning) {
                    try {
                        boolean connected;
                        synchronized (usbLock) {
                            connected = (pandaThread != null && pandaThread.isAlive());
                        }
                        if (!connected) {
                            scanConnectedPandas();
                        }
                        Thread.sleep(1500);
                    } catch (InterruptedException ignored) {
                        break;
                    } catch (Throwable t) {
                        Log.w(TAG, "USB watcher error", t);
                    }
                }
            }, "PandaUsbWatcher");
            usbWatcherThread.start();
        } else {
            scanConnectedPandas();
        }

        return START_STICKY;
    }

    public static void start(Context ctx) {
        Intent serviceIntent = new Intent(ctx, ServicePandad.class);
        ctx.startService(serviceIntent);
    }

    @Override
    public void onDestroy() {
        serviceRunning = false;
        if (usbWatcherThread != null) {
            usbWatcherThread.interrupt();
            usbWatcherThread = null;
        }
        synchronized (usbLock) {
            stopActivePandaLocked();
        }
        if (receiverRegistered) {
            try {
                unregisterReceiver(usbReceiver);
            } catch (Throwable ignored) {
            }
            receiverRegistered = false;
        }
        super.onDestroy();
    }

    public static native int nativeCheckOrFlashPanda(int fd, String fwDir);
    public static native void nativeStart(int fd);
    public static native void nativeStop();
}
