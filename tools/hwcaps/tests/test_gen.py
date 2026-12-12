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
        self.assertEqual(pools["spi"]["unit_cs_limits"], [6, 3])
        mcu_src = (ROOT / "hwcaps" / "mcus" / "mcu_esp32s3.cpp").read_text(encoding="utf-8")
        self.assertIn("kPoolCs_spi{6U, 3U}", mcu_src)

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
            (defs / "boards").mkdir()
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

            # Orphan board sources and docs are owned too.
            for rel in ("hwcaps/boards/board_orphan.cpp", "docs/boards/orphan.md"):
                orphan = out / rel
                orphan.parent.mkdir(parents=True, exist_ok=True)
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


S3_MODULE_PINS = set(range(0, 49)) - {19, 20, 22, 23, 24, 25, 43, 44} - set(range(26, 38))
AUX_MODULE_PINS = {0, 1, 2, 3, 6, 7, 8, 9, 17, 18, 21, 39, 40, 41, 42, 45, 46, 47}


def _module_pins(board, mcu):
    blocked = {o["code"] for o in board["overlays"] if o["flags"] & (model.PIN_FLAGS["reserved"] | model.PIN_FLAGS["link_only"])}
    return {p["code"] for p in mcu["pins"]} - blocked


class BoardsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.types = model.load_protocol_types(model.DEFAULT_PROTOCOL_DEFS)

    def setUp(self):
        self.defs = model.load_hwcaps_defs(gen.DEFAULT_DEFS, gen.DEFAULT_VENDOR)
        self.mcus = {m["name"]: m for m in self.defs["mcus"]}
        self.boards = {b["name"]: b for b in self.defs["boards"]}

    def test_real_boards(self):
        self.assertEqual(
            list(self.boards),
            ["esp32s3_devkit", "esp32s3_aux_devkit_spi", "esp32s3_aux_devkit_i2c", "weact_mini_stm32h723"],
        )
        s3 = self.boards["esp32s3_devkit"]
        self.assertEqual(_module_pins(s3, self.mcus["esp32s3"]), S3_MODULE_PINS)
        self.assertEqual((s3["link_transport"], s3["link_tx"], s3["link_rx"]), ("uart", 43, 44))
        for name in ("esp32s3_aux_devkit_spi", "esp32s3_aux_devkit_i2c"):
            self.assertEqual(_module_pins(self.boards[name], self.mcus["esp32s3"]), AUX_MODULE_PINS)
        weact = self.boards["weact_mini_stm32h723"]
        self.assertEqual(len(_module_pins(weact, self.mcus["stm32h723vgtx"])), 62)
        self.assertEqual(weact["led_pin"], 0x43)
        self.assertEqual(len({b["hash"] for b in self.boards.values()}), 4)

    def test_board_hash_follows_the_mcu(self):
        s3 = self.boards["esp32s3_devkit"]
        mcu = dict(self.mcus["esp32s3"], hash=self.mcus["esp32s3"]["hash"] ^ 1)
        reg = self.defs["registry"]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "esp32s3_devkit.yaml"
            shutil.copy(gen.DEFAULT_DEFS / "boards" / "esp32s3_devkit.yaml", path)
            self.assertEqual(model.load_board(path, reg, self.mcus, self.types)["hash"], s3["hash"])
            self.assertNotEqual(model.load_board(path, reg, {**self.mcus, "esp32s3": mcu}, self.types)["hash"], s3["hash"])

    def test_default_layouts(self):
        loop_id = self.types["loop"]["type_id"]
        for name, control_core in (("esp32s3_devkit", 1), ("weact_mini_stm32h723", 0)):
            layout = self.boards[name]["default_layout"]
            self.assertEqual([(e["type_id"], e["instance"], e["loop"], e["label"]) for e in layout],
                             [(loop_id, 0, model.NO_LOOP, "control"), (loop_id, 1, model.NO_LOOP, "sensor")])
            control = {p["name"]: p["value"] for p in layout[0]["params"]}
            self.assertEqual(control, {"rate_hz": 1000, "realtime": 1, "core": control_core, "priority": 20})
            sensor = {p["name"]: p["value"] for p in layout[1]["params"]}
            self.assertEqual(sensor, {"rate_hz": 100, "realtime": 0, "core": 0, "priority": 10})
        for name in ("esp32s3_aux_devkit_spi", "esp32s3_aux_devkit_i2c"):
            self.assertEqual(self.boards[name]["default_layout"], [])
        doc = (ROOT / "docs" / "boards" / "esp32s3_devkit.md").read_text(encoding="utf-8")
        self.assertIn("| `loop` | 0 |  | control | `rate_hz` 1000, `realtime` true, `core` core_1, `priority` 20 |", doc)
        src = (ROOT / "hwcaps" / "boards" / "board_esp32s3_devkit.cpp").read_text(encoding="utf-8")
        self.assertIn(f'{{0x{loop_id:02X}U, 0U, kNoLoop, "control", kDefaultParams0}}, // loop', src)

    def test_default_layout_module_instances(self):
        good = (gen.DEFAULT_DEFS / "boards" / "esp32s3_devkit.yaml").read_text(encoding="utf-8")
        motor = ("  - {type: actuator.pwm_dir, instance: 0, loop: 0, label: left,"
                 " params: {pwm_pin: GPIO4, dir_pin: GPIO5, unit: 0, pwm_freq_hz: 20000}}\n")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "esp32s3_devkit.yaml"
            path.write_text(good + motor, encoding="utf-8")
            board = model.load_board(path, self.defs["registry"], self.mcus, self.types)
        entry = board["default_layout"][2]
        pwm = self.types["actuator.pwm_dir"]
        self.assertEqual((entry["type_id"], entry["instance"], entry["loop"]), (pwm["type_id"], 0, 0))
        ids = {i["name"]: i["id"] for i in pwm["items"]}
        self.assertEqual([(p["id"], p["value"]) for p in entry["params"]],
                         sorted([(ids["pwm_pin"], 4), (ids["dir_pin"], 5), (ids["unit"], 0), (ids["pwm_freq_hz"], 20000)]))
        self.assertNotEqual(board["hash"], self.boards["esp32s3_devkit"]["hash"])

    def test_default_layout_rejected(self):
        good = (gen.DEFAULT_DEFS / "boards" / "esp32s3_devkit.yaml").read_text(encoding="utf-8")
        f = "esp32s3_devkit.yaml"
        bare = good[: good.index("\n# The factory layout")] + "\n"
        self._expect_error(f, bare, "needs a 'default_layout'")
        self._expect_error(f, bare + "default_layout: []\n", "non-empty list")

        def entry(text):
            return good + "  - " + text + "\n"

        self._expect_error(f, entry("{type: nope, instance: 0, loop: 0, label: x}"), "unknown module type 'nope'")
        self._expect_error(f, entry("{type: system, instance: 0, label: x}"), "unknown module type 'system'")
        self._expect_error(f, entry("{type: loop, instance: 0, label: again}"), "listed twice")
        self._expect_error(f, entry("{type: loop, instance: 2, label: control}"), "used twice")
        self._expect_error(f, entry("{type: loop, instance: 2, label: x, loop: 0}"), "runs in no loop")
        self._expect_error(f, entry("{type: loop, instance: 2, label: x, params: {rate_hz: 5000}}"), "outside 1..2000")
        self._expect_error(f, entry("{type: loop, instance: 2, label: x, params: {core: core_9}}"), "not one of")
        self._expect_error(f, entry("{type: loop, instance: 2, label: x, params: {speed: 1}}"), "no settable param 'speed'")
        self._expect_error(f, entry("{type: loop, instance: 2, label: a label that is too long}"), "'label'")
        self._expect_error(f, entry("{type: actuator.pwm_dir, instance: 0, label: m}"), "'loop' must name a loop")
        self._expect_error(f, entry("{type: actuator.pwm_dir, instance: 0, loop: 7, label: m}"), "'loop' must name a loop")
        self._expect_error(f, entry("{type: actuator.pwm_dir, instance: 0, loop: 1, label: m}"), "can't run in loop 1")
        self._expect_error(f, entry("{type: actuator.pwm_dir, instance: 0, loop: 0, label: m, params: {pwm_pin: GPIO19}}"),
                           "GPIO19 is not a module pin")
        self._expect_error(f, entry("{type: actuator.pwm_dir, instance: 0, loop: 0, label: m, params: {unit: 255}}"),
                           "a unit is 0..254")
        weact = (gen.DEFAULT_DEFS / "boards" / "weact_mini_stm32h723.yaml").read_text(encoding="utf-8")
        self._expect_error("weact_mini_stm32h723.yaml", weact.replace("core: core_0, priority: 20", "core: core_1, priority: 20"),
                           "core 1 is not on")
        i2c = (gen.DEFAULT_DEFS / "boards" / "esp32s3_aux_devkit_i2c.yaml").read_text(encoding="utf-8")
        self._expect_error("esp32s3_aux_devkit_i2c.yaml", i2c + "default_layout: []\n", "takes no 'default_layout'")

    def test_docs_list_every_pin(self):
        doc = (ROOT / "docs" / "boards" / "esp32s3_devkit.md").read_text(encoding="utf-8")
        self.assertIn("| GPIO19 | 0x13 | no | `reserved` | USB_D- |", doc)
        self.assertIn("| GPIO43 | 0x2B | link only | `link_only` | U0TXD |", doc)
        self.assertIn("| Module pins | 29 of 45 |", doc)
        index = (ROOT / "docs" / "boards" / "README.md").read_text(encoding="utf-8")
        for name in self.boards:
            self.assertIn(f"]({name}.md)", index)

    def _expect_error(self, board_file, text, fragment, *, remove=None):
        with tempfile.TemporaryDirectory() as tmp:
            defs = Path(tmp) / "defs"
            shutil.copytree(gen.DEFAULT_DEFS, defs)
            if remove:
                (defs / "boards" / remove).unlink()
            if board_file:
                (defs / "boards" / board_file).write_text(text, encoding="utf-8")
            with self.assertRaises(model.SpecError) as ctx:
                model.load_hwcaps_defs(defs, gen.DEFAULT_VENDOR)
            self.assertIn(fragment, str(ctx.exception))

    def test_validation_rejects_bad_boards(self):
        good = (gen.DEFAULT_DEFS / "boards" / "esp32s3_devkit.yaml").read_text(encoding="utf-8")
        f = "esp32s3_devkit.yaml"
        self._expect_error(f, good.replace("GPIO48:", "GPIO49:"), "unknown pin 'GPIO49'")
        self._expect_error(f, good.replace("[board_used], label: RGB_LED (v1.0)", "[shiny], label: X"), "unknown flag")
        self._expect_error(f, good.replace("GPIO19: {flags: [reserved]", "GPIO19: {flags: [reserved, strap]"), "can't be combined")
        self._expect_error(f, good.replace("label: USB_D-", 'label: "USB\\"'), "label")
        self._expect_error(f, good.replace("GPIO44: {flags: [link_only]", "GPIO44: {flags: [board_used]"), "link_only")
        self._expect_error(f, good.replace("rx: GPIO44", "rx: GPIO43"), "tx and rx must differ")
        self._expect_error(f, good.replace("transport: uart", "transport: usb_cdc"), "takes no pins")
        self._expect_error(f, good + "led: {pin: GPIO1, active: high}\n", "LED pin")
        self._expect_error(f, good + "extra: 1\n", "unknown keys")
        self._expect_error(
            f,
            good.replace("  GPIO19: {flags: [reserved], label: USB_D-}\n",
                         "  GPIO19: {flags: [reserved], label: USB_D-}\n  GPIO19: {flags: [board_used], label: X}\n"),
            "duplicate key 'GPIO19'",
        )
        self._expect_error(f, good.replace("name: esp32s3_devkit", "name: esp32s3_aux_devkit_spi"), "file must be named")
        self._expect_error(None, "", "board files must match registry", remove="weact_mini_stm32h723.yaml")
        i2c = (gen.DEFAULT_DEFS / "boards" / "esp32s3_aux_devkit_i2c.yaml").read_text(encoding="utf-8")
        self._expect_error(
            "esp32s3_aux_devkit_i2c.yaml",
            i2c.replace("GPIO5: {flags: [link_only], label: I2C_SCL}", "GPIO5: {flags: [board_used], label: I2C_SCL}"),
            "i2c_slave needs exactly its 2 pins",
        )
        weact = (gen.DEFAULT_DEFS / "boards" / "weact_mini_stm32h723.yaml").read_text(encoding="utf-8")
        self._expect_error(
            "weact_mini_stm32h723.yaml",
            weact.replace("PB2: {flags: [reserved]", "PB2: {flags: [board_used]"),
            "flash pin PB2 must be 'reserved'",
        )

    def test_validation_rejects_bad_unit_cs_limits(self):
        s3 = (gen.DEFAULT_DEFS / "mcus" / "esp32s3.yaml").read_text(encoding="utf-8")
        for old, bad, fragment in (
            ("unit_cs_limits: [6, 3]", "unit_cs_limits: [6]", "must be a list of length 2"),
            ("unit_cs_limits: [6, 3]", "unit_cs_limits: [6, 255]", "must be 0..254"),
            ("unit_cs_limits: [6, 3]", "unit_cs_limits: [6, true]", "must be 0..254"),
        ):
            with tempfile.TemporaryDirectory() as tmp:
                defs = Path(tmp) / "defs"
                shutil.copytree(gen.DEFAULT_DEFS, defs)
                (defs / "mcus" / "esp32s3.yaml").write_text(s3.replace(old, bad), encoding="utf-8")
                with self.assertRaises(model.SpecError) as ctx:
                    model.load_hwcaps_defs(defs, gen.DEFAULT_VENDOR)
                self.assertIn(fragment, str(ctx.exception))


if __name__ == "__main__":
    unittest.main()
