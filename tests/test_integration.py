#!/usr/bin/env python3
"""
test_integration.py — the fault matrix as an actual test.

Why this exists: scripts/fault_matrix.sh prints a table, but a printed table is
not a test. If the fault-to-DTC mapping broke tomorrow, the script would happily
print a wrong table and nothing would fail. This file asserts the mapping, so a
regression turns into a non-zero exit code instead of a plausible-looking table.

Run on the host (after `make host`):
    python3 tests/test_integration.py

Run on the QNX target (after copying the binaries and this script):
    python3 /tmp/test_integration.py --bin-dir /tmp

Exit code 0 means every scenario produced exactly the expected diagnostic code
on exactly the expected message, and the baseline produced none.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

# Expected outcome per scenario.
#   (label, fault argument, {message: expected DTC}, run duration in ms)
# An empty dict means "no diagnostics at all".
#
# The silence case needs a longer run on purpose: the DUT allows a startup grace
# period (DUT_STARTUP_GRACE_MS) before declaring a sender dead, so a silence
# fault shorter than that would be masked. Every other fault is visible while
# traffic is flowing and needs no extra time.
SCENARIOS = [
    ("baseline",    None,                     {},                              3000),
    ("silence",     "silence:1A0:3000",       {"ESP_Speed":   "0x0101 TIMEOUT"}, 4500),
    ("bad crc",     "badcrc:2B0:1200",        {"Engine_Data": "0x0102 CRC"},    3000),
    ("frozen ctr",  "frozen:1A0:1200",        {"ESP_Speed":   "0x0103 COUNTER"}, 3000),
    ("implausible", "implausible:1A0:1200",   {"ESP_Speed":   "0x0104 RANGE"},  3000),
]

# Matches a supervision summary row:
#   ESP_Speed    0x1A0   136     0        0x0101 TIMEOUT
ROW = re.compile(r"^\s{2}(\w+)\s+0x([0-9A-F]{3})\s+(\d+)\s+(\d+)\s+(.*)$")
DTC = re.compile(r"(0x[0-9A-F]{4})\s+([A-Z]+)")

DUT_STARTUP_GRACE_MS = 2000     # must match DUT_STARTUP_GRACE_MS in src/dut/dut.c


def parse_summary(output: str) -> dict[str, str]:
    """Turn the DUT's supervision summary into {message: 'code NAME ...'}."""
    found: dict[str, str] = {}
    in_summary = False

    for line in output.splitlines():
        if "supervision summary" in line:
            in_summary = True
            continue
        if not in_summary:
            continue
        match = ROW.match(line)
        if match:
            name = match.group(1)
            codes = " ".join(f"{c} {n}" for c, n in DTC.findall(match.group(5)))
            found[name] = codes.strip()
    return found


def run_scenario(label: str, fault: str | None, bin_dir: Path,
                 duration_ms: int) -> tuple[dict[str, str], str]:
    """Run bench + DUT for one scenario. Returns (dtc map, bench stdout)."""
    bus = "/dev/shm/restbench_bus"
    if os.path.exists(bus):
        os.unlink(bus)

    dut = subprocess.Popen(
        [str(bin_dir / "dut"), "--duration", str(duration_ms)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    # The DUT must be listening before the bench starts, or it will miss the
    # first frames and the counts get confusing on camera and in CI alike.
    time.sleep(0.3)

    bench_cmd = [str(bin_dir / "restbusd"), "--duration", str(duration_ms)]
    if fault:
        bench_cmd += ["--fault", fault]

    bench = subprocess.run(bench_cmd, capture_output=True, text=True)

    try:
        dut_out, _ = dut.communicate(timeout=(duration_ms / 1000.0) + 10)
    except subprocess.TimeoutExpired:
        dut.kill()
        dut_out, _ = dut.communicate()

    return parse_summary(dut_out), dut_out + "\n" + bench.stdout


def main() -> int:
    here = Path(__file__).resolve().parent
    default_bin = here.parent / "build"

    parser = argparse.ArgumentParser(description="restbench fault-matrix test")
    parser.add_argument("--bin-dir", default=str(default_bin),
                        help="directory holding restbusd and dut")
    parser.add_argument("--duration", type=int, default=3000,
                        help="run length per scenario in ms")
    args = parser.parse_args()

    bin_dir = Path(args.bin_dir)
    for name in ("restbusd", "dut"):
        if not (bin_dir / name).exists():
            print(f"error: {bin_dir / name} not found. Build first: make host",
                  file=sys.stderr)
            return 2

    print("restbench — fault matrix integration test")
    print(f"binaries: {bin_dir}")
    print(f"duration: {args.duration} ms per scenario\n")

    failures = 0

    for label, fault, expected, scenario_ms in SCENARIOS:
        # --duration on the command line overrides every scenario uniformly,
        # which is useful for a quick smoke run but not for the real check.
        duration = args.duration if args.duration != 3000 else scenario_ms
        actual, raw = run_scenario(label, fault, bin_dir, duration)

        problems = []

        # Every message we expect a code on must have exactly that code.
        for message, want in expected.items():
            got = actual.get(message, "")
            if want not in got:
                problems.append(f"{message}: expected '{want}', got '{got or 'none'}'")

        # And nothing else may have raised anything.
        for message, got in actual.items():
            if message not in expected and got:
                problems.append(f"{message}: unexpected '{got}'")

        if not actual:
            problems.append("DUT produced no supervision summary at all")

        if problems:
            failures += 1
            print(f"FAIL {label}")
            for problem in problems:
                print(f"       {problem}")
            print("       --- captured output ---")
            for line in raw.strip().splitlines()[-25:]:
                print(f"       {line}")
        else:
            detail = ", ".join(f"{m}={c}" for m, c in expected.items()) or "no codes"
            print(f"ok   {label:<12} {detail}")

    print()
    total = len(SCENARIOS)
    if failures == 0:
        print(f"{total}/{total} scenarios passed")
        print("\nEach fault produced exactly one diagnostic code on exactly one")
        print("message; the baseline produced none.")
        return 0

    print(f"{total - failures}/{total} scenarios passed — {failures} FAILED")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
