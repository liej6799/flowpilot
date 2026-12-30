from cereal import car
from openpilot.common.conversions import Conversions as CV
from openpilot.common.numpy_fast import clip, interp
from opendbc.can.packer import CANPacker
from openpilot.selfdrive.car import apply_std_steer_angle_limits
from openpilot.selfdrive.car.wuling import wulingcan
from openpilot.selfdrive.car.wuling.values import DBC, CarControllerParams

LongCtrlState = car.CarControl.Actuators.LongControlState


class CarController:
  def __init__(self, dbc_name, CP, VM):
    self.CP = CP
    self.apply_angle_last = 0.
    self.apply_gas_norm = 0.
    self.apply_brake_norm = 0.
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

    # Compute and send steering + longitudinal commands at 50 Hz (STEER_STEP = 2),
    # matching stock 50 Hz angle-steering cars (e.g. Tesla) so rate limits match Panda checks 1:1.
    if (self.frame % P.STEER_STEP) == 0:
      lkas_enabled = CC.latActive
      acc_enabled = CC.longActive
      apply_stop = actuators.longControlState == LongCtrlState.stopping

      if lkas_enabled:
        # Smoothly yield angle target toward measured wheel angle when driver applies torque
        # (similar to Nissan ProPilot / Toyota LTA), then enforce rate limits last so every frame
        # is guaranteed to pass Panda safety_wuling.h rate checks.
        driver_yield = clip(
          (abs(CS.out.steeringTorque) - P.STEER_DRIVER_TORQUE_START) /
          (P.STEER_DRIVER_TORQUE_FULL - P.STEER_DRIVER_TORQUE_START),
          0., 1.
        )
        allowed_delta = P.MAX_ANGLE_DELTA * (1. - driver_yield)
        target_angle = clip(actuators.steeringAngleDeg,
                            CS.out.steeringAngleDeg - allowed_delta,
                            CS.out.steeringAngleDeg + allowed_delta)
        apply_angle = apply_std_steer_angle_limits(target_angle, self.apply_angle_last, CS.out.vEgo, CarControllerParams)
      else:
        apply_angle = CS.out.steeringAngleDeg

      self.apply_angle_last = apply_angle

      if not acc_enabled:
        apply_gas = P.INACTIVE_REGEN
        apply_brake = 0
      else:
        accel = clip(actuators.accel, P.ACCEL_MIN, P.ACCEL_MAX)
        apply_gas = int(round(interp(accel, P.GAS_LOOKUP_BP, P.GAS_LOOKUP_V)))
        apply_brake = int(round(interp(accel, P.BRAKE_LOOKUP_BP, P.BRAKE_LOOKUP_V)))
        if apply_stop:
          apply_gas = P.INACTIVE_REGEN

      brake_active = apply_brake > 0
      self.apply_gas_norm = clip((apply_gas - P.MAX_ACC_REGEN) / float(P.MAX_GAS - P.MAX_ACC_REGEN), 0., 1.) if acc_enabled else 0.
      self.apply_brake_norm = clip(apply_brake / float(P.MAX_BRAKE), 0., 1.) if brake_active else 0.

      idx = self.steer_counter
      self.steer_counter = (self.steer_counter + 1) % 4

      can_sends.append(wulingcan.create_steering_control(self.packer_pt, apply_angle, idx, lkas_enabled))
      can_sends.append(wulingcan.create_brake_command(self.packer_pt, apply_brake, idx))
      can_sends.append(wulingcan.create_gas_command(self.packer_pt, idx, acc_enabled, brake_active, apply_gas))

    if (self.frame % P.HUD_STEP) == 0:
      set_speed = int(round(hud_v_cruise * CV.MS_TO_KPH))
      idx = self.hud_counter
      self.hud_counter = (self.hud_counter + 1) % 4
      cc_enabled = CC.enabled
      can_sends.append(wulingcan.create_acc_hud_control(self.packer_pt, idx, cc_enabled, set_speed, self.CP.carFingerprint))
      can_sends.append(wulingcan.create_lkas_hud_control(self.packer_pt, idx, cc_enabled, self.CP.carFingerprint))

    new_actuators = actuators.copy()
    new_actuators.steeringAngleDeg = self.apply_angle_last
    new_actuators.brake = self.apply_brake_norm
    new_actuators.gas = self.apply_gas_norm

    self.frame += 1
    return new_actuators, can_sends
