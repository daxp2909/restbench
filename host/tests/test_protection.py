"""
Tests for the protection rules and the DBC reader.

Run:  python3 -m pytest host/tests -q      (or: python3 host/tests/run_tests.py)

These tests exist for one reason: the C implementation on the QNX target must
agree with this reference bit-for-bit. If these pass and the C version fails,
the bug is in the C version. That is what makes them worth the two minutes.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from restbench.protection import (  # noqa: E402
    CRC_BYTE,
    COUNTER_BYTE,
    crc8_sae_j1850,
    crc8_sae_j1850_bitwise,
    counter_advanced,
    next_counter,
    read_counter,
    stamp,
    verify,
)

REPO = Path(__file__).resolve().parents[2]
DBC = REPO / "dbc" / "restbench.dbc"


# ------------------------------------------------------------------ known answer

def test_known_answer_4b():
    """
    THE test that matters. CRC-8/SAE-J1850 over b"123456789" is 0x4B.

    This catches the classic mistake: SAE-J1850 shifts MSB-first. A reflected
    implementation with poly 0x1D or 0xB8 gives 0xF5 or 0x68 and looks
    plausible while disagreeing with every real automotive tool.
    """
    assert crc8_sae_j1850(b"123456789") == 0x4B
    assert crc8_sae_j1850_bitwise(b"123456789") == 0x4B


def test_table_matches_bitwise():
    """The fast table and the slow bit-by-bit version must never drift."""
    import random

    rng = random.Random(42)
    for _ in range(5000):
        payload = bytes(rng.randrange(256) for _ in range(7))
        assert crc8_sae_j1850(payload) == crc8_sae_j1850_bitwise(payload)


def test_empty_and_single_byte():
    assert crc8_sae_j1850(b"") == 0x00          # init FF, xorout FF
    assert crc8_sae_j1850(b"\x00") == 0x3B      # init 0xFF, then xorout 0xFF


# ------------------------------------------------------------------ alive counter

def test_counter_wraps_at_16():
    assert next_counter(0) == 1
    assert next_counter(14) == 15
    assert next_counter(15) == 0     # 4-bit field


def test_counter_advanced_detects_gap():
    assert counter_advanced(3, 4)
    assert counter_advanced(15, 0)
    assert not counter_advanced(3, 5)      # a skipped frame
    assert not counter_advanced(3, 3)      # a frozen counter


# ------------------------------------------------------------------ stamp / verify

def _blank() -> bytearray:
    buf = bytearray(8)
    buf[0:6] = bytes([0x11, 0x22, 0x33, 0x44, 0x55, 0x66])
    return buf


def test_stamp_then_verify_all_counters():
    for counter in range(16):
        buf = stamp(_blank(), counter)
        ok, why = verify(bytes(buf))
        assert ok, f"counter {counter} failed: {why}"
        assert read_counter(bytes(buf)) == counter


def test_stamp_overwrites_stale_protection():
    buf = _blank()
    buf[COUNTER_BYTE] = 0xFF          # garbage
    buf[CRC_BYTE] = 0xFF              # garbage
    stamp(buf, 5)
    assert verify(bytes(buf))[0]


def test_crc_covers_only_first_seven_bytes():
    """The CRC must be computed over bytes 0..6, not over itself."""
    buf = stamp(_blank(), 2)
    assert buf[CRC_BYTE] == crc8_sae_j1850(bytes(buf[:CRC_BYTE]))


def test_single_byte_corruption_detected():
    buf = stamp(_blank(), 4)
    for i in range(7):
        broken = bytearray(buf)
        broken[i] ^= 0xFF
        ok, why = verify(bytes(broken))
        assert not ok, f"corruption in byte {i} was not detected"


def test_corrupt_crc_detected():
    buf = stamp(_blank(), 4)
    buf[CRC_BYTE] ^= 0xFF
    ok, why = verify(bytes(buf))
    assert not ok
    assert "crc" in why


def test_wrong_length_rejected():
    ok, why = verify(b"\x00\x01")
    assert not ok
    assert "length" in why


# ------------------------------------------------------------------ the DBC

def test_dbc_parses_with_expected_shape():
    from restbench import db

    database = db.load(DBC, cross_check=False)
    assert set(database.nodes) == {"ESP", "ECM", "BCM", "DUT"}
    assert len(database.messages) == 4
    assert {m.name for m in database.messages} == {
        "ESP_Speed", "Engine_Data", "Body_Status", "DUT_Status",
    }


def test_dbc_cycle_times():
    from restbench import db

    database = db.load(DBC, cross_check=False)
    cycles = {m.name: m.cycle_time_ms for m in database.messages}
    assert cycles == {
        "ESP_Speed": 20, "Engine_Data": 20, "Body_Status": 100, "DUT_Status": 50,
    }


def test_dbc_rate_classes():
    from restbench import db

    database = db.load(DBC, cross_check=False)
    classes = database.rate_classes
    assert list(classes) == [20, 50, 100]
    # sorted by (cycle_time, name)
    assert [m.name for m in classes[20]] == ["ESP_Speed", "Engine_Data"]


def test_every_cyclic_message_has_counter_and_crc():
    from restbench import db

    database = db.load(DBC, cross_check=False)
    for message in database.cyclic:
        assert message.counter_signal is not None, f"{message.name} has no counter"
        assert message.crc_signal is not None, f"{message.name} has no crc"


def test_counter_and_crc_sit_in_bytes_6_and_7():
    """
    The DBC and protection.py must agree on layout. Bit 48 is byte 6,
    bit 56 is byte 7. If someone edits the DBC, this fails loudly.
    """
    from restbench import db

    database = db.load(DBC, cross_check=False)
    for message in database.cyclic:
        counter = message.counter_signal
        crc = message.crc_signal
        assert counter.start_bit // 8 == COUNTER_BYTE, message.name
        assert crc.start_bit // 8 == CRC_BYTE, message.name
        assert counter.length == 4, message.name


def test_cantools_agrees_if_available():
    """Free extra correctness if cantools happens to be installed."""
    from restbench import db

    try:
        import cantools  # noqa: F401
    except ImportError:
        return
    db.load(DBC, cross_check=True)      # raises on any disagreement


if __name__ == "__main__":
    # Tiny runner so this works without pytest installed.
    failures = 0
    tests = [(n, f) for n, f in sorted(globals().items()) if n.startswith("test_")]
    for name, fn in tests:
        try:
            fn()
        except AssertionError as exc:
            failures += 1
            print(f"FAIL {name}: {exc}")
        except Exception as exc:                      # noqa: BLE001
            failures += 1
            print(f"ERROR {name}: {type(exc).__name__}: {exc}")
        else:
            print(f"ok   {name}")
    print(f"\n{len(tests) - failures}/{len(tests)} passed")
    sys.exit(1 if failures else 0)
