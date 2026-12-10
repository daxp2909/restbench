/*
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

#define RB_MAX_FRAMES    4
#define RB_MAX_CLASSES   3

/* One cyclic message the bench transmits. */
typedef struct {
    const char *name;
    uint32_t    frame_id;
    uint16_t    cycle_ms;
    uint8_t     dlc;
    uint8_t     counter_byte;   /* byte holding the alive counter */
    uint8_t     crc_byte;       /* byte holding the CRC */
    uint8_t     sender_is_bench;/* 0 when the DUT owns this frame */
} rb_frame_t;

/* One rate class: a set of frames sharing a period, run on its own thread. */
typedef struct {
    const char *name;
    uint32_t    period_ms;
    int         first;          /* index into RB_FRAMES */
    int         count;
} rb_class_t;

/* Generated from restbench.dbc: 4 cyclic frames in 3 rate classes */
static const rb_frame_t RB_FRAMES[] = {
    { "ESP_Speed", 0x1A0u, 20u, 8u, 6u, 7u, 1u },
    { "Engine_Data", 0x2B0u, 20u, 8u, 6u, 7u, 1u },
    { "DUT_Status", 0x500u, 50u, 8u, 6u, 7u, 0u },
    { "Body_Status", 0x3C0u, 100u, 8u, 6u, 7u, 1u },
};

static const rb_class_t RB_CLASSES[] = {
    { "20ms", 20u, 0, 2 },  /* ESP_Speed, Engine_Data */
    { "50ms", 50u, 2, 1 },  /* DUT_Status */
    { "100ms", 100u, 3, 1 },  /* Body_Status */
};

#endif /* RESTBENCH_FRAMES_H */
