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

## 3 · Create the target virtual machine

**Read this before downloading an image.** The prebuilt
`com.qnx.qnx800.quickstart.qemu` package is **Ubuntu-only** and will not help on a
Windows host. The supported combinations for QNX's own image generator are:

| Image type | Host OS | Guest architecture |
|---|---|---|
| `--type=vmware` | Windows | x86-64 |
| `--type=vbox` | Windows | x86-64 |
| `--type=qemu` | Ubuntu | x86-64, AArch64 |

So on **Windows**, use VirtualBox or VMware — not QEMU. On **Linux/WSL Ubuntu**,
`--type=qemu` is the right choice.

Windows with VirtualBox (free, most reliable):

```bat
REM in a cmd window, with the SDP environment loaded
C:\Users\%USERNAME%\qnx800\qnxsdp-env.bat

mkdir %USERPROFILE%\qnx-vm
cd %USERPROFILE%\qnx-vm
mkqnximage --type=vbox
mkqnximage --run
```

Then, from a second cmd window in the same folder:

```bat
mkqnximage --getip
```

Linux / WSL Ubuntu with QEMU:

```sh
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnx-target && cd ~/qnx-target
~/qnx800/host/common/mkqnximage/qemu/check-net
mkqnximage --type=qemu --arch=x86_64
mkqnximage --run
mkqnximage --getip
```

Either way the image ships users whose passwords match their usernames
(`root`/`root`, `qnxuser`/`qnxuser`). You cross-compile on the host and `scp` the
binaries to the target — you do not need a compiler inside the guest.

---

## 4 · Target build

Cross-compile **on the host**, not inside the guest.

### Linux / WSL

```sh
source ~/qnx800/qnxsdp-env.sh
make target
```

### Windows (cmd, after `qnxsdp-env.bat`)

`make` may not be available, so compile directly. Both commands are the same as
what the Makefile does for `make target`:

```bat
qcc -Vgcc_ntox86_64 -std=c11 -O2 -o restbusd ^
  src\restbusd\main.c src\restbusd\sched.c src\restbusd\report.c ^
  src\restbusd\state.c src\restbusd\protection.c ^
  src\restbusd\can_virtual.c src\restbusd\can_libcan.c -lsocket

qcc -Vgcc_ntox86_64 -std=c11 -O2 -o dut ^
  src\dut\dut.c src\restbusd\protection.c src\restbusd\can_virtual.c -lsocket
```

If the linker complains about `shm_open`, add `-lrt` to both lines.

### Deploy

```sh
scp restbusd dut root@<target-ip>:/tmp/
```

Note the QNX porting details this code already handles, and which account for
most "it links on Linux but not on QNX" failures:

- **No `-lpthread`.** pthreads live in libc on QNX. Adding it is a link error.
- **`-lsocket`** is required; it is in the Makefile's `LDFLAGS_TARGET`.
- **`_GNU_SOURCE` guards** are already in place for `clock_nanosleep`.
- **Shared memory** goes through `/dev/shmem`; `shm_open` works, but `rename()`
  does not behave the way it does under Linux — the code avoids it.

---

## 5 · Run on the target

On the target (via the `mkqnximage --run` console, or `ssh root@<target-ip>`):

```sh
cd /tmp
./dut --duration 3000 &
sleep 1
./restbusd --duration 3000
```

**They must run concurrently, and the DUT must outlast the bench.** If you run the
DUT to completion and *then* start the bench, the DUT has already exited and has
seen nothing — every message will report `never seen` and the run proves nothing.
For a longer demo window:

```sh
./dut --duration 7000 &      # DUT lives 7 s
sleep 1                      # give it a moment to start
./restbusd --duration 6000   # bench runs inside that window
```

Two terminals works better for a recording: DUT in the foreground of one, bench in
the other. The diagnostic codes then appear live at the moment of injection
instead of in a summary. Use `--duration` on both so neither outruns the other.

What to check in the output:

- `SCHED_SPORADIC granted   YES` — if this says NO, the thread lacked privilege.
  Run as root, or apply `src/secpol/restbusd.secpol`.
- `deadline misses observed 0`
- every bench row `PASS`
- the DUT's summary showing the expected DTC for the fault you injected

That output is the submission evidence. Capture it verbatim.

### Fault scenarios

```sh
./restbusd --duration 3000 --fault silence:1A0:1200
./restbusd --duration 3000 --fault badcrc:2B0:1200
./restbusd --duration 3000 --fault frozen:1A0:1200
./restbusd --duration 3000 --fault implausible:1A0:1200
```

Or run the whole matrix:

```sh
sh scripts/fault_matrix.sh
```

On Windows there is no `sh`; run the four commands above by hand and compare the
DUT summary each time.

---

## 6 · Resource-manager mode

Without `--duration`, `restbusd` stays resident and serves `/dev/restbus`. This
is the mode that demonstrates it is a resource manager rather than a timed
program:

```sh
./restbusd &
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
