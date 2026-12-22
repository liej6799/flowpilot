import os
import runpy


# DBC lookup requires this
os.environ["BASEDIR"] = "./"

import system.version
import openpilot.system.version
system.version.get_short_branch = lambda *args, **kwargs: "Release"
openpilot.system.version.get_short_branch = lambda *args, **kwargs: "Release"

import time
from openpilot.common.params import Params
params = Params()

from selfdrive.controls.controlsd import main

while True:
    controlsd_onroad = params.get_bool("IsOnroad")
    if controlsd_onroad:
        main()
        break
    time.sleep(.1)
