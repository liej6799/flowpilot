#define WULING_WHEEL_DATA   0x348
#define WULING_STEER_DATA   0x1e5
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
  {.msg = {{WULING_ENGINE_DATA, 0, 8, .frequency = 10U}, { 0 }, { 0 }}},
  {.msg = {{WULING_GAS_DATA, 0, 8, .frequency = 10U}, { 0 }, { 0 }}},
};

static void wuling_rx_hook(const CANPacket_t *to_push) {
  if ((int)GET_BUS(to_push) == WULING_BUS_MAIN) {
    int addr = GET_ADDR(to_push);

    if (addr == WULING_WHEEL_DATA) {
      int speed = (GET_BYTE(to_push, 0) << 8) | GET_BYTE(to_push, 1);
      vehicle_moving = speed > 10; // moving when speed > 0.1 kph
    }

    if (addr == WULING_STEER_DATA) {
      int torque_driver_new = GET_BYTE(to_push, 6);
      update_sample(&torque_driver, torque_driver_new);
    }

    if (addr == WULING_ENGINE_DATA) {
      brake_pressed = GET_BIT(to_push, 40U) != 0U;
    }

    if (addr == WULING_GAS_DATA) {
      gas_pressed = GET_BYTE(to_push, 6) != 0U;
    }

    generic_rx_checks((addr == WULING_STEERING_LKAS));
  }

  controls_allowed = true;
}

static bool wuling_tx_hook(const CANPacket_t *to_send) {
  UNUSED(to_send);
  controls_allowed = true;
  return true;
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
  controls_allowed = true;
  return BUILD_SAFETY_CFG(wuling_rx_checks, WULING_TX_MSGS);
}

const safety_hooks wuling_hooks = {
  .init = wuling_init,
  .rx = wuling_rx_hook,
  .tx = wuling_tx_hook,
  .tx_lin = nooutput_tx_lin_hook,
  .fwd = wuling_fwd_hook,
};
