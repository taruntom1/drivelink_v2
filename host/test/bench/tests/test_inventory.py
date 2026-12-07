"""Tests for bench.inventory."""
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from bench.inventory import PortSpec, load_inventory

ROOT = Path(__file__).resolve().parents[4]
EXAMPLE_TOML = ROOT / 'docs' / 'bench.example.toml'


class InventoryTest(unittest.TestCase):
    def write_toml(self, text: str) -> Path:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        path = Path(folder.name) / 'bench.local.toml'
        path.write_text(text, encoding='utf-8')
        return path

    def test_example_toml_parses_and_validates(self):
        inv = load_inventory(EXAMPLE_TOML)
        self.assertEqual(inv.name, 'desk-1')
        self.assertEqual(inv.main.device_id, '02444c010203')
        self.assertEqual(inv.main.protocol.usb_serial, '5A7B000001')
        self.assertEqual(inv.main.console.role, 'main-console')
        self.assertEqual(inv.aux.images, ('aux-spi', 'aux-i2c'))
        self.assertEqual(inv.harness.revision, 'v1')
        self.assertEqual(inv.pin_for('pwm'), 39)
        self.assertEqual(inv.missing_tags(('bare', 'console', 'fixture')), ['fixture'])
        self.assertEqual(inv.missing_drive_roles(('pwm', 'dir', 'enc_a')), ['enc_a'])
        self.assertFalse(inv.is_powered())
        self.assertEqual(len(inv.sha256), 64)

    def test_port_resolution_via_usb_serial_and_fallback(self):
        spec = PortSpec(role='main', usb_serial='5A7B')
        with mock.patch('bench.inventory.find_port', return_value='COM3') as mocked:
            self.assertEqual(spec.resolve(), 'COM3')
        mocked.assert_called_once_with('5A7B')

        with mock.patch('bench.inventory.find_port', return_value=None):
            with self.assertRaisesRegex(RuntimeError, 'not found'):
                spec.resolve()

        explicit = PortSpec(role='main', port='COM9')
        self.assertEqual(explicit.resolve(), 'COM9')

    def test_invalid_schemas_raise_value_error(self):
        base = EXAMPLE_TOML.read_text(encoding='utf-8')
        cases = (
            ('bad device_id', base.replace('device_id = "02444c010203"', 'device_id = "bad"')),
            ('non-bool driver_supply', base.replace('driver_supply = false', 'driver_supply = "false"')),
            ('unknown tag', base.replace('tags = ["bare", "console", "aux-pair"]', 'tags = ["bare", "laser"]')),
            ('duplicate role pin', base.replace('servo = 41', 'servo = 39')),
            ('missing protocol source', base.replace('{ usb_serial = "5A7B000001", role = "main" }', '{ role = "main" }')),
            ('invalid gpio', base.replace('pwm = 39', 'pwm = 99')),
        )
        for label, text in cases:
            with self.subTest(label):
                path = self.write_toml(text)
                with self.assertRaises(ValueError):
                    load_inventory(path)


if __name__ == '__main__':
    unittest.main()
