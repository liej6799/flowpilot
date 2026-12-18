import runpy

import time
from flowpilot_compat.params import Params
params = Params()

from selfdrive.calibration.calibrationd import main

while True:
    controlsd_onroad = params.get_bool("IsOnroad")
    if controlsd_onroad:
        main()
        break
    time.sleep(.1)
