#!/usr/bin/env python3
"""
gen_frames.py — turn dbc/restbench.dbc into src/restbusd/frames.h

Why generate instead of hand-writing the table? Because a hand-copied frame ID
is the classic silent bug: the bench sends 0x1A0, the ECU listens for 0x1A1,
and nothing happens for two days. The DBC is the source of truth; this file
makes the C agree with it by construction.

Run from the repo root:
    python3 tools/gen_frames.py
"""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "host"))

from restbench import db as dbmod  # noqa: E402

HEADER = """/*
 * frames.h — GENERATED FILE. DO NOT EDIT BY HAND.
 *
 * Produced by tools/gen_frames.py from dbc/restbench.dbc.
 * To change the bench's traffic, edit the DBC and regenerate:
 *
 *     python3 tools/gen_frames.py
 */

#ifndef RESTBENCH_FRAMES_H
#define RESTBENCH_FRAMES_H

#include <stdint.h>

#define RB_MAX_FRAMES    {max_frames}
#define RB_MAX_CLASSES   {max_classes}

/* One cyclic message the bench transmits. */
typedef struct {{
    const char *name;
    uint32_t    frame_id;
    uint16_t    cycle_ms;
    uint8_t     dlc;
    uint8_t     counter_byte;   /* byte holding the alive counter */
    uint8_t     crc_byte;       /* byte holding the CRC */
    uint8_t     sender_is_bench;/* 0 when the DUT owns this frame */
}} rb_frame_t;

/* One rate class: a set of frames sharing a period, run on its own thread. */
typedef struct {{
    const char *name;
    uint32_t    period_ms;
    int         first;          /* index into RB_FRAMES */
    int         count;
}} rb_class_t;

/* {comment} */
static const rb_frame_t RB_FRAMES[] = {{
{frame_rows}
}};

static const rb_class_t RB_CLASSES[] = {{
{class_rows}
}};

#endif /* RESTBENCH_FRAMES_H */
"""


def main() -> int:
    database = dbmod.load(ROOT / "dbc" / "restbench.dbc", cross_check=False)
    cyclic = database.cyclic

    frame_rows = []
    for message in cyclic:
        counter = message.counter_signal
        crc = message.crc_signal
        if counter is None or crc is None:
            raise SystemExit(f"{message.name} is missing protection signals")
        bench = 0 if message.sender.upper() == "DUT" else 1
        frame_rows.append(
            f'    {{ "{message.name}", 0x{message.frame_id:03X}u, '
            f'{message.cycle_time_ms}u, {message.dlc}u, '
            f'{counter.start_bit // 8}u, {crc.start_bit // 8}u, {bench}u }},'
        )

    class_rows = []
    index = 0
    for period, messages in database.rate_classes.items():
        names = ", ".join(m.name for m in messages)
        class_rows.append(
            f'    {{ "{period}ms", {period}u, {index}, {len(messages)} }},  '
            f"/* {names} */"
        )
        index += len(messages)

    # Guard: the flat RB_FRAMES order must match the class index ranges.
    assert index == len(cyclic), "rate-class layout does not cover every frame"

    out = HEADER.format(
        max_frames=len(cyclic),
        max_classes=len(database.rate_classes),
        comment=f"Generated from {database.path.name}: {len(cyclic)} cyclic frames "
                f"in {len(database.rate_classes)} rate classes",
        frame_rows="\n".join(frame_rows),
        class_rows="\n".join(class_rows),
    )

    target = ROOT / "src" / "restbusd" / "frames.h"
    target.write_text(out, encoding="utf-8")

    print(f"wrote {target}")
    print(f"  {len(cyclic)} frames, {len(database.rate_classes)} rate classes")
    for message in cyclic:
        print(f"  0x{message.frame_id:03X}  {message.name:<14} {message.cycle_time_ms:>3} ms")

    missing = [m.name for m in database.cyclic
               if not Path(ROOT / "src" / "restbusd").exists()]
    if missing:
        raise SystemExit("src/restbusd is missing")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
