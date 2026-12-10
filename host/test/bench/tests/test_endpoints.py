import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from bench import as_endpoint, find_port, is_serial, is_vdev


class EndpointsTest(unittest.TestCase):
    def test_normalize_and_classify(self):
        self.assertEqual(as_endpoint('COM3'), 'serial://COM3')
        self.assertEqual(as_endpoint('/dev/ttyUSB0'), 'serial:///dev/ttyUSB0')
        for endpoint in ('serial://COM3', 'tcp://localhost:1234'):
            self.assertEqual(as_endpoint(endpoint), endpoint)
        self.assertTrue(is_serial(as_endpoint('COM3')))
        self.assertFalse(is_serial('tcp://localhost:1234'))
        self.assertTrue(is_vdev({'firmware_version': '0.3.2-vdev'}))
        self.assertFalse(is_vdev({'firmware_version': '0.3.2'}))

    def test_find_port_by_usb_serial(self):
        ports = [SimpleNamespace(device='COM1', serial_number=None),
                 SimpleNamespace(device='COM3', serial_number='chip')]
        list_ports = SimpleNamespace(comports=lambda: ports)
        with patch.dict(sys.modules, {'serial.tools.list_ports': list_ports}):
            self.assertEqual(find_port('chip'), 'COM3')
            self.assertIsNone(find_port('missing'))
            ports.append(SimpleNamespace(device='COM4', serial_number='chip'))
            with self.assertRaisesRegex(AssertionError, 'multiple ports'):
                find_port('chip')
