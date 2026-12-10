/*
 * protection.h — alive counter + CRC-8 SAE J1850 for restbench.
 *
 * This must agree bit-for-bit with host/restbench/protection.py. The host
 * Python implementation is the reference; host_test.c compiles this file on a
 * normal PC and diffs it against known answers, so a mistake here is caught
 * before it ever reaches the QNX target.
 *
 * Layout convention (bytes 0..7):
 *   [0..5]  signal payload
 *   [6]     low nibble = alive counter (4 bit, wraps at 16)
 *   [7]     CRC-8 over bytes 0..6
 */

#ifndef RESTBENCH_PROTECTION_H
#define RESTBENCH_PROTECTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RB_DLC           8
#define RB_COUNTER_BYTE  6
#define RB_CRC_BYTE      7
#define RB_COUNTER_MASK  0x0Fu
#define RB_COUNTER_MAX   16

/* CRC-8/SAE-J1850: poly 0x1D, init 0xFF, xorout 0xFF, MSB-first (NOT reflected).
 * Known answer: crc8("123456789") == 0x4B. */
uint8_t rb_crc8(const uint8_t *data, size_t len);

/* Fast table-driven variant; must return the same value as rb_crc8() always. */
uint8_t rb_crc8_table(const uint8_t *data, size_t len);

/* Advance a 4-bit counter, 15 -> 0. */
uint8_t rb_next_counter(uint8_t counter);

/* Fill in counter and CRC for an 8-byte frame. Returns frames written. */
void rb_stamp(uint8_t frame[RB_DLC], uint8_t counter);

/* Read the alive counter out of a frame. */
uint8_t rb_read_counter(const uint8_t frame[RB_DLC]);

/* Verify counter/CRC. Returns true when valid; *why gets a static reason. */
bool rb_verify(const uint8_t frame[RB_DLC], const char **why);

/* True when `now` is exactly `previous + 1` (mod 16) — catches freezes and gaps. */
bool rb_counter_advanced(uint8_t previous, uint8_t now);

#endif /* RESTBENCH_PROTECTION_H */
