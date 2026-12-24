package ai.flow.launcher;

import ai.flow.common.ParamsInterface;
import ai.flow.common.Path;
import ai.flow.common.transformations.Camera;
import ai.flow.common.utils;
import ai.flow.modeld.*;
import ai.flow.sensor.SensorInterface;
import ai.flow.sensor.SensorManager;
import ai.flow.sensor.camera.CameraManager;

import java.util.HashMap;
import java.util.Map;


public class Launcher {
    public ModelExecutor modeld;
    public Map<String, SensorInterface> sensors;
    public Map<String, SensorInterface> managers;
    // public FlowInitd flowInitd = new FlowInitd();
    public ParamsInterface params = ParamsInterface.getInstance();
    SensorInterface cameraManager;
    SensorInterface pandaManager;

    public Launcher(Map<String, SensorInterface> sensors, ModelExecutor modelExecutor, Map<String, SensorInterface> managers){
        this.sensors = sensors;
        this.modeld = modelExecutor;
        this.managers = managers;
    }

    public void initModelD() {
        modeld.init();
    }

    public void startSensorD() {
        for (String sensorName : sensors.keySet()) {
//            if (!sensors.get(sensorName).isRunning())
            sensors.get(sensorName).start();
        }
    }

    public void dispose() {
        for (String sensorName : sensors.keySet()) {
            sensors.get(sensorName).stop();
        }
        modeld.dispose();
        // flowInitd.send(FlowInitd.SIGSTOP);
    }

    public void startAllD() {
        startSensorD();
        initModelD();
        this.managers.get("panda").start();
    }
}
