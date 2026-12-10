"""Tests for tools/hwcaps/ generator."""

from __future__ import annotations

import shutil
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "hwcaps"))
import gen  # noqa: E402
import model  # noqa: E402
import stm32_xml  # noqa: E402


class RealDefsAndXmlTest(unittest.TestCase):
    def test_real_defs_load_and_check_cleanly(self):
        self.assertEqual(gen.run(gen.DEFAULT_DEFS, gen.DEFAULT_VENDOR, ROOT, check=True), 0)

    def test_real_mcu_tables_match_expected_pins_and_afs(self):
        defs = model.load_hwcaps_defs(gen.DEFAULT_DEFS, gen.DEFAULT_VENDOR)
        by_name = {m["name"]: m for m in defs["mcus"]}
        self.assertEqual(set(by_name), {"esp32s3", "stm32f411ceux", "stm32h723vgtx"})

        s3 = by_name["esp32s3"]
        self.assertTrue(s3["gpio_matrix"])
        self.assertEqual(len(s3["pins"]), 45)
        s3_codes = {p["code"] for p in s3["pins"]}
        for missing in (22, 23, 24, 25):
            self.assertNotIn(missing, s3_codes)
        pools = {p["peripheral"]: p for p in s3["pools"]}
        self.assertEqual(pools["mcpwm"]["unit_count"], 6)
        self.assertEqual(pools["pcnt"]["unit_count"], 4)
        self.assertEqual(pools["ledc"]["unit_count"], 8)
        self.assertEqual(pools["ledc"]["freq_unit_count"], 4)
        self.assertEqual(pools["spi"]["first_unit"], 2)

        h7 = by_name["stm32h723vgtx"]
        self.assertFalse(h7["gpio_matrix"])
        self.assertEqual(len(h7["pins"]), 82)
        h7_pins = {p["name"]: p for p in h7["pins"]}
        self.assertEqual(h7_pins["PA8"]["code"], 0x08)
        self.assertEqual(h7_pins["PC2"]["code"], 0x22)
        self.assertEqual(h7_pins["PH1"]["code"], 0x71)
        pa8_afs = {(a["fn"], a["peripheral"], a["unit"], a["channel"], a["alt_func"]) for a in h7_pins["PA8"]["alt_funcs"]}
        self.assertIn(("motor_pwm", "timer", 1, 1, 1), pa8_afs)
        self.assertIn(("servo_pwm", "timer", 1, 1, 1), pa8_afs)
        self.assertIn(("encoder_a", "timer", 1, 1, 1), pa8_afs)
        self.assertIn(("encoder_b", "timer", 1, 1, 1), pa8_afs)
        # CH3 (PA10 TIM1_CH3) must not emit encoder functions.
        pa10_fns = {a["fn"] for a in h7_pins["PA10"]["alt_funcs"]}
        self.assertNotIn("encoder_a", pa10_fns)
        # TIM15 (PA2) is PWM-only, not an encoder timer.
        pa2_tim15 = [a for a in h7_pins["PA2"]["alt_funcs"] if a["peripheral"] == "timer" and a["unit"] == 15]
        self.assertTrue(pa2_tim15)
        self.assertEqual({a["fn"] for a in pa2_tim15}, {"motor_pwm", "servo_pwm"})
        # TIM23/TIM24 are encoder-capable on H723 (PF0/PF1 on ZG, or check PA/PB/PF if present; let's check any TIM23/24 on VGTx).
        tim23_afs = [a for p in h7["pins"] for a in p["alt_funcs"] if a["peripheral"] == "timer" and a["unit"] in (23, 24)]
        if tim23_afs:
            self.assertIn("encoder_a", {a["fn"] for a in tim23_afs})
        # I2C1 on PB8/PB9 AF4, SPI1 on PB3/PB4/PD7 AF5.
        self.assertIn({"fn": "i2c_scl", "peripheral": "i2c", "unit": 1, "channel": 0, "alt_func": 4}, h7_pins["PB8"]["alt_funcs"])
        self.assertIn({"fn": "i2c_sda", "peripheral": "i2c", "unit": 1, "channel": 0, "alt_func": 4}, h7_pins["PB9"]["alt_funcs"])
        self.assertIn({"fn": "spi_sclk", "peripheral": "spi", "unit": 1, "channel": 0, "alt_func": 5}, h7_pins["PB3"]["alt_funcs"])
        self.assertIn({"fn": "spi_miso", "peripheral": "spi", "unit": 1, "channel": 0, "alt_func": 5}, h7_pins["PB4"]["alt_funcs"])
        self.assertIn({"fn": "spi_mosi", "peripheral": "spi", "unit": 1, "channel": 0, "alt_func": 5}, h7_pins["PD7"]["alt_funcs"])

        f4 = by_name["stm32f411ceux"]
        self.assertEqual(len(f4["pins"]), 36)
        f4_pins = {p["name"]: p for p in f4["pins"]}
        pb8_tim10 = [a for a in f4_pins["PB8"]["alt_funcs"] if a["peripheral"] == "timer" and a["unit"] == 10]
        self.assertEqual({a["fn"] for a in pb8_tim10}, {"motor_pwm", "servo_pwm"})


