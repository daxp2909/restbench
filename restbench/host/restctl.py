#!/usr/bin/env python3
"""
restctl — the host side of restbench.

Right now it does three genuinely useful things, all of which work with no
QNX installation and no third-party packages:

    ./restctl.py dbc                print the message/rate-class table from the DBC
    ./restctl.py sim --seconds 10   run the cyclic senders on the host clock
    ./restctl.py selftest           run the test suite

Later (days 3-6) it grows the target-facing verbs: deploy, run, collect,
and the fault-injection scenarios.

Design note: the DBC is the single source of truth. Nothing in this file
hardcodes a message ID or a cycle time — that is the whole point of the bench.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from restbench import db as dbmod          # noqa: E402
from restbench.sim import Bench, report     # noqa: E402

DEFAULT_DBC = HERE.parent / "dbc" / "restbench.dbc"


def cmd_dbc(args: argparse.Namespace) -> int:
    database = dbmod.load(args.dbc)
    print(dbmod.summarise(database))
    return 0


def cmd_sim(args: argparse.Namespace) -> int:
    database = dbmod.load(args.dbc)
    duration_ms = int(args.seconds * 1000)
    print(f"running host simulation for {duration_ms} ms ...\n")

    def sink(frame_id: int, payload: bytes) -> None:
        if args.trace:
            print(f"  tx 0x{frame_id:03X}  {payload.hex(' ')}")

    bench = Bench(database, transport=sink)
    result = bench.run(duration_ms, verbose=args.trace)
    print()
    print(report(database, result, duration_ms))
    return 0 if result.verdict == "PASS" else 1


def cmd_selftest(args: argparse.Namespace) -> int:
    tests = HERE / "tests" / "test_protection.py"
    return subprocess.call([sys.executable, str(tests)])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="restctl",
        description="restbench host harness — restbus simulation for QNX 8.0 targets",
    )
    parser.add_argument(
        "--dbc", default=str(DEFAULT_DBC), help=f"DBC file (default: {DEFAULT_DBC.name})"
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_dbc = sub.add_parser("dbc", help="print the parsed DBC")
    p_dbc.set_defaults(func=cmd_dbc)

    p_sim = sub.add_parser("sim", help="run the cyclic senders on the host clock")
    p_sim.add_argument("--seconds", type=float, default=10.0)
    p_sim.add_argument("--trace", action="store_true", help="print every frame")
    p_sim.set_defaults(func=cmd_sim)

    p_self = sub.add_parser("selftest", help="run the test suite")
    p_self.set_defaults(func=cmd_selftest)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
