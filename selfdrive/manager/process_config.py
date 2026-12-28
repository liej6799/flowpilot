import os

from cereal import car
from openpilot.common.params import Params
from openpilot.system.hardware import PC, TICI, EON
from openpilot.selfdrive.manager.process import PythonProcess, NativeProcess, DaemonProcess

WEBCAM = os.getenv("USE_WEBCAM") is not None
ANDROID = "ANDROID_DATA" in os.environ

def driverview(started: bool, params: Params, CP: car.CarParams) -> bool:
  return started or params.get_bool("IsDriverViewEnabled")

def notcar(started: bool, params: Params, CP: car.CarParams) -> bool:
  return started and CP.notCar

def iscar(started: bool, params: Params, CP: car.CarParams) -> bool:
  return started and not CP.notCar

def logging(started, params, CP: car.CarParams) -> bool:
  run = (not CP.notCar) or not params.get_bool("DisableLogging")
  return started and run

def ublox_available() -> bool:
  return True if EON else os.path.exists('/dev/ttyHS0') and not os.path.exists('/persist/comma/use-quectel-gps')

def ublox(started, params, CP: car.CarParams) -> bool:
  use_ublox = ublox_available()
  if use_ublox != params.get_bool("UbloxAvailable"):
    params.put_bool("UbloxAvailable", use_ublox)
  return started and use_ublox

def qcomgps(started, params, CP: car.CarParams) -> bool:
  return started and not ublox_available()

def always_run(started, params, CP: car.CarParams) -> bool:
  return True

def only_onroad(started: bool, params, CP: car.CarParams) -> bool:
  return started

def only_offroad(started, params, CP: car.CarParams) -> bool:
  return not started

