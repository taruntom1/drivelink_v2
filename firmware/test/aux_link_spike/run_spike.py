#!/usr/bin/env python3
"""Drive the aux link spike on two boards and collect the results.

The master board (DriveLink side) and the slave board (aux side) both run the
aux_link_spike app; each takes one command per line on its UART0 console and
answers with JSON lines. For every test this script starts the slave, runs the
master, stops the slave and writes both result lines to a JSONL file.

    python run_spike.py --master COM3 --slave COM5 --suite spi-basic --out results.jsonl
    python run_spike.py --master COM3 --slave COM5 \
        --slave-cmd "spi_slave layout=raw" --master-cmd "spi_master hz=1000 n=2000 layout=raw mbx=1"

Suites are listed with --list. See README.md for wiring and commands.
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

import serial  # pyserial

BAUD = 115200


class Board:
    def __init__(self, port: str, name: str, echo: bool):
        ser = serial.Serial()
        ser.port = port
        ser.baudrate = BAUD
        ser.timeout = 0.2
        # Keep DTR/RTS inactive: on the CH343 they reset the board.
        ser.dtr = False
        ser.rts = False
        ser.open()
        self.ser = ser
        self.name = name
        self.echo = echo

    def close(self) -> None:
        self.ser.close()

    def send(self, line: str) -> None:
        if self.echo:
            print(f"[{self.name}] > {line}", file=sys.stderr)
        self.ser.write((line + "\n").encode())
        self.ser.flush()

    def read_json(self, timeout: float, want: str | None = None) -> dict | None:
        """Next JSON line (with key `want`, if given) within `timeout` s."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            raw = self.ser.readline()
            if not raw:
                continue
            text = raw.decode(errors="replace").strip()
            if not text.startswith("{"):
                if self.echo and text:
                    print(f"[{self.name}] {text}", file=sys.stderr)
                continue
            try:
                obj = json.loads(text)
            except json.JSONDecodeError:
                print(f"[{self.name}] bad JSON: {text}", file=sys.stderr)
                continue
            if self.echo:
                print(f"[{self.name}] < {text[:200]}", file=sys.stderr)
            if "error" in obj:
                return obj
            if want is None or want in obj:
                return obj
        return None

    def reboot(self) -> dict:
        """Restart the app (esp_restart) and wait until it answers again."""
        self.send("reboot")
        self.read_json(2.0, "rebooting")
        time.sleep(1.5)
        return self.ready()

    def ready(self, tries: int = 10) -> dict:
        self.ser.reset_input_buffer()
        for _ in range(tries):
            self.send("ping")
            obj = self.read_json(1.0, "ready")
            if obj and "ready" in obj:
                return obj
        raise RuntimeError(f"{self.name} ({self.ser.port}) does not answer ping")


def spi_suite(name: str) -> list[tuple[str, str]]:
    """(slave command, master command) pairs."""
    tests: list[tuple[str, str]] = []
    if name == "spi-smoke":
        tests.append(("spi_slave layout=raw", "spi_master hz=1000 n=1000 layout=raw clk=10000000"))
    elif name == "spi-basic":
        for hz in (1000, 2000):
            for mbx in (0, 1):
                for layout in ("raw", "max"):
                    n = 10 * hz
                    tests.append((f"spi_slave layout={layout}",
                                  f"spi_master hz={hz} n={n} layout={layout} mbx={mbx} clk=10000000"))
    elif name == "spi-clock":
        for clk in (10000000, 20000000, 26666666, 40000000, 60000000, 80000000):
            for layout in ("raw", "max"):
                tests.append((f"spi_slave layout={layout}",
                              f"spi_master hz=2000 n=20000 layout={layout} mbx=1 clk={clk}"))
    elif name == "spi-pack":
        for clk in (10000000, 20000000, 40000000, 60000000):
            for layout in ("raw", "max"):
                tests.append((f"spi_slave layout={layout} pack=1",
                              f"spi_master hz=2000 n=20000 layout={layout} mbx=1 pack=1 clk={clk}"))
        tests.append(("spi_slave layout=raw pack=1", "spi_master hz=2000 n=20000 layout=raw mbx=3 pack=1 clk=40000000"))
    else:
        raise KeyError(name)
    return tests


