#!/bin/sh
# fault_matrix.sh — run every fault scenario and print the evidence table.
#
# This is the script that produces the numbers quoted in the README and in the
# Devpost submission. Run it on the host for development and on the QNX target
# for the submission evidence: the output format is identical, so the two are
# directly comparable.
#
# Usage:  sh scripts/fault_matrix.sh [duration_ms]

set -eu

DURATION=${1:-3000}
BUILD=$(dirname "$0")/../build
BUS=/dev/shm/restbench_bus

if [ ! -x "$BUILD/restbusd" ] || [ ! -x "$BUILD/dut" ]; then
    echo "build first:  make host" >&2
    exit 1
fi

# One scenario per line: label then the --fault argument (empty = baseline).
run_case() {
    label=$1
    fault=$2

    rm -f "$BUS"

    if [ -z "$fault" ]; then
        "$BUILD/dut" --duration "$DURATION" > /tmp/rb_dut.log 2>&1 &
        sleep 0.3
        "$BUILD/restbusd" --duration "$DURATION" > /tmp/rb_bench.log 2>&1 || true
    else
        "$BUILD/dut" --duration "$DURATION" > /tmp/rb_dut.log 2>&1 &
        sleep 0.3
        "$BUILD/restbusd" --duration "$DURATION" --fault "$fault" > /tmp/rb_bench.log 2>&1 || true
    fi
    wait

    verdict=$(grep -c "OVERALL.*PASS" /tmp/rb_bench.log || true)
    dtcs=$(grep -E "0x01[0-9][0-9]" /tmp/rb_dut.log | sed -n 's/.*\(0x01[0-9][0-9] [A-Z]*\).*/\1/p' | sort -u | tr '\n' ' ')
    [ -z "$dtcs" ] && dtcs="none"

    printf "%-14s %-28s %-10s %s\n" \
        "$label" "${fault:-none}" \
        "$([ "$verdict" -ge 1 ] && echo PASS || echo FAIL)" "$dtcs"
}

echo
echo "restbench — fault matrix — ${DURATION} ms per case"
echo "-------------------------------------------------------------------------"
printf "%-14s %-28s %-10s %s\n" "SCENARIO" "FAULT" "BENCH" "DUT DTCs LATCHED"
echo "-------------------------------------------------------------------------"

run_case "baseline"   ""
run_case "silence"    "silence:1A0:1200"
run_case "bad crc"    "badcrc:2B0:1200"
run_case "frozen cnt" "frozen:1A0:1200"
run_case "implausible" "implausible:1A0:1200"

echo "-------------------------------------------------------------------------"
echo
echo "Each fault should produce exactly one DTC on exactly one message."
echo "A baseline that produces any DTC means the fixture is lying; investigate"
echo "before trusting any other row."
