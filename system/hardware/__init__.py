import os
from typing import cast

from openpilot.system.hardware.base import HardwareBase

TICI = os.path.isfile('/TICI')
AGNOS = os.path.isfile('/AGNOS')
EON = os.path.isfile('/EON')
PC = not (EON or TICI)


if TICI:
  from openpilot.system.hardware.tici.hardware import Tici
  HARDWARE = cast(HardwareBase, Tici())
elif EON:
  from openpilot.system.hardware.eon.hardware import Android
  HARDWARE = cast(HardwareBase, Android())
else:
  from openpilot.system.hardware.pc.hardware import Pc
  HARDWARE = cast(HardwareBase, Pc())