def i2c_suite(name: str) -> list:
    """(slave command, master command) pairs; a third element is sent to the
    slave one second into the master run."""
    tests: list = []
    if name == "i2c-smoke":
        tests.append(("i2c_slave mode=pre", "i2c_master hz=100 n=300 clk=100000"))
    elif name == "i2c-basic":
        for mode in ("pre", "req"):
            for clk in (100000, 200000, 400000):
                for hz in (100, 200):
                    tests.append((f"i2c_slave mode={mode}", f"i2c_master hz={hz} n={10 * hz} clk={clk}"))
    elif name == "i2c-mbx":
        for mode in ("pre", "req"):
            tests.append((f"i2c_slave mode={mode}", "i2c_master hz=100 n=1000 clk=400000 mbx=1"))
            tests.append((f"i2c_slave mode={mode} pack=1", "i2c_master hz=100 n=1000 clk=400000 mbx=1 pack=1"))
            tests.append((f"i2c_slave mode={mode} pack=1", "i2c_master hz=100 n=1000 clk=400000 mbx=3 pack=1"))
    elif name == "i2c-two":
        for mode in ("pre", "req"):
            tests.append((f"i2c_slave mode={mode} both=1", "i2c_master hz=100 n=1000 clk=400000 both=1"))
            tests.append((f"i2c_slave mode={mode} both=1 pack=1",
                          "i2c_master hz=100 n=1000 clk=400000 both=1 mbx=1 pack=1"))
    elif name == "i2c-short":
        # Every 7th read takes 3 bytes. flush=0 keeps the leftover bytes,
        # flush=1 resets the TX FIFO, flush=2 also the FSM, flush=3 (pre mode)
        # re-creates the slave device when bytes were left. Packed replies
        # (45 B) also spill into the driver's ring buffer.
        for flush in (0, 1, 2, 3, 4):
            tests.append((f"i2c_slave mode=pre flush={flush}", "i2c_master hz=100 n=1000 clk=400000 short=7"))
        tests.append(("i2c_slave mode=pre flush=3 pack=1", "i2c_master hz=100 n=1000 clk=400000 short=7 mbx=1 pack=1"))
        for flush in (0, 1):
            tests.append((f"i2c_slave mode=req flush={flush}", "i2c_master hz=100 n=1000 clk=400000 short=7"))
    elif name == "i2c-timing":
        for mode in ("pre", "req"):
            for clk in (100000, 400000):
                tests.append((f"i2c_slave mode={mode} layout=raw", f"i2c_master hz=100 n=1000 clk={clk} layout=raw"))
    elif name == "i2c-stuck":
        # An aborted read leaves the S3 slave's TX path a byte behind (see
        # i2c-short); flush=3 re-creates the slave device when that happens.
        for slave in ("mode=pre", "mode=req", "mode=pre flush=3", "mode=pre flush=4"):
            for line in ("sda", "scl"):
                tests.append((f"i2c_slave {slave}", "i2c_master hz=100 n=300 clk=400000",
                              f"i2c_hold line={line} ms=100"))
            # The master forces SCL low mid-transfer (dies mid-read) for 50 ms.
            tests.append((f"i2c_slave {slave}",
                          "i2c_master hz=100 n=300 clk=400000 abort_at=100 abort_us=300 abort_ms=50"))
    else:
        raise KeyError(name)
    return tests


