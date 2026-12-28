"""Utilities for reading real time clocks and keeping soft real time constraints."""
import gc
import os
import time
from collections import deque
from typing import Optional, List, Union

from setproctitle import getproctitle

from openpilot.system.hardware import PC, TICI


# time step for each process
DT_CTRL = 0.01  # controlsd
DT_MDL = 0.05  # model
DT_TRML = 0.5  # thermald and manager
if TICI:
  DT_DMON = 0.05
else:
  DT_DMON = 0.1


class Priority:
  # CORE 2
  # - modeld = 55
  # - camerad = 54
  CTRL_LOW = 51 # plannerd & radard

  # CORE 3
  # - boardd = 55
  CTRL_HIGH = 53


ANDROID = "ANDROID_DATA" in os.environ


def _detect_android_core_clusters():
  if not ANDROID:
    return [], []
  freqs = {}
  ncpus = os.cpu_count() or 0
  for i in range(ncpus):
    try:
      with open(f"/sys/devices/system/cpu/cpu{i}/cpufreq/cpuinfo_max_freq") as f:
        val = int(f.read().strip())
      if val > 0:
        freqs[i] = val
    except OSError:
      pass
  if not freqs:
    return [], []
  min_f = min(freqs.values())
  max_f = max(freqs.values())
  if max_f <= min_f:
    return [], []
  big = [c for c, f in freqs.items() if f > min_f]
  little = [c for c, f in freqs.items() if f == min_f]
  return big, little


ANDROID_BIG_CORES, ANDROID_LITTLE_CORES = _detect_android_core_clusters()


def set_realtime_priority(level: int) -> None:
  if not PC:
    os.sched_setscheduler(0, os.SCHED_FIFO, os.sched_param(level))  # pylint: disable=no-member
  elif ANDROID:
    try:
      os.nice(-10)
    except OSError:
      pass


def set_core_affinity(cores: List[int]) -> None:
  if not PC:
    os.sched_setaffinity(0, cores)  # pylint: disable=no-member
  elif ANDROID and cores:
    try:
      os.sched_setaffinity(0, cores)  # pylint: disable=no-member
    except OSError:
      pass


def set_android_background_affinity() -> None:
  if not ANDROID:
    return
  if ANDROID_LITTLE_CORES:
    try:
      os.sched_setaffinity(0, ANDROID_LITTLE_CORES)  # pylint: disable=no-member
    except OSError:
      pass
  try:
    os.nice(10)
  except OSError:
    pass


def config_realtime_process(cores: Union[int, List[int]], priority: int) -> None:
  gc.disable()
  if ANDROID:
    if priority < 50:
      set_android_background_affinity()
    else:
      set_realtime_priority(priority)
      if ANDROID_BIG_CORES:
        set_core_affinity(ANDROID_BIG_CORES)
  else:
    set_realtime_priority(priority)
    c = cores if isinstance(cores, list) else [cores, ]
    set_core_affinity(c)


class Ratekeeper:
  def __init__(self, rate: float, print_delay_threshold: Optional[float] = 0.0) -> None:
    """Rate in Hz for ratekeeping. print_delay_threshold must be nonnegative."""
    self._interval = 1. / rate
    self._next_frame_time = time.monotonic() + self._interval
    self._print_delay_threshold = print_delay_threshold
    self._frame = 0
    self._remaining = 0.0
    self._process_name = getproctitle()
    self._dts = deque([self._interval], maxlen=100)
    self._last_monitor_time = time.monotonic()

  @property
  def frame(self) -> int:
    return self._frame

  @property
  def remaining(self) -> float:
    return self._remaining

  @property
  def lagging(self) -> bool:
    avg_dt = sum(self._dts) / len(self._dts)
    factor = 0.75 if "ANDROID_DATA" in os.environ else 0.9
    expected_dt = self._interval * (1 / factor)
    return avg_dt > expected_dt

  # Maintain loop rate by calling this at the end of each loop
  def keep_time(self) -> bool:
    lagged = self.monitor_time()
    if self._remaining > 0:
      time.sleep(self._remaining)
    return lagged

  # this only monitor the cumulative lag, but does not enforce a rate
  def monitor_time(self) -> bool:
    prev = self._last_monitor_time
    self._last_monitor_time = time.monotonic()
    self._dts.append(self._last_monitor_time - prev)

    lagged = False
    remaining = self._next_frame_time - time.monotonic()
    self._next_frame_time += self._interval
    if self._print_delay_threshold is not None and remaining < -self._print_delay_threshold:
      print(f"{self._process_name} lagging by {-remaining * 1000:.2f} ms")
      lagged = True
    self._frame += 1
    self._remaining = remaining
    return lagged
