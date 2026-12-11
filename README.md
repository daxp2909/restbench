# restbench

**A restbus simulation and test-automation bench for automotive ECUs, with the cyclic CAN traffic scheduled on QNX 8.0.**

Every automotive team needs a restbus bench to test an ECU: something that sends every message the ECU expects from the rest of the vehicle, with the right IDs, cycle times, alive counters and CRCs, so the ECU behaves as if it were in a car. Today that means a five-figure CANoe licence and a shared HIL queue — or a Python script whose timing jitter the industry itself warns about.

`restbench` is free and open source, and it runs the cyclic traffic on a real-time scheduler. Each rate class (10 ms, 20 ms, 100 ms) is a separate thread with its own budget, so a slow class can never delay a fast one. Every frame gets its protection fields recomputed. Every run produces machine-checkable evidence rather than a bar chart.

Status: **working on the host** — DBC-driven rate classes, protection fields, fault injection, and a DUT that raises the right DTC for each fault. **QNX target build pending.**

---

## Quick start (no QNX required)

```bash
python3 host/restctl.py dbc                 # parse the DBC, show rate classes
python3 host/restctl.py sim --seconds 10    # run the cyclic senders
python3 host/restctl.py selftest            # 17 tests
```

Full test suite (needs a C compiler):

```bash
make host && make test-all    # 17 C tests + 17 Python tests + 5 fault scenarios
```

No third-party packages needed. If `cantools` happens to be installed, the DBC reader cross-checks its own parse against it and refuses to continue on any disagreement.

Example output:

```
MESSAGE         ID       CYCLE    EXPECTED  SENT    VERDICT
ESP_Speed       0x1A0    20 ms   500       500     PASS
Engine_Data     0x2B0    20 ms   500       500     PASS
Body_Status     0x3C0    100 ms  100       100     PASS

PROTECTION
  frames stamped and verified     1100
  frames failing verification     0
OVERALL  PASS
```

### The claim, in one table

Every row is produced by `make fault-matrix`, and **asserted** by
`make test-integration` — a printed table is not a test, so the mapping is
verified rather than displayed. Inject a fault, and the DUT raises exactly the
matching diagnostic trouble code — and nothing else.

```
SCENARIO       FAULT                        BENCH      DUT DTCs LATCHED
-------------------------------------------------------------------------
baseline       none                         PASS       none
silence        silence:1A0:1200             PASS       0x0101 TIMEOUT
bad crc        badcrc:2B0:1200              PASS       0x0102 CRC
frozen cnt     frozen:1A0:1200              PASS       0x0103 COUNTER
implausible    implausible:1A0:1200         PASS       0x0104 RANGE
```

The baseline row is the control. If the fixture raises any DTC when nothing is
wrong, it is lying and no other row can be trusted.

---

## Why a real-time scheduler, specifically

A restbus bench is only useful if the ECU under test believes the bus. Automotive ECUs supervise their inputs: a missing frame raises a timeout DTC, a frozen alive counter looks like a dead sender, a stale CRC looks like corruption. So the bench's own cycle time has to be trustworthy.

The standard restbus guide puts it plainly:

> "On a normal operating system, Python's timing has jitter of its own… and if the ECU under test monitors timing tightly, **use a CAN interface that can send cyclic messages from its own hardware or a real-time system.**"

QNX is that system. `restbench` groups messages into rate classes and runs each class on its own sporadic-scheduled thread with a CPU budget, so protection is not merely "a fast loop" — it is a scheduled guarantee.

---

## How it uses QNX 8.0

Evidence of QNX use, file by file. *(This section is filled in as the target daemon lands; it is written first, on purpose, so the QNX connection is never an afterthought.)*

