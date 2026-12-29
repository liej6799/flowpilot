#define WULING_WHEEL_DATA   0x348
#define WULING_STEER_DATA   0x1e5
#define WULING_STEER_BTN    0x1e1
#define WULING_ENGINE_DATA  0xc9
#define WULING_GAS_DATA     0x191

// Messages from Camera
#define WULING_STEERING_LKAS 0x225 // STEER
#define WULING_BRAKE_DATA    0x260 // BRAKE
#define WULING_ACC_DATA      0x263 // ACC
#define WULING_TEST_DATA_1   0x370 // LKAS HUD 1
#define WULING_TEST_DATA_2   0x373 // LKAS HUD 2

// CAN bus numbers
#define WULING_BUS_MAIN  0
#define WULING_BUS_RADAR 1
#define WULING_BUS_CAM   2

// Steering wheel ACC buttons (STEER_BTN 0x1e1, ACC_BTN_1 bits 0..5)
enum {
  WULING_BTN_UNPRESS = 0,
  WULING_BTN_SET     = 4,
  WULING_BTN_RESUME  = 8,
  WULING_BTN_CANCEL  = 32,
};

// 50 Hz steering angle limits matching CarControllerParams (1/16 deg per CAN LSB)
const SteeringLimits WULING_STEERING_LIMITS = {
  .angle_deg_to_can = 16.0,
  .angle_rate_up_lookup = {
    {0., 5., 15.},
    {10., 1.6, .3}
  },
  .angle_rate_down_lookup = {
    {0., 5., 15.},
    {10., 7.0, .8}
  },
};

const LongitudinalLimits WULING_LONG_LIMITS = {
  .max_gas = 1954,
  .min_gas = 1696,
  .inactive_gas = 1696,
  .max_brake = 500,
};

const CanMsg WULING_TX_MSGS[] = {
  {WULING_STEERING_LKAS, 0, 8},
  {WULING_BRAKE_DATA, 0, 8},
  {WULING_ACC_DATA, 0, 8},
  {WULING_TEST_DATA_1, 0, 8},
  {WULING_TEST_DATA_2, 0, 8},
};

RxCheck wuling_rx_checks[] = {
  {.msg = {{WULING_WHEEL_DATA, 0, 6, .frequency = 10U}, { 0 }, { 0 }}},
  {.msg = {{WULING_STEER_DATA, 0, 8, .frequency = 10U}, { 0 }, { 0 }}},
  {.msg = {{WULING_STEER_BTN, 0, 8, .frequency = 10U}, { 0 }, { 0 }}},
  {.msg = {{WULING_ENGINE_DATA, 0, 8, .frequency = 10U}, { 0 }, { 0 }}},
  {.msg = {{WULING_GAS_DATA, 0, 8, .frequency = 10U}, { 0 }, { 0 }}},
};

static void wuling_rx_hook(const CANPacket_t *to_push) {
  if ((int)GET_BUS(to_push) == WULING_BUS_MAIN) {
    int addr = GET_ADDR(to_push);

    if (addr == WULING_WHEEL_DATA) {
      int speed = (GET_BYTE(to_push, 0) << 8) | GET_BYTE(to_push, 1);
      vehicle_moving = speed > 10; // moving when speed > 0.1 kph
      // FLWheelSpd: 0.0311 kph/LSB * HUD_MULTIPLIER(0.685) / 3.6 -> m/s
      UPDATE_VEHICLE_SPEED(speed * 0.0311 * 0.685 / 3.6);
    }

    if (addr == WULING_STEER_DATA) {
      // SteeringWheelAngle: 15|16@0- (0.0625 deg/LSB) in bytes 1..2, same sign & scale as STEER_ANGLE_CMD
      int angle_meas_new = to_signed((GET_BYTE(to_push, 1) << 8) | GET_BYTE(to_push, 2), 16);
      update_sample(&angle_meas, angle_meas_new);

      int torque_driver_new = to_signed(GET_BYTE(to_push, 6), 8);
      update_sample(&torque_driver, torque_driver_new);
    }

    if (addr == WULING_STEER_BTN) {
      // ACC_BTN_1: bits 0..5 of byte 0 (bits 6..7 are COUNTER_1)
      int button = GET_BYTE(to_push, 0) & 0x3FU;

      // Enter controls on falling edge of SET or RESUME (matching CarInterfaceBase.create_common_events)
      bool set = (button != WULING_BTN_SET) && (cruise_button_prev == WULING_BTN_SET);
      bool res = (button != WULING_BTN_RESUME) && (cruise_button_prev == WULING_BTN_RESUME);
      if (set || res) {
        controls_allowed = true;
      }

      // Exit controls immediately on CANCEL press
      if (button == WULING_BTN_CANCEL) {
        controls_allowed = false;
      }

      cruise_button_prev = button;
    }

    if (addr == WULING_ENGINE_DATA) {
      brake_pressed = GET_BIT(to_push, 40U) != 0U;
    }

    if (addr == WULING_GAS_DATA) {
      gas_pressed = GET_BYTE(to_push, 6) != 0U;
    }

    generic_rx_checks((addr == WULING_STEERING_LKAS));
  }
}

