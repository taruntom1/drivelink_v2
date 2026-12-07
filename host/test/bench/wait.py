"""Bounded polling for a state or value observed on the device."""
import time


def wait_until(predicate, what, timeout=5.0, interval=.05):
    deadline = time.monotonic() + timeout
    while True:
        value = predicate()
        if value:
            return value
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError(('timed out waiting for', what))
        time.sleep(min(interval, remaining))
