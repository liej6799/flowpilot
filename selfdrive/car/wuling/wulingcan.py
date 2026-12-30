from cereal import car
from openpilot.selfdrive.car.wuling.values import CAR

VisualAlert = car.CarControl.HUDControl.VisualAlert


def wuling_checksum(dat):
  return sum(dat) & 0xFF


def create_steering_control(packer, apply_steer, idx, steer_req, active_gain=0x64):
  # Stock Alvez 0x225 uses ACTIVE_2 (byte[2], 0..100 / 0x00..0x64) as a smooth EPS torque gain ramp.
  # Panda safety_wuling.h requires ACTIVE_2 == 0 whenever STEER_LOCK == 0.
  active_2 = int(round(max(0, min(0x64, active_gain)))) if steer_req else 0
  values = {
    "ACTIVE": 0x64,  # Always active
    "ACTIVE_2": active_2,
    "STEER_LOCK": 1 if steer_req else 0,
    "COUNTER": idx & 0x3,
    "STEER_ANGLE_CMD": -apply_steer,
  }

  dat = packer.make_can_msg("STEERING_LKA", 0, values)[2]
  values["CHECKSUM"] = wuling_checksum(dat[:-1])

  return packer.make_can_msg("STEERING_LKA", 0, values)


def create_gas_command(packer, idx, acc_req, brake_active, throttle):
  # Match stock Wuling Alvez 0x263 states:
  # - ACC off:            byte[2]=0x00, byte[4]=0x00, throttle=1696
  # - ACC on + gas/coast: byte[2]=0x60, byte[4]=0x44, throttle=1696..1954
  # - ACC on + braking:   byte[2]=0x60, byte[4]=0x40, throttle=1696
  gas_val = throttle if (acc_req and not brake_active) else 1696
  values = {
    "ALWAYS_ON_1": 5,
    "ALWAYS_ON_2": 0x78,
    "ACC_ACTIVE_1": 32 if acc_req else 0,
    "ACC_ACTIVE_2": 1 if acc_req else 0,
    "GAS_ACTIVE_2": 1 if acc_req else 0,
    "INV_GAS_ACTIVE_2": 0,
    "COUNTER": idx & 0x3,
    "GAS_ACTIVE": 4 if (acc_req and not brake_active) else 0,
    "GAS_THROTTLE": gas_val,
  }

  dat = packer.make_can_msg("AccStatus", 0, values)[2]
  values["CHECKSUM"] = wuling_checksum(dat[:-1])

  return packer.make_can_msg("AccStatus", 0, values)


def create_brake_command(packer, apply_brake, idx):
  # Match GM EBCMFrictionBrakeCmd & stock Wuling Alvez 0x260:
  # 12-bit signed deceleration in bytes 0..1: 0x000 when idle, (0x1000 - apply_brake) & 0xfff when braking
  brake_active = apply_brake > 0
  brake = (0x1000 - apply_brake) & 0xfff if brake_active else 0
  values = {
    "BRAKE_CMD": (brake >> 8) & 0xf,
    "BRAKE_CMD_2": 16 if brake_active else 0,
    "COUNTER": idx & 0x3,
    "BRAKE_VAL": brake & 0xff,
  }

  dat = packer.make_can_msg("BrakeCMD", 0, values)[2]
  values["CHECKSUM"] = wuling_checksum(dat[:-1])

  return packer.make_can_msg("BrakeCMD", 0, values)


def create_acc_hud_control(packer, idx, acc_req, target_speed_kph, car_fingerprint=None):
  target_speed = min(target_speed_kph, 255)
  values = {
    "ACCSpeedSetpoint": target_speed if acc_req else 0,
    "ALWAYS_208": 0x60 if car_fingerprint == CAR.ALVEZ else 208,
    "ALWAYS_6": 6,
    "ACC_ENABLED_1": 1 if acc_req else 0,
    "ACC_ENABLED_2": 32 if acc_req else 0,
    "ACC_ENABLED_3": 1 if acc_req else 0,
    "COUNTER": idx & 0x3,
  }

  dat = packer.make_can_msg("ASCMActiveCruiseControlStatus", 0, values)[2]
  values["CHECKSUM"] = wuling_checksum(dat[:-1])

  return packer.make_can_msg("ASCMActiveCruiseControlStatus", 0, values)


def create_lkas_hud_control(packer, idx, acc_req, lat_active=False, car_fingerprint=None):
  # Match stock Wuling Alvez 0x373 HUD states:
  # - Off:                  00 00 00 00 a4 00 00
  # - Standby (ACC on):     02 00 00 00 a4 00 00
  # - Active ICA/LKAS:      06 0c 01 00 a4 00 00 (green steering wheel + green lanes)
  alvez_lat_active = (car_fingerprint == CAR.ALVEZ) and lat_active
  values = {
    "ALWAYS_108": 0xa4 if car_fingerprint == CAR.ALVEZ else 108,
    "LKA_ACTIVE": 1 if (acc_req or alvez_lat_active) else 0,
    "LKAS_ACTIVE_2": 1 if alvez_lat_active else 0,
    "LKAS_STATE": 1 if alvez_lat_active else 0,
    "LKAS_STATE_2": 1 if alvez_lat_active else 0,
    "LKAS_LANE_ICON": 1 if alvez_lat_active else 0,
    "COUNTER": idx & 0x3,
  }

  dat = packer.make_can_msg("LkasHud", 0, values)[2]
  values["CHECKSUM"] = wuling_checksum(dat[:-1])

  return packer.make_can_msg("LkasHud", 0, values)
