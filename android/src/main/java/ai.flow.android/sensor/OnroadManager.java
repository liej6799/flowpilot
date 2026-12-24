package ai.flow.android.sensor;

import android.content.Context;

import ai.flow.sensor.SensorInterface;

public class OnroadManager implements SensorInterface {
    private Context ctx;

    public OnroadManager(Context ctx) {
        this.ctx = ctx;
    }

    @Override
    public void dispose() {

    }

    public void start() {
        // Managed by LegacyPilot selfdrive/manager/manager.py via deviceState.started
        System.out.println("Onroad started (managed by ServiceManager)");
    }

    public void stop() {
        // Managed by LegacyPilot selfdrive/manager/manager.py via deviceState.started
        System.out.println("Onroad stopped (managed by ServiceManager)");
    }
}