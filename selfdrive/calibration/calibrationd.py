#!/usr/bin/env python3
"""Android entry point for the shared calibration service."""

import numpy as np

from common.transformations.orientation import rot_from_euler
from selfdrive.locationd.calibrationd import Calibrator as LegacyCalibrator
from selfdrive.locationd.calibrationd import HEIGHT_INIT, calibrationd_thread


class Calibrator(LegacyCalibrator):
  def __init__(self):
    super().__init__(param_put=True)

  def get_extrinsic_matrix(self):
    rotation = rot_from_euler(self.get_smooth_rpy())
    translation = [[0.0, np.mean(self.height) - HEIGHT_INIT[0], 0.0]]
    return np.vstack([rotation, translation]).T


def main(sm=None, pm=None):
  calibrationd_thread(sm, pm, allow_ui_reset=True)


if __name__ == "__main__":
  main()