def ll_suite(name: str) -> list:
    """The I2C suites run against the register-level slave (`drv=ll`): its
    pre-mode tests with the driver-v2 options dropped, packed mailbox only,
    plus the start-estimate and reset controls."""
    rest = name[len("ll-"):]
    if rest == "reinit":
        # Stuck SDA, the master with and without a full re-init after its bus
        # reset (one run in six left it reading zeros after the FSM reset).
        tests = []
        for _ in range(6):
            for reinit in (0, 1):
                tests.append(("i2c_slave drv=ll clk=400000", f"i2c_master hz=100 n=300 clk=400000 reinit={reinit}",
                              "i2c_hold line=sda ms=100"))
        return tests
    if rest == "timing":
        tests = []
        for start in ("edge", "recv", "byte"):
            for clk in (100000, 400000):
                tests.append((f"i2c_slave drv=ll layout=raw start={start} clk={clk}",
                              f"i2c_master hz=100 n=1000 clk={clk} layout=raw"))
        return tests
    tests = []
    for test in i2c_suite("i2c-" + rest):
        slave = test[0].split()
        if "mode=req" in slave or any(a.startswith("flush=") and a not in ("flush=0",) for a in slave):
            continue
        if "mbx=" in test[1] and "pack=1" not in test[1]:
            continue  # the LL slave carries the mailbox packed only
        args = [a for a in slave[1:] if not a.startswith(("mode=", "flush="))]
        args += [a for a in test[1].split() if a.startswith("clk=")]  # for the start estimates
        tests.append((" ".join(["i2c_slave", "drv=ll"] + args), *test[1:]))
    if rest == "short":
        # Control: only the FIFOs reset, no peripheral reset.
        tests.append(("i2c_slave drv=ll rst=0", "i2c_master hz=100 n=1000 clk=400000 short=7"))
    return tests


SUITES = ["spi-smoke", "spi-basic", "spi-clock", "spi-pack", "i2c-smoke", "i2c-basic", "i2c-mbx", "i2c-two",
          "i2c-short", "i2c-timing", "i2c-stuck", "ll-basic", "ll-mbx", "ll-two", "ll-short", "ll-timing", "ll-stuck",
          "ll-reinit"]


def suite(name: str) -> list:
    if name.startswith("spi-"):
        return spi_suite(name)
    if name.startswith("i2c-"):
        return i2c_suite(name)
    if name.startswith("ll-"):
        return ll_suite(name)
    raise KeyError(name)


def run_master_cmd(cmd: str) -> float:
    """Expected master run time in s, from its hz= and n= arguments."""
    args = dict(a.split("=", 1) for a in cmd.split()[1:] if "=" in a)
    hz = float(args.get("hz", 1000))
    n = float(args.get("n", 10000))
    return n / hz


def summary(master: dict, slave: dict | None) -> str:
    def counts(c: dict) -> str:
        bad = sum(c.get(k, 0) for k in ("short", "version", "kind", "crc", "node", "malformed"))
        return f"ok {c.get('ok', 0)} bad {bad} seq {c.get('seq', 0)}"

    def pct(h: dict) -> str:
        if not h or h.get("n", 0) == 0:
            return "-"
        return f"p50 {h['p50']} p99 {h['p99']} max {h['max']}"

    parts = [master.get("test", "?")]
    for key in ("hz", "clk", "layout", "mbx_every", "pack", "both", "short"):
        if key in master:
            parts.append(f"{key}={master[key]}")
    if "cyc" in master:
        parts.append(f"| cyc {counts(master.get('cyc', {}))} | mbx {counts(master.get('mbx', {}))}")
        parts.append(f"| late {master.get('late')} overruns {master.get('overruns')}")
    for peer in ("a", "b"):
        p = master.get(peer)
        if p and (p.get("ok") or p.get("timeout") or p.get("fail")):
            parts.append(f"| {peer}: xfer ok {p['ok']} tmo {p['timeout']} fail {p['fail']} "
                         f"cyc {counts(p['cyc'])} mbx {counts(p['mbx'])}")
    if "resets" in master:
        parts.append(f"| resets {master['resets']} overruns {master.get('overruns')}")
    for key in ("cs_lat_us", "gap_us", "soff_cs_us", "xfer_us", "over_us", "soff_edge_us", "recovery_ms"):
        if key in master and master[key].get("n"):
            parts.append(f"| {key} {pct(master[key])}")
    if slave and "a" in slave:
        for peer in ("a", "b"):
            p = slave.get(peer)
            if p:
                parts.append(f"|| slave {peer}: ex {p['exchanges']} starts {p['starts']} cyc {counts(p['cyc'])} "
                             f"mbx {counts(p['mbx'])} stretch {pct(p['stretch_us'])} busy_to {p['busy_timeout']}")
    elif slave:
        parts.append(f"|| slave phase {slave.get('phase')} garbage {slave.get('garbage')}")
        for key in ("margin_cyc_us", "margin_mbx_us", "load_lat_us"):
            if key in slave:
                parts.append(f"{key} {pct(slave[key])}")
    return " ".join(parts)


