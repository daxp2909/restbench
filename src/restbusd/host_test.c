/*
 * host_test.c — prove the C protection code matches the Python reference.
 *
 * Build and run on your PC. No QNX needed:
 *
 *     cc -Wall -Wextra -O2 -std=c11 -o host_test \
 *        src/restbusd/protection.c src/restbusd/host_test.c
 *     ./host_test
 *
 * On Windows with MSVC cl.exe:
 *     cl /W4 /std:c11 protection.c host_test.c /Fe:host_test.exe
 *
 * This is the cheapest possible insurance. The CRC is the one thing in this
 * project that can be wrong in a way nobody notices, so it gets a test that
 * runs everywhere.
 */

#include "protection.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(bool condition, const char *name)
{
    if (condition) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        failures++;
    }
}

static void test_known_answer(void)
{
    /* THE test. Canonical CRC-8/SAE-J1850 check value. */
    static const uint8_t check_str[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    uint8_t got = rb_crc8(check_str, sizeof check_str);

    printf("     crc8(\"123456789\") = 0x%02X (want 0x4B)\n", got);
    check(got == 0x4B, "known answer 0x4B");
    check(rb_crc8_table(check_str, sizeof check_str) == 0x4B, "known answer 0x4B via table");
}

static void test_empty_and_single(void)
{
    check(rb_crc8(NULL, 0) == 0x00, "empty input -> 0x00");
    {
        const uint8_t zero = 0x00;
        check(rb_crc8(&zero, 1) == 0x3B, "single 0x00 -> 0x3B");
    }
}

static void test_table_matches_bitwise(void)
{
    /* Deterministic pseudo-random payloads; both paths must agree always. */
    uint32_t state = 12345u;
    uint8_t  payload[7];
    int      agree = 1;

    for (int round = 0; round < 20000 && agree; round++) {
        for (int i = 0; i < 7; i++) {
            state = state * 1103515245u + 12345u;
            payload[i] = (uint8_t)(state >> 16);
        }
        if (rb_crc8(payload, 7) != rb_crc8_table(payload, 7))
            agree = 0;
    }
    check(agree, "table == bitwise over 20000 payloads");
}

static void test_counter_wrap(void)
{
    check(rb_next_counter(0) == 1, "next_counter(0) == 1");
    check(rb_next_counter(14) == 15, "next_counter(14) == 15");
    check(rb_next_counter(15) == 0, "next_counter(15) == 0");
    check(rb_counter_advanced(15, 0), "counter_advanced(15,0)");
    check(!rb_counter_advanced(3, 5), "gap detected");
    check(!rb_counter_advanced(3, 3), "frozen counter detected");
}

static void test_stamp_verify(void)
{
    int all_ok = 1;

    for (uint8_t counter = 0; counter < RB_COUNTER_MAX; counter++) {
        uint8_t     frame[RB_DLC] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0, 0 };
        const char *why = NULL;

        rb_stamp(frame, counter);

        if (!rb_verify(frame, &why) || rb_read_counter(frame) != counter)
            all_ok = 0;
    }
    check(all_ok, "stamp/verify round trip for all 16 counter values");
}

static void test_crc_covers_seven_bytes(void)
{
    uint8_t frame[RB_DLC] = { 0x88, 0x13, 0x88, 0x13, 0x88, 0x13, 0, 0 };
    rb_stamp(frame, 7);

    /* The value produced by the Python reference for this exact frame. */
    printf("     ESP_Speed frame crc = 0x%02X (python reference: 0x93)\n", frame[RB_CRC_BYTE]);
    check(frame[RB_CRC_BYTE] == 0x93, "matches python reference for ESP_Speed frame");
}

static void test_corruption_detected(void)
{
    int caught = 1;

    for (int i = 0; i < 7; i++) {
        uint8_t     frame[RB_DLC] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0, 0 };
        const char *why = NULL;

        rb_stamp(frame, 4);
        frame[i] ^= 0xFFu;

        if (rb_verify(frame, &why))
            caught = 0;
    }
    check(caught, "single-byte corruption caught in bytes 0..6");

    {
        uint8_t     frame[RB_DLC] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0, 0 };
        const char *why = NULL;

        rb_stamp(frame, 4);
        frame[RB_CRC_BYTE] ^= 0xFFu;
        check(!rb_verify(frame, &why), "corrupted CRC byte rejected");
        check(strcmp(why, "crc mismatch") == 0, "rejection reason is 'crc mismatch'");
    }
}

int main(void)
{
    printf("restbench C protection self-test\n\n");

    test_known_answer();
    test_empty_and_single();
    test_table_matches_bitwise();
    test_counter_wrap();
    test_stamp_verify();
    test_crc_covers_seven_bytes();
    test_corruption_detected();

    printf("\n%s\n", failures == 0 ? "ALL PASS" : "FAILURES PRESENT");
    return failures == 0 ? 0 : 1;
}