procs = [
  PythonProcess("keyvald", "selfdrive.keyvald", always_run, enabled=ANDROID, auto_restart=ANDROID),
  NativeProcess("camerad", "selfdrive/camerad", ["./camerad"], driverview, enabled=not ANDROID),
  NativeProcess("clocksd", "system/clocksd", ["./clocksd"], only_onroad, enabled=not ANDROID),
  NativeProcess("logcatd", "system/logcatd", ["./logcatd"], only_onroad, enabled=not ANDROID),
  NativeProcess("proclogd", "system/proclogd", ["./proclogd"], only_onroad, enabled=not ANDROID),
  PythonProcess("logmessaged", "system.logmessaged", always_run, auto_restart=ANDROID),
  # PythonProcess("micd", "system.micd", callback=iscar),
  # PythonProcess("timezoned", "system.timezoned", enabled=not PC, offroad=True),

  DaemonProcess("manage_athenad", "selfdrive.athena.manage_athenad", "AthenadPid", enabled=not ANDROID),
  NativeProcess("dmonitoringmodeld", "selfdrive/hybrid_modeld", ["./dmonitoringmodeld"], driverview, enabled=(not ANDROID and (not PC or WEBCAM))),
  # NativeProcess("encoderd", "system/loggerd", ["./encoderd"]),
  # NativeProcess("stream_encoderd", "system/loggerd", ["./encoderd", "--stream"], onroad=False, callback=notcar),
  NativeProcess("loggerd", "selfdrive/loggerd", ["./loggerd"], logging, enabled=not ANDROID),
  NativeProcess("modeld", "selfdrive/hybrid_modeld" if not Params().get_bool("dp_0813") else "selfdrive/legacy_modeld", ["./modeld"], only_onroad, enabled=not ANDROID),
  # NativeProcess("mapsd", "selfdrive/navd", ["./mapsd"]),
  # NativeProcess("navmodeld", "selfdrive/modeld", ["./navmodeld"]),
  NativeProcess("sensord", "system/sensord", ["./sensord"], always_run if EON else only_onroad, enabled=(not ANDROID and not PC)),
  NativeProcess("ui", "selfdrive/ui", ["./ui"], always_run, enabled=not ANDROID, watchdog_max_dt=(5 if not PC else None)),
  NativeProcess("soundd", "selfdrive/ui/soundd", ["./soundd"], only_onroad, enabled=not ANDROID),
  NativeProcess("locationd", "selfdrive/locationd", ["./locationd"], only_onroad, enabled=not ANDROID),
  NativeProcess("boardd", "selfdrive/boardd", ["./boardd"], always_run, enabled=False),
  PythonProcess("calibrationd", "selfdrive.locationd.calibrationd", only_onroad,
                auto_restart=ANDROID, heartbeat_service="liveCalibration", hang_timeout_s=20.0,
                startup_grace_s=20.0, require_services=("cameraOdometry",)),
  PythonProcess("torqued", "selfdrive.locationd.torqued", only_onroad,
                auto_restart=ANDROID, heartbeat_service="liveTorqueParameters", hang_timeout_s=20.0,
                startup_grace_s=25.0, require_services=("liveLocationKalman",), require_params=("CarParams",)),
  PythonProcess("controlsd", "selfdrive.controls.controlsd", only_onroad,
                auto_restart=ANDROID, heartbeat_service="controlsState", hang_timeout_s=10.0,
                startup_grace_s=25.0, require_services=("can",)),
  PythonProcess("deleter", "selfdrive.loggerd.deleter", always_run, auto_restart=ANDROID),
  PythonProcess("dmonitoringd", "selfdrive.legacy_monitoring.dmonitoringd", driverview, enabled=(not ANDROID and (not PC or WEBCAM))),
  # PythonProcess("laikad", "selfdrive.locationd.laikad"),
  # PythonProcess("rawgpsd", "system.sensord.rawgps.rawgpsd", enabled=TICI, onroad=False, callback=qcomgps),
  PythonProcess("navd", "selfdrive.navd.navd", always_run, enabled=ANDROID, auto_restart=ANDROID),
  PythonProcess("pandad", "selfdrive.boardd.pandad", always_run, enabled=not ANDROID),
  PythonProcess("paramsd", "selfdrive.locationd.paramsd", only_onroad,
                auto_restart=ANDROID, heartbeat_service="liveParameters", hang_timeout_s=20.0,
                startup_grace_s=25.0, require_services=("liveLocationKalman", "carState"), require_params=("CarParams",)),
  NativeProcess("ubloxd", "system/ubloxd", ["./ubloxd"], ublox, enabled=(not ANDROID and not PC)),
  # PythonProcess("pigeond", "system.sensord.pigeond", enabled=TICI, onroad=False, callback=ublox),
  PythonProcess("plannerd", "selfdrive.controls.plannerd", only_onroad,
                auto_restart=ANDROID, heartbeat_service="lateralPlan", hang_timeout_s=15.0,
                startup_grace_s=25.0, require_services=("modelV2",), require_params=("CarParams",)),
  PythonProcess("radard", "selfdrive.controls.radard", only_onroad,
                auto_restart=ANDROID, heartbeat_service="radarState", hang_timeout_s=15.0,
                startup_grace_s=25.0, require_services=("can",), require_params=("CarParams",)),
  PythonProcess("thermald", "selfdrive.thermald.thermald", always_run,
                auto_restart=ANDROID, heartbeat_service="deviceState", hang_timeout_s=12.0,
                startup_grace_s=15.0),
  PythonProcess("tombstoned", "selfdrive.tombstoned", always_run, enabled=(not ANDROID and not PC)),
  PythonProcess("updated", "selfdrive.updated", only_offroad, enabled=(ANDROID or not PC), auto_restart=ANDROID),
  PythonProcess("uploader", "selfdrive.loggerd.uploader", only_offroad, enabled=not ANDROID),
  # PythonProcess("statsd", "selfdrive.statsd", offroad=True),

  # debug procs
  NativeProcess("bridge", "cereal/messaging", ["./bridge"], notcar, enabled=not ANDROID),
  # rick - webjoystick needs aiohttp, install additional modules manually: pip install aiohttp aiortc
  # PythonProcess("webjoystick", "tools.bodyteleop.web", onroad=False, callback=notcar),

  # EON only
  PythonProcess("rtshield", "selfdrive.rtshield", only_onroad, enabled=EON),
  PythonProcess("shutdownd", "system.hardware.eon.shutdownd", only_onroad, enabled=EON),
  PythonProcess("androidd", "system.hardware.eon.androidd", always_run, enabled=EON),
]

managed_processes = {p.name: p for p in procs}