WIRES = [14, 8, 9, 4, 5, 10, 11, 12, 13]


def wire_check(master: Board, slave: Board) -> bool:
    """Drive each wiring pin from one board and read it on the other with the
    opposite pull, both ways; release every pin afterwards."""
    ok = True
    for pin in WIRES:
        for drv, rd, drv_name in ((slave, master, "slave"), (master, slave, "master")):
            for level, pull in ((0, "up"), (1, "down")):
                rd.send(f"pin pin={pin} mode={pull}")
                rd.read_json(2.0, "pin")
                drv.send(f"pin pin={pin} mode=out level={level}")
                drv.read_json(2.0, "pin")
                rd.send(f"pin pin={pin} mode={pull}")
                got = rd.read_json(2.0, "pin")
                seen = got.get("level") if got else None
                good = seen == level
                ok &= good
                print(f"pin {pin:2d} {drv_name} drives {level}, other reads {seen} ({pull}) {'ok' if good else 'FAIL'}")
        for b in (master, slave):
            b.send(f"pin pin={pin} mode=off")
            b.read_json(2.0, "pin")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--master", help="master (DriveLink side) COM port")
    ap.add_argument("--slave", help="slave (aux side) COM port")
    ap.add_argument("--suite", help="a named test suite")
    ap.add_argument("--master-cmd", help="one master command (with --slave-cmd)")
    ap.add_argument("--slave-cmd", help="one slave command (with --master-cmd)")
    ap.add_argument("--out", type=Path, help="append results here (JSON lines)")
    ap.add_argument("--echo", action="store_true", help="show the console traffic")
    ap.add_argument("--list", action="store_true", help="list the suites")
    ap.add_argument("--wire-check", action="store_true", help="check every jumper both ways, then exit")
    ap.add_argument("--no-reboot", action="store_true", help="don't restart both boards before each test")
    args = ap.parse_args()

    if args.list:
        for name in SUITES:
            print(name)
            for t in suite(name):
                print("  " + "  |  ".join(t))
        return 0
    if not args.master or not args.slave:
        ap.error("--master and --slave are required")
    if args.wire_check:
        tests = []
    elif args.suite:
        tests = suite(args.suite)
    elif args.master_cmd and args.slave_cmd:
        tests = [(args.slave_cmd, args.master_cmd)]
    else:
        ap.error("give --suite or both --master-cmd and --slave-cmd")

    master = Board(args.master, "master", args.echo)
    slave = Board(args.slave, "slave", args.echo)
    failures = 0
    try:
        info_m = master.ready()
        info_s = slave.ready()
        print(f"master {info_m.get('mac')} {info_m.get('version')}; slave {info_s.get('mac')} {info_s.get('version')}")
        if args.wire_check:
            return 0 if wire_check(master, slave) else 1
        for test in tests:
            s_cmd, m_cmd = test[0], test[1]
            during = test[2] if len(test) > 2 else None
            if not args.no_reboot:
                master.reboot()
                slave.reboot()
            elif info_s.get("spi_slave") or info_s.get("i2c_slave"):
                slave.send("stop")
                slave.read_json(2.0, "test")
                info_s = {}
            slave.send(s_cmd)
            started = slave.read_json(3.0, "started")
            if not started or "error" in started:
                print(f"slave refused: {s_cmd}: {started}")
                failures += 1
                continue
            time.sleep(0.1)
            master.send(m_cmd)
            held = None
            if during:
                time.sleep(1.0)
                slave.send(during)
                held = slave.read_json(10.0, "held")
            m_res = master.read_json(run_master_cmd(m_cmd) + 15.0, "test")
            slave.send("stop")
            s_res = slave.read_json(5.0, "test")
            if not m_res or "error" in m_res:
                print(f"master failed: {m_cmd}: {m_res}")
                failures += 1
            else:
                print(summary(m_res, s_res))
            if args.out:
                with args.out.open("a", encoding="utf-8") as f:
                    f.write(json.dumps({"time": time.strftime("%Y-%m-%dT%H:%M:%S"), "master_cmd": m_cmd,
                                        "slave_cmd": s_cmd, "during": during, "held": held,
                                        "master": m_res, "slave": s_res}) + "\n")
    finally:
        master.close()
        slave.close()
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
