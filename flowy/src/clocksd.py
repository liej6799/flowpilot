import time

import cereal.messaging as messaging
from common.params import Params
from common.realtime import Ratekeeper


def main():
    params = Params()
    clock = Ratekeeper(1, print_delay_threshold=None)
    publisher = messaging.PubMaster(['clocks'])

    while True:
        if params.get_bool('IsOnroad'):
            message = messaging.new_message('clocks')
            message.clocks.bootTimeNanos = time.clock_gettime_ns(time.CLOCK_BOOTTIME)
            message.clocks.monotonicNanos = time.monotonic_ns()
            message.clocks.monotonicRawNanos = time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW)
            message.clocks.wallTimeNanos = time.time_ns()
            publisher.send('clocks', message)
        clock.keep_time()


if __name__ == '__main__':
    main()
