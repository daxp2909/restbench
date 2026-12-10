"""
restbench.sim — a host-side simulation of the bench's cyclic sender.

Purpose: let you prove the DBC, the rate classes and the protection rules work
*before* QNX SDP is installed. It produces exactly the frame stream the QNX
daemon is supposed to produce, so `restctl sim` today is your reference output
for the C implementation tomorrow.

This is a development and test tool. It is NOT a QNX target and does not claim
to be real-time: it uses the host clock. The submission's evidence comes from
the QNX side; this exists so day 1 is not blocked on a download.
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field

from . import db as dbmod
from .protection import read_counter, stamp, verify


@dataclass
class Sender:
    """One rate class: a set of messages sharing a period."""

    period_ms: int
    messages: list[dbmod.Message]
    counters: dict[int, int] = field(default_factory=dict)

    def build(self, message: dbmod.Message, tick: int) -> bytes:
        """Produce one frame for this tick, protected and ready to send."""
        counter = self.counters.get(message.frame_id, 0)
        self.counters[message.frame_id] = (counter + 1) % 16

        frame_id = message.frame_id
        if message.name == "ESP_Speed":
            payload = self._esp(counter, tick)
        elif message.name == "Engine_Data":
            payload = self._engine(counter, tick)
        elif message.name == "Body_Status":
            payload = self._body(counter, tick)
        else:
            payload = bytearray(8)
        return bytes(payload) if frame_id else bytes(payload)

    # --- signal encoders (little-endian, matching dbc/restbench.dbc) ----------
    @staticmethod
    def _put16(buf: bytearray, byte_off: int, raw: int) -> None:
        buf[byte_off] = raw & 0xFF
        buf[byte_off + 1] = (raw >> 8) & 0xFF

    def _esp(self, counter: int, tick: int) -> bytearray:
        speed_raw = int(50.0 / 0.01)          # 50.00 km/h
        buf = bytearray(8)
        self._put16(buf, 0, speed_raw)
        self._put16(buf, 2, speed_raw)
        self._put16(buf, 4, speed_raw)
        return stamp(buf, counter)

    def _engine(self, counter: int, tick: int) -> bytearray:
        rpm_raw = int(1500 / 0.25)            # 1500 rpm
        buf = bytearray(8)
        self._put16(buf, 0, rpm_raw)
        buf[2] = 90 + 40                       # 90 degC after +(-40) offset
        buf[3] = int(20 / 0.4)                 # 20 %
        return stamp(buf, counter)

    def _body(self, counter: int, tick: int) -> bytearray:
        buf = bytearray(8)
        buf[0] = 0                             # doors closed
        buf[1] = int((22 + 40) / 0.5)          # 22 degC outside
        return stamp(buf, counter)


@dataclass
class RunResult:
    frames_sent: int = 0
    protection_ok: int = 0
    protection_bad: int = 0
    per_message: dict[str, int] = field(default_factory=dict)

    @property
    def verdict(self) -> str:
        return "PASS" if self.protection_bad == 0 and self.frames_sent > 0 else "FAIL"


class Bench:
    """
    Runs the cyclic senders. `transport` is a callable(frame_id, payload) —
    a sink for now; on the target the same signature writes to libcan or a
    virtual loopback, which is exactly why this abstraction is here.
    """

    def __init__(self, database: dbmod.Database, transport=None):
        self.db = database
        self.transport = transport or self._null_transport
        self.senders = [
            Sender(period, list(messages))
            for period, messages in database.rate_classes.items()
        ]

    @staticmethod
    def _null_transport(frame_id: int, payload: bytes) -> None:
        return None

    def run(self, duration_ms: int, verbose: bool = False) -> RunResult:
        result = RunResult()
        start = time.monotonic()

        # tick = number of 10 ms frames elapsed; every period is a multiple of 10
        tick = 0
        while (time.monotonic() - start) * 1000.0 < duration_ms:
            target = start + (tick * 0.010)
            delay = target - time.monotonic()
            if delay > 0:
                time.sleep(delay)

            for sender in self.senders:
                if tick % max(1, sender.period_ms // 10) == 0:
                    for message in sender.messages:
                        if message.name == "DUT_Status":
                            continue        # the DUT sends this, not the bench
                        payload = sender.build(message, tick)
                        self.transport(message.frame_id, payload)
                        result.frames_sent += 1
                        result.per_message[message.name] = (
                            result.per_message.get(message.name, 0) + 1
                        )
                        ok, why = verify(payload)
                        if ok:
                            result.protection_ok += 1
                        else:
                            result.protection_bad += 1
                            if verbose:
                                print(f"  !! {message.name} {why}")
            tick += 1

        return result


def report(database: dbmod.Database, result: RunResult, duration_ms: int) -> str:
    """The human-readable evidence block. Counts and booleans only, on purpose."""
    lines = []
    lines.append(f"restbench — host simulation — {duration_ms} ms")
    lines.append(f"dbc: {database.path.name}")
    lines.append("")
    lines.append(
        f"{'MESSAGE':<16}{'ID':<9}{'CYCLE':<9}{'EXPECTED':<10}{'SENT':<8}VERDICT"
    )
    for message in database.cyclic:
        if message.name == "DUT_Status":
            continue
        expected = duration_ms // message.cycle_time_ms
        sent = result.per_message.get(message.name, 0)
        verdict = "PASS" if sent >= expected else "SHORT"
        lines.append(
            f"{message.name:<16}0x{message.frame_id:<7X}"
            f"{message.cycle_time_ms} ms   {expected:<10}{sent:<8}{verdict}"
        )
    lines.append("")
    lines.append("PROTECTION")
    lines.append(f"  frames stamped and verified     {result.protection_ok}")
    lines.append(f"  frames failing verification     {result.protection_bad}")
    lines.append("")
    lines.append("NOTE  host clock, not a real-time scheduler.")
    lines.append("      The QNX target run is the submission evidence.")
    lines.append(f"OVERALL  {result.verdict}")
    return "\n".join(lines)
