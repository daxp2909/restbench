# Build and run

Two builds from one source tree. The host build needs nothing but a C compiler;
the target build needs QNX SDP 8.0.

| | Host build | Target build |
|---|---|---|
| Compiler | `cc` / `gcc` / `clang` | `qcc -Vgcc_ntox86_64` |
| Scheduler | `SCHED_RR` (fallback) | `SCHED_SPORADIC` |
| Transport | shared-memory ring | shared-memory ring, or libcan |
| Purpose | develop, test, produce the fault matrix | **submission evidence** |

State the target explicitly in anything you publish — version, architecture and
toolchain. Judges look for it.

---

## 1 · Host build (any Linux, WSL, or macOS)

Requires a C11 compiler and a POSIX shell. No third-party libraries.

```sh
make host
make test        # 17/17 C protection tests
make test-py     # Python reference tests
make fault-matrix
```

Expected:

```
17/17 passed
...
SCENARIO       FAULT                        BENCH      DUT DTCs LATCHED
baseline       none                         PASS       none
silence        silence:1A0:1200             PASS       0x0101 TIMEOUT
bad crc        badcrc:2B0:1200              PASS       0x0102 CRC
frozen cnt     frozen:1A0:1200              PASS       0x0103 COUNTER
implausible    implausible:1A0:1200         PASS       0x0104 RANGE
```

If the baseline row shows any DTC, stop and report it — the fixture is broken and
no other row means anything.

### On Windows

The target build is QNX anyway, and the host build is only for development. Use
**WSL** (`wsl --install`, then Ubuntu) rather than trying to build under MSVC.
The Makefile and scripts assume a POSIX shell.

If you want to run *something* natively in PowerShell with no WSL, the Python
harness works as-is:

```powershell
python host\restctl.py selftest
python host\restctl.py sim --seconds 10
```

That gives you the DBC, the protection rules and the rate-class model, but not
the C binaries or the DUT.

---

## 2 · QNX licence and SDP

1. Create a myQNX account.
2. Request the **QNX Everywhere** non-commercial licence.
3. In **myQNX License Manager**: accept the licence, then **deploy it to your own
   account as a user**. Skipping the deploy step means QNX Software Center
   authenticates and then refuses to install anything.
4. Install **QNX Software Development Platform 8.0** and the x86_64 target.
5. Source the environment in every shell you build from:

```sh
source ~/qnx800/qnxsdp-env.sh
```

Verify:

```sh
qcc -Vgcc_ntox86_64 --version
```

---

## 3 · QEMU target

Boot the QNX 8.0 x86_64 quickstart image. One way is the QSTI flow from the QNX
codelab; the practical requirement is simply a running QNX 8.0 guest you can
copy files to and run commands in.

Get your binaries onto the guest with either:

```sh
# from the host, if you have an ssh/scp path into the guest
scp build/restbusd target:/tmp/
```

or rebuild inside the guest after copying the source tree across.

---

## 4 · Target build

On the guest, in the repo root:

```sh
source ~/qnx800/qnxsdp-env.sh
make target
```

This produces `build/restbusd_target` and `build/dut_target`.

Note the QNX porting details this code already handles, and which account for
most "it links on Linux but not on QNX" failures:

- **No `-lpthread`.** pthreads live in libc on QNX. Adding it is a link error.
- **`-lsocket`** is required; it is in the Makefile's `LDFLAGS_TARGET`.
- **`_GNU_SOURCE` guards** are already in place for `clock_nanosleep`.
- **Shared memory** goes through `/dev/shmem`; `shm_open` works, but `rename()`
  does not behave the way it does under Linux — the code avoids it.

---

## 5 · Run on the target

```sh
./build/dut_target --duration 3000 &
sleep 1
./build/restbusd_target --duration 3000
```

What to check in the output:

- `SCHED_SPORADIC granted   YES` — if this says NO, the thread lacked privilege.
  Run as root, or apply `src/secpol/restbusd.secpol`.
- `deadline misses observed 0`
- every bench row `PASS`
- the DUT's summary showing the expected DTC for the fault you injected

That output is the submission evidence. Capture it verbatim.

### Fault scenarios

```sh
./build/restbusd_target --duration 3000 --fault silence:1A0:1200
./build/restbusd_target --duration 3000 --fault badcrc:2B0:1200
./build/restbusd_target --duration 3000 --fault frozen:1A0:1200
./build/restbusd_target --duration 3000 --fault implausible:1A0:1200
```

Or run the whole matrix:

```sh
sh scripts/fault_matrix.sh
```

---

## 6 · Resource-manager mode

Without `--duration`, `restbusd` stays resident and serves `/dev/restbus`. This
is the mode that demonstrates it is a resource manager rather than a timed
program:

```sh
./build/restbusd_target &
cat /dev/restbus/report
```

**Known limitation, stated rather than hidden:** in this milestone
`/dev/restbus/report` is registered but serves through `iofunc_read_default`, so
it returns nothing useful yet. The report is printed to stdout and can be written
with `--report PATH`. Serving it through `io_read` needs an OCB-backed buffer and
is the next task. Do not claim it works until it does.

---

## 7 · Optional: real CAN via libcan

`src/restbusd/can_libcan.c` is a stub. It compiles to "unavailable" off-target
and falls back to the virtual bus. Filling it in needs a target with a CAN
controller, which the QEMU image does not have. Leave it as a documented stretch
goal.

---

## 8 · Architecture note for the port

The bench and the DUT are already separate processes sharing the virtual bus, so
the shape matches the target. The remaining work is replacing the shared-memory
ring with the resource manager's `/dev/restbus/frames` node so the two talk over
QNX messaging rather than shared memory. That is step 7 in the plan and it is a
transport swap — nothing above the transport interface changes.
