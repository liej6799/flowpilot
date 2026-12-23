import os
import random

from cereal import log
from openpilot.system.hardware.base import HardwareBase, ThermalConfig

NetworkType = log.DeviceState.NetworkType
NetworkStrength = log.DeviceState.NetworkStrength


def _discover_android_thermal_config():
  base = "/sys/devices/virtual/thermal"
  cpu_zones = []
  gpu_zones = []
  mem_zone = None
  bat_zone = None
  ambient_zone = None
  pmic_zones = []

  try:
    entries = sorted(os.listdir(base))
  except OSError:
    return ThermalConfig(cpu=((None,), 1), gpu=((None,), 1), mem=(None, 1), bat=(None, 1), ambient=(None, 1), pmic=((None,), 1))

  for name in entries:
    if not name.startswith("thermal_zone"):
      continue
    zpath = os.path.join(base, name)
    try:
      with open(os.path.join(zpath, "type")) as f:
        ztype = f.read().strip()
      with open(os.path.join(zpath, "temp")) as f:
        raw = int(f.read().strip())
    except (OSError, ValueError):
      continue
    # Skip disabled/invalid sensors (e.g. -273000)
    if raw <= 0:
      continue

    tl = ztype.lower()
    if tl.startswith(("cpu-", "cpuss-", "tsens_tz_sensor")) or tl == "cpu_therm":
      cpu_zones.append(ztype)
    elif tl.startswith(("gpuss-", "gpu-")) or tl == "gpu":
      gpu_zones.append(ztype)
    elif mem_zone is None and (tl == "ddr" or tl.startswith("ddr-") or "mem" in tl):
      mem_zone = ztype
    elif tl == "battery":
      bat_zone = ztype
    elif bat_zone is None and tl == "batt_therm":
      bat_zone = ztype
    elif ambient_zone is None and tl in ("quiet_therm", "xo-therm", "skin-therm", "skin_therm"):
      ambient_zone = ztype
    elif tl.startswith("pm") and tl.endswith("_tz"):
      pmic_zones.append(ztype)

  return ThermalConfig(
    cpu=(tuple(cpu_zones[:8]) if cpu_zones else (None,), 1000),
    gpu=(tuple(gpu_zones[:4]) if gpu_zones else (None,), 1000),
    mem=(mem_zone, 1000),
    bat=(bat_zone, 1000),
    ambient=(ambient_zone, 1000),
    pmic=(tuple(pmic_zones[:4]) if pmic_zones else (None,), 1000),
  )


class Pc(HardwareBase):
  def get_os_version(self):
    return None

  def get_device_type(self):
    return "pc"

  def get_sound_card_online(self):
    return True

  def reboot(self, reason=None):
    print("REBOOT!")

  def uninstall(self):
    print("uninstall")

  def get_imei(self, slot):
    return "%015d" % random.randint(0, 1 << 32)

  def get_serial(self):
    return "cccccccc"

  def get_subscriber_info(self):
    return ""

  def get_network_info(self):
    return None

  def get_network_type(self):
    return NetworkType.wifi

  def get_sim_info(self):
    return {
      'sim_id': '',
      'mcc_mnc': None,
      'network_type': ["Unknown"],
      'sim_state': ["ABSENT"],
      'data_connected': False
    }

  def get_network_strength(self, network_type):
    return NetworkStrength.unknown

  def get_current_power_draw(self):
    return 0

  def get_som_power_draw(self):
    return 0

  def shutdown(self):
    print("SHUTDOWN!")

  def get_thermal_config(self):
    if "ANDROID_DATA" in os.environ:
      return _discover_android_thermal_config()
    return ThermalConfig(cpu=((None,), 1), gpu=((None,), 1), mem=(None, 1), bat=(None, 1), ambient=(None, 1), pmic=((None,), 1))

  def set_screen_brightness(self, percentage):
    pass

  def get_screen_brightness(self):
    return 0

  def set_power_save(self, powersave_enabled):
    pass

  def get_gpu_usage_percent(self):
    return 0

  def get_modem_temperatures(self):
    return []

  def get_nvme_temperatures(self):
    return []

  def initialize_hardware(self):
    pass

  def get_networks(self):
    return None