static bool wuling_tx_hook(const CANPacket_t *to_send) {
  bool tx = true;
  int addr = GET_ADDR(to_send);

  // STEER ANGLE: safety check (0x225 STEERING_LKA)
  if (addr == WULING_STEERING_LKAS) {
    // STEER_ANGLE_CMD: 38|15@0- (0.0625 deg/LSB), STEER_LOCK: bit 39 (byte 4 bit 7)
    int desired_angle = to_signed(((GET_BYTE(to_send, 4) & 0x7FU) << 8) | GET_BYTE(to_send, 5), 15);
    bool lka_active = ((GET_BYTE(to_send, 4) >> 7) & 1U) != 0U;

    if (!lka_active) {
      // NEVER block an inactive/unlock (STEER_LOCK=0, ACTIVE_2=0) frame due to USB/angle lag,
      // otherwise EPS can miss the unlock frame and cp_loopback times out ("CAN Bus Disconnected").
      if (GET_BYTE(to_send, 2) != 0U) {
        tx = false;
      } else {
        desired_angle_last = desired_angle;
      }
    } else {
      bool alka_enabled = (alternative_experience & ALT_EXP_ALKA) != 0U;
      if (!controls_allowed && !alka_enabled) {
        tx = false;
      } else if (steer_angle_cmd_checks(desired_angle, true, WULING_STEERING_LIMITS)) {
        tx = false;
      } else {
        // valid engaged angle command
      }
    }
  }

  // BRAKE: 12-bit signed deceleration command in bytes 0..1 (matches GM EBCMFrictionBrakeCmd)
  if (addr == WULING_BRAKE_DATA) {
    int brake = ((GET_BYTE(to_send, 0) & 0xFU) << 8) | GET_BYTE(to_send, 1);
    brake = (0x1000 - brake) & 0xFFF;
    bool brake_enable = GET_BYTE(to_send, 3) != 0U;
    bool upper_bits_invalid = (GET_BYTE(to_send, 0) & 0x30U) != 0U;
    if (longitudinal_brake_checks(brake, WULING_LONG_LIMITS) || (!get_longitudinal_allowed() && brake_enable) || upper_bits_invalid) {
      tx = false;
    }
  }

  // GAS: enforce throttle bounds and inactive state when disengaged (0x263 AccStatus)
  if (addr == WULING_ACC_DATA) {
    int gas = ((GET_BYTE(to_send, 5) & 0x07U) << 8) | GET_BYTE(to_send, 6);
    if (longitudinal_gas_checks(gas, WULING_LONG_LIMITS)) {
      tx = false;
    }
    bool acc_flags = ((GET_BYTE(to_send, 2) & 0x3FU) != 0U) ||
                     ((GET_BYTE(to_send, 4) & 0x3FU) != 0U) ||
                     (((GET_BYTE(to_send, 4) >> 6) & 0x3U) != 0U);
    if (!get_longitudinal_allowed() && acc_flags) {
      tx = false;
    }
  }

  return tx;
}

static int wuling_fwd_hook(int bus, int addr) {
  int bus_fwd = -1;

  if (bus == WULING_BUS_MAIN) {
    bus_fwd = WULING_BUS_CAM;
  } else if (bus == WULING_BUS_CAM) {
    bool block = (addr == WULING_STEERING_LKAS) ||
                 (addr == WULING_BRAKE_DATA) ||
                 (addr == WULING_ACC_DATA) ||
                 (addr == WULING_TEST_DATA_1) ||
                 (addr == WULING_TEST_DATA_2);
    if (!block) {
      bus_fwd = WULING_BUS_MAIN;
    }
  } else {
    // don't fwd
  }

  return bus_fwd;
}

static safety_config wuling_init(uint16_t param) {
  UNUSED(param);
  return BUILD_SAFETY_CFG(wuling_rx_checks, WULING_TX_MSGS);
}

const safety_hooks wuling_hooks = {
  .init = wuling_init,
  .rx = wuling_rx_hook,
  .tx = wuling_tx_hook,
  .tx_lin = nooutput_tx_lin_hook,
  .fwd = wuling_fwd_hook,
};