class SyntheticXmlAndGenTest(unittest.TestCase):
    def test_synthetic_xml_and_check_orphan_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            defs = root / "hwcaps" / "defs"
            (defs / "mcus").mkdir(parents=True)
            vdir = root / "vendor"
            (vdir / "stm32_open_pin_data" / "mcu" / "IP").mkdir(parents=True)

            (defs / "registry.yaml").write_text(
                "mcu_kinds:\n  unknown: 0\n  stm32h723: 3\n"
                "board_ids:\n  unknown: 0\n"
                "link_transports:\n  none: 0\n",
                encoding="utf-8",
            )
            (defs / "mcus" / "demo_stm32.yaml").write_text(
                "name: demo_stm32\nkind: stm32h723\npart: DEMO1\n"
                "source: stm32_open_pin_data\nmcu_xml: mcu/DEMO1.xml\n"
                "cores: 1\nflash_kb: 512\nram_kb: 128\ngpio_matrix: false\n"
                "encoder_timers: [1]\n",
                encoding="utf-8",
            )
            (vdir / "stm32_open_pin_data" / "mcu" / "DEMO1.xml").write_text(
                '<Mcu xmlns="http://dummy.com">'
                '<IP Name="GPIO" Version="DEMO_gpio_v1_0"/>'
                '<Pin Name="VDD" Type="Power"/>'
                '<Pin Name="PA8" Type="I/O"><Signal Name="TIM1_CH1"/><Signal Name="TIM1_CH1N"/><Signal Name="LPUART1_TX"/></Pin>'
                '<Pin Name="PC14-OSC32_IN" Type="I/O"><Signal Name="GPIO"/></Pin>'
                "</Mcu>",
                encoding="utf-8",
            )
            (vdir / "stm32_open_pin_data" / "mcu" / "IP" / "GPIO-DEMO_gpio_v1_0_Modes.xml").write_text(
                '<IP xmlns="http://dummy.com">'
                '<GPIO_Pin Name="PA8">'
                '<PinSignal Name="TIM1_CH1"><SpecificParameter Name="GPIO_AF"><PossibleValue>GPIO_AF1_TIM1</PossibleValue></SpecificParameter></PinSignal>'
                '<PinSignal Name="TIM1_CH1N"><SpecificParameter Name="GPIO_AF"><PossibleValue>GPIO_AF1_TIM1</PossibleValue></SpecificParameter></PinSignal>'
                '<PinSignal Name="LPUART1_TX"><SpecificParameter Name="GPIO_AF"><PossibleValue>GPIO_AF3_LPUART1</PossibleValue></SpecificParameter></PinSignal>'
                "</GPIO_Pin>"
                '<GPIO_Pin Name="PC14-OSC32_IN"/>'
                "</IP>",
                encoding="utf-8",
            )

            out = root / "out"
            self.assertEqual(gen.run(defs, vdir, out, check=False), 0)
            self.assertEqual(gen.run(defs, vdir, out, check=True), 0)

            # Complementary CH1N and LPUART1 must be skipped; TIM1_CH1 produces 4 functions.
            pins = stm32_xml.parse_stm32_mcu(vdir, "mcu/DEMO1.xml", {1})
            self.assertEqual([p["name"] for p in pins], ["PA8", "PC14"])
            self.assertEqual(len(pins[0]["alt_funcs"]), 4)

            # Stale generated file fails --check.
            reg_hdr = out / "hwcaps/include/drivelink/hwcaps/gen/registry.hpp"
            reg_hdr.write_text("// stale\n", encoding="utf-8")
            self.assertEqual(gen.run(defs, vdir, out, check=True), 1)
            self.assertEqual(gen.run(defs, vdir, out, check=False), 0)

            # Orphan mcu_*.cpp fails --check and is removed on regenerate.
            orphan = out / "hwcaps/mcus/mcu_orphan.cpp"
            orphan.write_text("// orphan\n", encoding="utf-8")
            self.assertEqual(gen.run(defs, vdir, out, check=True), 1)
            self.assertEqual(gen.run(defs, vdir, out, check=False), 0)
            self.assertFalse(orphan.exists())

    def test_validation_rejects_bad_defs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            defs = root / "defs"
            shutil.copytree(gen.DEFAULT_DEFS, defs)
            # Duplicate value in registry fails.
            (defs / "registry.yaml").write_text(
                "mcu_kinds:\n  unknown: 0\n  a: 1\n  b: 1\n"
                "board_ids:\n  unknown: 0\nlink_transports:\n  none: 0\n",
                encoding="utf-8",
            )
            with self.assertRaises(model.SpecError):
                model.load_hwcaps_defs(defs, gen.DEFAULT_VENDOR)


if __name__ == "__main__":
    unittest.main()
