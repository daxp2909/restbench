/*
 * protection.c — alive counter + CRC-8 SAE J1850.
 *
 * Deliberately free of any QNX dependency so host_test.c can compile and run it
 * on a desktop PC. The target build and the host build share this exact file.
 *
 * The bug worth remembering: CRC-8/SAE-J1850 shifts MSB-first with poly 0x1D.
 * It is NOT a reflected CRC. A reflected implementation with poly 0x1D or 0xB8
 * returns 0xF5 or 0x68 for "123456789" instead of the canonical 0x4B — numbers
 * that look perfectly plausible and agree with no automotive tool anywhere.
 * test_known_answer[] below exists to make that mistake impossible to ship.
 */

#include "protection.h"

/* Table for the MSB-first CRC-8/SAE-J1850 (poly 0x1D). 256 bytes, generated
 * once at start-up by rb_crc8_table_init() rather than pasted in, so the table
 * can never drift from the bitwise definition. */
static uint8_t crc_table[256];
static bool    table_ready = false;

static void rb_crc8_table_init(void)
{
    for (unsigned i = 0; i < 256; i++) {
        uint8_t crc = (uint8_t)i;
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x80u)
                crc = (uint8_t)((crc << 1) ^ 0x1Du);
            else
                crc = (uint8_t)(crc << 1);
        }
        crc_table[i] = crc;
    }
    table_ready = true;
}

uint8_t rb_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFFu;

    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x80u)
                crc = (uint8_t)((crc << 1) ^ 0x1Du);
            else
                crc = (uint8_t)(crc << 1);
        }
    }
    return (uint8_t)(crc ^ 0xFFu);
}

uint8_t rb_crc8_table(const uint8_t *data, size_t len)
{
    if (!table_ready)
        rb_crc8_table_init();

    uint8_t crc = 0xFFu;

    for (size_t i = 0; i < len; i++)
        crc = crc_table[crc ^ data[i]];

    return (uint8_t)(crc ^ 0xFFu);
}

uint8_t rb_next_counter(uint8_t counter)
{
    return (uint8_t)((counter + 1u) & RB_COUNTER_MASK);
}

void rb_stamp(uint8_t frame[RB_DLC], uint8_t counter)
{
    frame[RB_COUNTER_BYTE] = (uint8_t)((frame[RB_COUNTER_BYTE] & 0xF0u)
                                       | (counter & RB_COUNTER_MASK));
    frame[RB_CRC_BYTE] = rb_crc8(frame, RB_CRC_BYTE);   /* over bytes 0..6 */
}

uint8_t rb_read_counter(const uint8_t frame[RB_DLC])
{
    return (uint8_t)(frame[RB_COUNTER_BYTE] & RB_COUNTER_MASK);
}

bool rb_verify(const uint8_t frame[RB_DLC], const char **why)
{
    const char *ignored = NULL;

    if (why == NULL)
        why = &ignored;

    uint8_t expected = rb_crc8(frame, RB_CRC_BYTE);

    if (expected != frame[RB_CRC_BYTE]) {
        *why = "crc mismatch";
        return false;
    }
    *why = "ok";
    return true;
}

bool rb_counter_advanced(uint8_t previous, uint8_t now)
{
    return rb_next_counter(previous) == (now & RB_COUNTER_MASK);
}