| QNX feature | Where | What it does here |
|---|---|---|
| `SCHED_SPORADIC` budgets | `src/restbusd/sched.c` | One thread per rate class, each with its own CPU budget and replenishment period, so the 100 ms class cannot delay the 20 ms class. The report prints whether the policy was actually granted. |
| Resource manager (`dispatch_create`, `resmgr_attach`, `io_devctl`) | `src/restbusd/main.c` | `/dev/restbus` — the bench is controlled and inspected as files, the QNX idiom |
| Native message passing | `src/restbusd/` ↔ `src/dut/` | Bench and DUT are separate processes; the transport swap to `MsgSend`/`MsgReceive` is step 7 of the port |
| Shared memory (`/dev/shmem`) | `src/restbusd/can_virtual.c` | The virtual CAN bus: a process-shared ring so both processes see the same frames with no CAN hardware |
| QNX CAN DDK (`libcan`) | `src/restbusd/can_libcan.c` | Optional transport for a real controller; documented stub, not claimed working |

Build and run instructions state the QNX version, the target, and the toolchain explicitly — see [docs/BUILD.md](docs/BUILD.md).

---

## Repository layout

```
dbc/restbench.dbc                vehicle network definition — the single source of truth
tools/gen_frames.py              generates src/restbusd/frames.h from the DBC

host/restbench/db.py             minimal DBC reader (cross-checks against cantools)
host/restbench/protection.py     CRC-8 SAE J1850 + alive counter, reference implementation
host/restbench/sim.py            host-side simulation of the cyclic senders
host/restctl.py                  the host CLI
host/tests/                      Python test suite

src/restbusd/sched.c             one SCHED_SPORADIC thread per rate class
src/restbusd/main.c              resource manager: /dev/restbus
src/restbusd/can_virtual.c       virtual CAN bus (process-shared memory)
src/restbusd/can_libcan.c        optional real-CAN transport (documented stub)
src/restbusd/protection.c        CRC + counter, must match protection.py bit-for-bit
src/restbusd/state.c             evidence counters and fault logic
src/restbusd/report.c            the PASS/FAIL report
src/restbusd/host_test.c         proves the C matches the Python reference
src/dut/dut.c                    the ECU under test: raises DTCs on injected faults

tests/test_integration.py        asserts the fault-to-DTC mapping (not just prints it)
scripts/fault_matrix.sh          runs all five scenarios and prints the table
docs/BUILD.md                    host build, QNX build, QEMU target
docs/EVIDENCE.md                 what is claimed and what is explicitly not
Makefile                         make host / make test / make fault-matrix
```

---

## The protection rules

Written down because two implementations must agree bit-for-bit, and because
this is the part that silently goes wrong:

```
CRC-8/SAE-J1850      poly 0x1D, init 0xFF, xorout 0xFF, MSB-first (NOT reflected)
Frame layout         bytes 0..5  signal payload
                     byte  6     low nibble = alive counter, 4-bit, wraps at 16
                     byte  7     CRC-8 over bytes 0..6
Known answer         crc8(b"123456789") == 0x4B
```

The known-answer test is in `host/tests/test_protection.py`. It is there because a *reflected* implementation with poly `0x1D` or `0xB8` returns `0xF5` or `0x68` instead of `0x4B` — plausible-looking numbers that agree with nothing.

---

## Licence

MIT. See [LICENSE](LICENSE).

## Status and scope

**Working today, on the host:** DBC → rate classes → protected frames → fault
injection → DUT supervision → verified evidence. Three test suites: 17 C tests and
17 Python tests proving the two implementations of the protection rules agree
bit-for-bit, plus 5 integration scenarios asserting that each injected fault
produces exactly one diagnostic code on exactly one message.

**Pending:** the QNX target build. The scheduling code compiles and runs
off-target on `SCHED_RR`; on QNX 8.0 it requests `SCHED_SPORADIC` and the report
states which policy was actually granted. The target run is the submission
evidence and it has not been produced yet.

**Deliberately out of scope:** a GUI, CAN FD beyond 8 bytes, LIN, FlexRay,
multiplexed signals, physical CAN layer behaviour, and any AI/ML component.

**Known limitations, stated rather than hidden:**

- `/dev/restbus/report` is registered but does not yet serve content; the report
  goes to stdout or to `--report PATH`.
- `can_libcan.c` is a stub that reports itself unavailable and falls back to the
  virtual bus.
- The virtual transport is a shared-memory ring: no arbitration, no bit timing,
  no error frames. The real-time claim is about scheduling, not the bus.
