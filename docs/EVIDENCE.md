# Evidence — what this bench claims, and what it does not

Written down because the difference matters both for a judge reading the repo and
for the competition rules.

## What is claimed

Functional results. Counts, pass/fail, and a fault-to-DTC mapping. All of it is
reproducible with one command and requires no interpretation.

```
restbench — fault matrix — 3000 ms per case
-------------------------------------------------------------------------
SCENARIO       FAULT                        BENCH      DUT DTCs LATCHED
-------------------------------------------------------------------------
baseline       none                         PASS       none
silence        silence:1A0:1200             PASS       0x0101 TIMEOUT
bad crc        badcrc:2B0:1200              PASS       0x0102 CRC
frozen cnt     frozen:1A0:1200              PASS       0x0103 COUNTER
implausible    implausible:1A0:1200         PASS       0x0104 RANGE
-------------------------------------------------------------------------
```

Read that table as: for each fault injected, the bench still met its cyclic
obligations (`BENCH PASS`), and the DUT noticed exactly the right thing and only
the right thing (`DUT DTCs LATCHED`). The baseline row is the control — if the
fixture raises any DTC when nothing is wrong, it is lying and no other row can be
trusted.

Reproduce it with:

```
make host
make fault-matrix
```

## What is NOT claimed

**No latency or jitter figures.** The submission runs on a QEMU guest. Timing
numbers taken from a virtualised guest measure the host's scheduler, not QNX's.
Publishing them would be misleading even if the rules allowed it.

**No comparison against any other operating system.** The competition licence
forbids it (see §4.6(i) of the rules), and it would not be a useful claim anyway.

**No evaluation of QNX-provided software.** Only this project's own behaviour is
measured.

**No physical CAN layer.** The virtual transport is a shared-memory ring. There
is no arbitration, no bit timing, no error-frame handling, no bus-off behaviour.
The claim being made is about the *scheduler* driving the frame cycle, and the
virtual transport is explicitly not part of that claim.

## Why the numbers are counts and not times

Two independent reasons, pointing the same way:

1. **They would be wrong.** A QEMU guest cannot demonstrate microsecond
   determinism. Any figure produced there is a property of the host.
2. **They are not allowed.** The rules prohibit publishing performance
   evaluations of QNX-provided software and of OS comparisons. Functional
   results and this project's own pass/fail counts are explicitly fine.

A bench that counts what it actually sent and checks what the ECU actually did is
a stronger submission than one that quotes a jitter number nobody can verify.

## How the DUT's honesty is protected

The fixture is only useful if a DTC means something. Three rules were enforced
during development, each because breaking them produced a report that looked
fine and was wrong:

- **Codes are not flags.** DTC `0x0103` equals `0x0101 | 0x0102` bitwise. Using
  the codes as bit masks meant one counter fault latched three different DTCs.
  Codes and flags are separate tables now.
- **Arrival is not validity.** A frame with a broken CRC still arrived, so it
  clears a timeout but fails a CRC check. Conflating them made one fault raise
  two DTCs.
- **Startup is not a fault.** The DUT waits a bounded grace period before
  treating silence as a fault, otherwise it raised TIMEOUT merely because it
  started before the bench. After the grace period, a sender that never appears
  *does* time out — that is the silent-sender case and it must be caught.

Each of those was a real bug found by running the thing, not by reading it.

## QNX evidence

The README carries a table mapping each QNX facility to the file that uses it.
The functional claim for the target build is: the same fault matrix, produced by
a `SCHED_SPORADIC`-scheduled bench on QNX 8.0, with the same DTC mapping.

_This section is updated with the target-run output once the QEMU build is
verified._
