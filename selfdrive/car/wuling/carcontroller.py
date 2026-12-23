from cereal import car
from openpilot.common.conversions import Conversions as CV
from openpilot.common.numpy_fast import interp
from opendbc.can.packer import CANPacker
from openpilot.selfdrive.car import apply_std_steer_angle_limits
from openpilot.selfdrive.car.wuling import wulingcan
from openpilot.selfdrive.car.wuling.values import DBC, CarControllerParams

LongCtrlState = car.CarControl.Actuators.LongControlState


class CarController:
  def __init__(self, dbc_name, CP, VM):
    self.CP = CP
    self.apply_angle_last = 0
    self.frame = 0
    self.steer_counter = 0
    self.hud_counter = 0
    self.params = CarControllerParams(self.CP)
    self.packer_pt = CANPacker(DBC[self.CP.carFingerprint]["pt"])

  def update(self, CC, CS, now_nanos):
    P = self.params
    can_sends = []
    actuators = CC.actuators
    hud_control = CC.hudControl
    hud_v_cruise = hud_control.setSpeed

    if CC.latActive:
      apply_angle = apply_std_steer_angle_limits(actuators.steeringAngleDeg, self.apply_angle_last, CS.out.vEgo, CarControllerParams)
    else:
      apply_angle = CS.out.steeringAngleDeg

    if CC.longActive:
      apply_gas = int(round(interp(actuators.accel, P.GAS_LOOKUP_BP, P.GAS_LOOKUP_V)))
      brake_value = int(round(interp(actuators.accel, P.BRAKE_LOOKUP_BP, P.BRAKE_LOOKUP_V)))
    else:
      apply_gas = 1696
      brake_value = 255

    self.apply_angle_last = apply_angle

    if (self.frame % P.STEER_STEP) == 0:
      lkas_enabled = CC.latActive
      acc_enabled = CC.longActive
      apply_stop = actuators.longControlState == LongCtrlState.stopping
      apply_start = actuators.longControlState == LongCtrlState.starting

      idx = self.steer_counter
      self.steer_counter = (self.steer_counter + 1) % 4

      can_sends.append(wulingcan.create_steering_control(self.packer_pt, apply_angle, idx, lkas_enabled))
      can_sends.append(wulingcan.create_brake_command(self.packer_pt, acc_enabled, apply_stop, idx, brake_value))
      can_sends.append(wulingcan.create_gas_command(self.packer_pt, idx, acc_enabled, apply_start, apply_gas))

    if (self.frame % P.HUD_STEP) == 0:
      set_speed = int(round(hud_v_cruise * CV.MS_TO_KPH))
      idx = self.hud_counter
      self.hud_counter = (self.hud_counter + 1) % 4
      cc_enabled = CC.enabled
      can_sends.append(wulingcan.create_acc_hud_control(self.packer_pt, idx, cc_enabled, set_speed))
      can_sends.append(wulingcan.create_lkas_hud_control(self.packer_pt, idx, cc_enabled))

    new_actuators = actuators.copy()
    new_actuators.steeringAngleDeg = apply_angle
    new_actuators.brake = brake_value
    new_actuators.gas = apply_gas

    self.frame += 1
    return new_actuators, can_sends
