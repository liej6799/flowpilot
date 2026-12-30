from dataclasses import dataclass
from enum import Enum
from strenum import StrEnum
from typing import Dict, List, Union

from cereal import car
from openpilot.selfdrive.car import AngleRateLimit, dbc_dict
from openpilot.selfdrive.car.docs_definitions import CarFootnote, CarHarness, CarInfo, CarParts, Column

Ecu = car.CarParams.Ecu


class CarControllerParams:
  STEER_STEP = 2  # control frames per command
  BUTTONS_STEP = 2
  HUD_STEP = 5

  STEER_MAX = 350  # Safety limit, not LKA max. Trucks use 600.
  STEER_DELTA_UP = 3
  STEER_DELTA_DOWN = 3
  STEER_ERROR_MAX = 80
  MIN_STEER_SPEED = 3.  # m/s

  STEER_DRIVER_ALLOWANCE = 80
  STEER_DRIVER_MULTIPLIER = 3
  STEER_DRIVER_FACTOR = 1
  NEAR_STOP_BRAKE_PHASE = 0.5  # m/s
  INACTIVE_STEER_STEP = 10  # Inactive control frames per command (10hz)

  ADAS_KEEPALIVE_STEP = 100
  CAMERA_KEEPALIVE_STEP = 100
  STEER_THRESHOLD = 60
  HUD_MULTIPLIER = 0.685

  # Angle limits at 50 Hz (STEER_STEP = 2) tuned softer at low speed to match stock EPS feel
  # while staying well inside Panda safety_wuling.h rate limits.
  ANGLE_RATE_LIMIT_UP = AngleRateLimit(speed_bp=[0., 5., 15.], angle_v=[3.0, 1.2, .3])
  ANGLE_RATE_LIMIT_DOWN = AngleRateLimit(speed_bp=[0., 5., 15.], angle_v=[4.0, 2.5, .8])
  MAX_ANGLE_DELTA = 10.  # deg around measured steeringAngleDeg (caps EPS angle-PID stiffness)
  STEER_DRIVER_TORQUE_START = 50.  # start smoothly yielding to driver hands above this torque
  STEER_DRIVER_TORQUE_FULL = 95.   # fully yield angle target toward measured wheel angle

  # Stock Alvez 0x225 ACTIVE_2 (0..100%) EPS torque/stiffness gain ramp at 50 Hz:
  # - Ramps up +1.25%/frame (~1.6 s) on engage or after driver override release
  # - Ramps down -6.25%/frame (~0.32 s) during driver override (steeringPressed)
  STEER_GAIN_MAX = 100.
  STEER_GAIN_UP_RATE = 1.25
  STEER_GAIN_DOWN_RATE = 6.25

  ACCEL_MAX = 2.  # m/s^2
  ACCEL_MIN = -3.5  # m/s^2

  ACCEL_LOOKUP_BP = [0., 0., 2]
  ACCEL_LOOKUP_V = [0, 0, 100]

  def __init__(self, CP):
    self.ZERO_GAS = 1730  # Coasting
    self.MAX_BRAKE = 500  # 12-bit signed decel counts (matches GM EBCMFrictionBrakeCmd)
    self.MAX_GAS = 1954
    self.MAX_ACC_REGEN = 1696
    self.INACTIVE_REGEN = 1696

    # Match GM ICE longitudinal blending (small -0.1 m/s^2 engine-braking band before friction brake)
    max_regen_acceleration = -0.1
    self.GAS_LOOKUP_BP = [max_regen_acceleration, 0., self.ACCEL_MAX]
    self.GAS_LOOKUP_V = [self.MAX_ACC_REGEN, self.ZERO_GAS, self.MAX_GAS]

    self.BRAKE_LOOKUP_BP = [self.ACCEL_MIN, max_regen_acceleration]
    self.BRAKE_LOOKUP_V = [self.MAX_BRAKE, 0.]


class CAR(StrEnum):
  ALMAS_RS_PRO = "WULING ALMAZ RS PRO 2022"
  ALVEZ = "WULING ALVEZ"


class Footnote(Enum):
  OBD_II = CarFootnote(
    'Wuling Almaz RS / Alvez with ACC and LKAS',
    Column.MODEL)


@dataclass
class WulingCarInfo(CarInfo):
  package: str = "Adaptive Cruise Control (ACC)"

  def init_make(self, CP: car.CarParams):
    self.car_parts = CarParts.common([CarHarness.gm])


CAR_INFO: Dict[str, Union[WulingCarInfo, List[WulingCarInfo]]] = {
  CAR.ALMAS_RS_PRO: WulingCarInfo("Wuling Almaz RS Pro 2022"),
  CAR.ALVEZ: WulingCarInfo("Wuling Alvez"),
}


class CruiseButtons:
  INIT = 0
  NONE = 0
  UNPRESS = 0
  GAP_DOWN = 1
  GAP_UP = 2
  DECEL_SET = 4
  RES_ACCEL = 8
  MAIN = 16
  CANCEL = 32
  TJA = 32


class AccState:
  OFF = 0
  ACTIVE = 1
  FAULTED = 3
  STANDSTILL = 4


class CanBus:
  POWERTRAIN = 0
  OBSTACLE = 1
  CAMERA = 2
  CHASSIS = 2
  SW_GMLAN = 3
  LOOPBACK = 128
  DROPPED = 192


DBC = {
  CAR.ALMAS_RS_PRO: dbc_dict('wuling_almazrs_generated', None),
  CAR.ALVEZ: dbc_dict('wuling_almazrs_generated', None),
}

PREGLOBAL_CARS = []
