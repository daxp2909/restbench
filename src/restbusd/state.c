/*
 * state.c — the bench's evidence record and fault logic.
 *
 * Everything the report prints comes from here. The rule followed throughout:
 * count what happened, never estimate what should have happened. A number in
 * this file is either incremented when something occurs or it is zero.
 */

#include <string.h>
#include <time.h>

#include "protection.h"
#include "restbusd.h"

rb_state_t rb_state;

/* Declared before first use; QNX has no clock_gettime_nsec_monotonic(). */
uint64_t rb_monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void rb_state_init(rb_transport_t *transport)
{
    memset(&rb_state, 0, sizeof rb_state);
    rb_state.transport  = transport;
    rb_state.should_stop = false;
    rb_state.scenario.kind = RB_FAULT_NONE;
    rb_state.run_start_ns = rb_monotonic_ns();
}

void rb_state_request_stop(void)
{
    rb_state.should_stop = true;
}

int rb_state_running(void)
{
    return rb_state.should_stop ? 0 : 1;
}

uint8_t rb_state_bump_counter(int frame_index)
{
    uint8_t *counter = &rb_state.stats[frame_index].counter;
    *counter = rb_next_counter(*counter);
    return *counter;
}

void rb_state_note_expected(int frame_index)
{
    rb_state.stats[frame_index].expected++;
}

void rb_state_note_sent(int frame_index, bool ok)
{
    if (ok)
        rb_state.stats[frame_index].sent++;
    else
        rb_state.stats[frame_index].errors++;
}

void rb_state_note_policy(int policy)
{
    /* Bitmask of policies the kernel actually granted. If SCHED_SPORADIC were
     * refused, bit (1<<SCHED_SPORADIC) would be absent and the report says so
     * rather than quietly implying a real-time guarantee it did not get. */
    rb_state.policies_seen |= (1ul << policy);
}

/*
 * Signal payloads.
 *
 * Fixed, plausible values: 50.00 km/h, 1500 rpm, 90 degC coolant, 20 % throttle,
 * 22 degC outside, doors closed. Deterministic on purpose — a bench that
 * wanders is harder to reason about when a DUT misbehaves, and determinism is
 * what lets the DUT assert exact ranges.
 */
void rb_state_fill_payload(uint32_t frame_id, uint8_t *payload)
{
    switch (frame_id) {
    case 0x1A0: {                   /* ESP_Speed: 50.00 km/h, factor 0.01 */
        uint16_t raw = (uint16_t)(50.00 / 0.01);
        payload[0] = (uint8_t)(raw & 0xFF);
        payload[1] = (uint8_t)(raw >> 8);
        payload[2] = payload[0];
        payload[3] = payload[1];
        payload[4] = payload[0];
        payload[5] = payload[1];
        break;
    }
    case 0x2B0: {                   /* Engine_Data: 1500 rpm, factor 0.25 */
        uint16_t raw = (uint16_t)(1500 / 0.25);
        payload[0] = (uint8_t)(raw & 0xFF);
        payload[1] = (uint8_t)(raw >> 8);
        payload[2] = (uint8_t)(90 + 40);        /* offset -40 */
        payload[3] = (uint8_t)(int)(20 / 0.4);  /* 20 % */
        break;
    }
    case 0x3C0:                     /* Body_Status: doors closed, 22 degC */
        payload[0] = 0x00;
        payload[1] = (uint8_t)(int)((22 + 40) / 0.5);
        break;
    default:
        break;
    }

    /* Implausible-value fault: push the first signal far out of range so a DUT
     * doing range checking should raise a DTC. */
    if (rb_state.scenario.kind == RB_FAULT_IMPLAUSIBLE
        && rb_state.scenario.target_frame_id == frame_id) {
        payload[0] = 0xFF;
        payload[1] = 0xFF;
    }
}

/* ---------------------------------------------------------------- faults */

/*
 * Each of these both answers the scheduler's question and records that it did.
 * Recording is the point: a fault scenario that leaves no trace in the report
 * is indistinguishable from a bench that silently did nothing, which is exactly
 * the failure mode this project is supposed to catch.
 */
static int frame_index_for(uint32_t frame_id)
{
    for (unsigned i = 0; i < sizeof RB_FRAMES / sizeof RB_FRAMES[0]; i++)
        if (RB_FRAMES[i].frame_id == frame_id)
            return (int)i;
    return -1;
}

static bool scenario_active(rb_fault_t kind, uint32_t frame_id)
{
    return rb_state.scenario.kind == kind
        && rb_state.scenario.target_frame_id == frame_id;
}

/* Has the armed fault expired? Checked on every query, so a duration of N ms
 * actually ends after N ms instead of running until the process exits. */
static bool scenario_expired(void)
{
    uint64_t expires = rb_state.scenario.expires_ns;
    if (expires == 0)
        return false;
    if (rb_monotonic_ns() >= expires) {
        rb_fault_clear();
        return true;
    }
    return false;
}

bool rb_fault_should_skip(uint32_t frame_id)
{
    int idx;

    if (scenario_expired() || !scenario_active(RB_FAULT_SILENCE, frame_id))
        return false;

    idx = frame_index_for(frame_id);
    if (idx >= 0)
        rb_state.stats[idx].skipped++;
    return true;
}

bool rb_fault_should_corrupt(uint32_t frame_id)
{
    int idx;

    if (scenario_expired() || !scenario_active(RB_FAULT_BAD_CRC, frame_id))
        return false;

    idx = frame_index_for(frame_id);
    if (idx >= 0)
        rb_state.stats[idx].corrupted++;
    return true;
}

bool rb_fault_should_freeze(uint32_t frame_id)
{
    int idx;

    if (scenario_expired() || !scenario_active(RB_FAULT_FROZEN_COUNTER, frame_id))
        return false;

    idx = frame_index_for(frame_id);
    if (idx >= 0)
        rb_state.stats[idx].frozen++;
    return true;
}

int rb_fault_arm(rb_fault_t kind, uint32_t frame_id, int duration_ms)
{
    if (kind != RB_FAULT_NONE) {
        bool known = false;
        for (unsigned i = 0; i < sizeof RB_FRAMES / sizeof RB_FRAMES[0]; i++)
            if (RB_FRAMES[i].frame_id == frame_id)
                known = true;
        if (!known)
            return -1;                  /* unknown frame: refuse, do not guess */
    }

    rb_state.scenario.kind            = kind;
    rb_state.scenario.target_frame_id = frame_id;
    rb_state.scenario.duration_ms     = duration_ms;
    rb_state.scenario.expires_ns      = (duration_ms > 0)
        ? rb_monotonic_ns() + (uint64_t)duration_ms * 1000000ull
        : 0;                            /* 0 = runs until cleared */

    if (kind == RB_FAULT_IMPLAUSIBLE) {
        int idx = frame_index_for(frame_id);
        if (idx >= 0)
            rb_state.stats[idx].implausible++;
    }
    return 0;
}

void rb_fault_clear(void)
{
    rb_state.scenario.kind            = RB_FAULT_NONE;
    rb_state.scenario.target_frame_id = 0;
    rb_state.scenario.duration_ms     = 0;
    rb_state.scenario.expires_ns      = 0;
}
