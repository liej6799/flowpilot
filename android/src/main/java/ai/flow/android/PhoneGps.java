package ai.flow.android;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.os.Looper;
import android.util.Log;

// All listener state is confined to the activity's main thread.
final class PhoneGps implements LocationListener {
    private final Activity activity;
    private final LocationManager manager;
    private boolean visible, onroad, listening, requested;

    PhoneGps(Activity activity) {
        this.activity = activity;
        manager = activity.getSystemService(LocationManager.class);
    }

    private static native void submit(long elapsed, long utc, double lat, double lon, double altitude,
                                      float speed, float bearing, float horizontalAccuracy,
                                      float verticalAccuracy, float speedAccuracy, float bearingAccuracy);

    void setVisible(boolean value) {
        visible = value;
        update();
    }

    void setOnroad(boolean value) {
        onroad = value;
        update();
    }

    void update() {
        if (manager == null) return;
        boolean granted = activity.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
                == PackageManager.PERMISSION_GRANTED;
        boolean enable = visible && onroad && granted;
        try {
            if (listening && !enable) {
                listening = false;
                manager.removeUpdates(this);
            } else if (!listening && enable) {
                manager.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000L, 0f, this, Looper.getMainLooper());
                listening = true;
            }
        } catch (SecurityException | IllegalArgumentException e) {
            Log.w("PhoneGps", "Phone GPS unavailable", e);
        }
        if (visible && !granted && !requested) {
            requested = true;
            activity.requestPermissions(new String[]{Manifest.permission.ACCESS_COARSE_LOCATION,
                    Manifest.permission.ACCESS_FINE_LOCATION}, 730);
        }
    }

    @Override public void onLocationChanged(Location fix) {
        if (!listening || !fix.hasAltitude() || !fix.hasSpeed() || !fix.hasBearing()
                || !fix.hasAccuracy() || !fix.hasVerticalAccuracy() || !fix.hasSpeedAccuracy()
                || !fix.hasBearingAccuracy() || fix.isFromMockProvider()) return;
        submit(fix.getElapsedRealtimeNanos(), fix.getTime(), fix.getLatitude(), fix.getLongitude(),
                fix.getAltitude(), fix.getSpeed(), fix.getBearing(), fix.getAccuracy(),
                fix.getVerticalAccuracyMeters(), fix.getSpeedAccuracyMetersPerSecond(),
                fix.getBearingAccuracyDegrees());
    }
}
