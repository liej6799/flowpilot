"""Offline replay of both LegacyPilot service loops with in-memory IPC and Params."""
import json
import logging
import math
import sys
from types import ModuleType

import numpy as np
from cereal import car, log
import rednose.helpers

rednose.helpers.__path__.insert(0, sys.argv[1])


def stub(name, **values):
  module = ModuleType(name)
  vars(module).update(values)
  sys.modules[name] = module
  return module


# Use the real cereal SubMaster for rates, freshness and validity, without sockets.
socket_names = ('Context Poller SubSocket PubSocket SocketEventHandle toggle_fake_events set_fake_prefix '
                'get_fake_prefix delete_fake_prefix wait_for_one_event MultiplePublishersError MessagingError')
stub('cereal.messaging.messaging_pyx', **dict.fromkeys(socket_names.split(), object))
from cereal import messaging


class EndReplay(Exception):
  pass


class Replay(messaging.SubMaster):
  def __init__(self, topics, poll):
    super().__init__(topics, poll=poll, addr=None)
    assert poll == ['liveLocationKalman']
    self.frame = 0

  def update(self):
    if self.frame == 1200:
      raise EndReplay
    frame = self.frame + 1
    t = frame * 0.05
    events = {name: messaging.new_message(name) for name in self.data}
    for event in events.values():
      event.logMonoTime = int(t * 1e9)
    state = events['carState'].carState
    state.vEgo = 0. if self.frame < 20 else 20.
    state.steeringAngleDeg = 3 * math.sin(t)
    events['liveLocationKalman'].valid = frame != 500
    loc = events['liveLocationKalman'].liveLocationKalman
    loc.sensorsOK = loc.posenetOK = True
    loc.angularVelocityCalibrated.valid = True
    loc.angularVelocityCalibrated.value = [0., 0., -0.025 * math.sin(t)]
    loc.angularVelocityCalibrated.std = [0.01] * 3
    loc.orientationNED.value = [0.01, 0., 0.]
    loc.orientationNED.std = [0.005] * 3
    if 'carControl' in self.data:
      cc = events['carControl'].carControl
      cc.latActive = True
      cc.actuatorsOutput.steer = 0.3 * math.sin(t)
      state.steeringPressed = 300 <= self.frame < 400

    self.update_msgs(t, list(events.values()))


outputs = {}


class Publisher:
  def __init__(self, topics):
    self.topic, = topics
    outputs[self.topic] = []

  def send(self, topic, msg):
    assert self.topic == topic == msg.which()
    outputs[topic].append(log.Event.from_bytes(msg.to_bytes()))


class Store(dict):
  def get(self, key, block=False):
    return super().get(key)


store = Store()
health = messaging.SubMaster(['liveParameters', 'liveTorqueParameters', 'liveLocationKalman'], addr=None)
messaging.SubMaster = Replay
messaging.PubMaster = Publisher
stub('openpilot.common.params', Params=lambda: store, put_nonblocking=store.__setitem__)
stub('openpilot.common.realtime', config_realtime_process=lambda *_: None, DT_MDL=0.05)
stub('openpilot.system.swaglog', cloudlog=logging.getLogger('replay'))

from openpilot.selfdrive.locationd import paramsd, torqued

cp = car.CarParams.new_message(carName='hyundai', carFingerprint='replay', mass=1600., rotationalInertia=2700.,
                               wheelbase=2.8, centerToFront=1.2, tireStiffnessFront=90000., tireStiffnessRear=95000.,
                               steerRatio=15., steerActuatorDelay=0.1)
cp.lateralTuning.init('torque')
cp.lateralTuning.torque.latAccelFactor = 2.5
cp.lateralTuning.torque.friction = 0.1
store['CarParams'] = cp.to_bytes()
store['LiveParameters'] = json.dumps({'carFingerprint': 'other', 'steerRatio': 19.})
for service in (paramsd, torqued):
  try:
    service.main()
  except EndReplay:
    pass

lp = outputs['liveParameters']
lt = outputs['liveTorqueParameters']
assert len(lp) == 1200 and len(lt) == 240
assert not lp[499].valid and not lt[99].valid
assert lp[0].liveParameters.steerRatio == 15.
assert lp[-1].valid and lp[-1].liveParameters.valid
assert 0 < lp[-1].liveParameters.roll < 0.02
assert json.loads(store['LiveParameters'])['carFingerprint'] == 'replay'
assert lt[-1].liveTorqueParameters.useParams and not lt[-1].liveTorqueParameters.liveValid
assert lt[61].liveTorqueParameters.totalBucketPoints == lt[78].liveTorqueParameters.totalBucketPoints
for i in range(20):
  batch = [lp[600+i], messaging.new_message('liveLocationKalman')]
  if i % 5 == 0:
    batch.append(lt[120+i//5])
  health.update_msgs(30 + i*0.05, batch)
assert health.all_checks()
health.update_msgs(31., [lp[499]])
assert not health.all_checks(['liveParameters'])
health.update_msgs(34., [])
assert not health.all_alive(['liveTorqueParameters'])
store['CarParamsPrevRoute'] = store['CarParams']
est = torqued.TorqueEstimator(cp)
assert len(est.filtered_points) == lt[-1].liveTorqueParameters.totalBucketPoints > 0
np.random.seed(1)
est.reset()
for lower, upper in torqued.STEER_BUCKET_BOUNDS:
  for x in np.linspace(lower, upper, 550, endpoint=False):
    est.filtered_points.add_point(x, 2.5*x + np.random.normal(0., 0.03))
fit = est.get_msg().liveTorqueParameters
assert fit.liveValid and abs(fit.latAccelFactorRaw - 2.5) < 0.1
cp.carName = 'other'
cp.carFingerprint = 'different'
other = torqued.TorqueEstimator(cp)
assert not other.use_params and len(other.filtered_points) == 0
print('Passed: 1200 parameter and 240 torque messages, invalid inputs, override, cache, fit and vehicle eligibility')
