#!/usr/bin/env python3
from cereal import car
from openpilot.common.conversions import Conversions as CV
from openpilot.selfdrive.car import create_button_events, get_safety_config
from openpilot.selfdrive.car.interfaces import CarInterfaceBase
from openpilot.selfdrive.car.wuling.values import CAR, CruiseButtons, PREGLOBAL_CARS, CarControllerParams

ButtonType = car.CarState.ButtonEvent.Type
TransmissionType = car.CarParams.TransmissionType
GearShifter = car.CarState.GearShifter
EventName = car.CarEvent.EventName

BUTTONS_DICT = {
  CruiseButtons.RES_ACCEL: ButtonType.accelCruise,
  CruiseButtons.DECEL_SET: ButtonType.decelCruise,
  CruiseButtons.MAIN: ButtonType.altButton3,
  CruiseButtons.CANCEL: ButtonType.cancel,
}

CRUISE_OVERRIDE_SPEED_MIN = 5 * CV.KPH_TO_MS


class CarInterface(CarInterfaceBase):
  @staticmethod
  def get_pid_accel_limits(CP, current_speed, cruise_speed):
    return CarControllerParams.ACCEL_MIN, CarControllerParams.ACCEL_MAX

  @staticmethod
  def _get_params(ret, candidate, fingerprint, car_fw, experimental_long, docs):
    ret.carName = "wuling"
    ret.radarUnavailable = True
    ret.dashcamOnly = candidate in PREGLOBAL_CARS
    ret.autoResumeSng = False
    ret.notCar = False

    ret.safetyConfigs = [get_safety_config(car.CarParams.SafetyModel.wuling)]

    ret.mass = 1950.
    ret.wheelbase = 2.75
    ret.steerRatio = 17.7
    ret.tireStiffnessFactor = 1.0
    ret.centerToFront = ret.wheelbase * 0.4

    ret.openpilotLongitudinalControl = True

    ret.steerLimitTimer = 1.0
    ret.steerActuatorDelay = 0.1
    ret.longitudinalActuatorDelayUpperBound = 0.5  # large delay to initially start braking

    ret.steerControlType = car.CarParams.SteerControlType.angle
    ret.transmissionType = TransmissionType.automatic

    ret.minEnableSpeed = 5 * CV.MPH_TO_MS
    ret.minSteerSpeed = 0 * CV.MPH_TO_MS
    ret.pcmCruise = False

    ret.longitudinalTuning.kpBP = [0., 5., 35.]
    ret.longitudinalTuning.kpV = [1.2, 0.8, 0.5]
    ret.longitudinalTuning.kiBP = [0., 35.]
    ret.longitudinalTuning.kiV = [0.18, 0.12]

    return ret

  # returns a car.CarState
  def _update(self, c):
    ret = self.CS.update(self.cp, self.cp_cam, self.cp_loopback)
    ret.engineRpm = self.CS.engineRPM

    ret.buttonEvents = create_button_events(self.CS.cruise_buttons, self.CS.prev_cruise_buttons,
                                            BUTTONS_DICT, CruiseButtons.UNPRESS)

    events = self.create_common_events(
      ret,
      extra_gears=[GearShifter.sport, GearShifter.low, GearShifter.eco, GearShifter.manumatic],
      pcm_enable=self.CP.pcmCruise,
      enable_buttons=(ButtonType.decelCruise, ButtonType.accelCruise),
    )

    if ret.cruiseState.standstill and not ret.brakePressed:
      events.add(EventName.resumeRequired)

    ret.events = events.to_msg()
    return ret

  def apply(self, c, now_nanos):
    return self.CC.update(c, self.CS, now_nanos)
