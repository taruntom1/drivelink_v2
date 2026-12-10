import unittest
from unittest.mock import Mock

from bench import wait_until


class WaitTest(unittest.TestCase):
    def test_returns_the_value(self):
        predicate = Mock(side_effect=[None, {'ready': True}])
        self.assertEqual(wait_until(predicate, 'ready', interval=0), {'ready': True})
        self.assertEqual(predicate.call_count, 2)

    def test_timeout_reports_label(self):
        with self.assertRaises(AssertionError) as raised:
            wait_until(lambda: False, 'link ready', timeout=0)
        self.assertEqual(raised.exception.args[0], ('timed out waiting for', 'link ready'))
