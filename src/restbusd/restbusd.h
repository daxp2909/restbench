/*
 * restbusd.h — shared state for the restbus daemon.
 *
 * Deliberately plain C: one global state struct and functions that touch it.
 * No clever indirection, because the interesting part of this project is the
 * scheduling and the protection fields, not the plumbing.
 */

#ifndef RESTBENCH_RESTBUSD_H
#define RESTBENCH_RESTBUSD_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "can_transport.h"
#include "frames.h"

#define RB_MAX_TOKENS 65536

/* Per-frame evidence counters. This is what the report prints. */
typedef struct {
    uint64_t expected;      /* how many the cycle time says we owe */
    uint64_t sent;          /* how many we actually transmitted */
    uint64_t errors;        /* transport failures */
    uint64_t skipped;       /* deliberately suppressed by a fault scenario */
    uint64_t corrupted;     /* CRC deliberately broken */
    uint64_t frozen;        /* alive counter deliberately held constant */
    uint64_t implausible;   /* signal deliberately driven out of range */
    uint8_t  counter;       /* current alive counter */
} rb_frame_stats_t;

/* A fault-injection scenario: what the bench does to prove the DUT reacts. */
typedef enum {
    RB_FAULT_NONE = 0,
    RB_FAULT_SILENCE,        /* stop sending one message entirely */
    RB_FAULT_BAD_CRC,        /* keep sending, corrupt the CRC byte */
    RB_FAULT_FROZEN_COUNTER, /* keep the alive counter constant */
    RB_FAULT_IMPLAUSIBLE,    /* send an out-of-range signal value */
    RB_FAULT_BURST          /* send one message far too often */
} rb_fault_t;

typedef struct {
    rb_fault_t kind;
    uint32_t   target_frame_id;
    int        duration_ms;
    uint64_t   expires_ns;      /* 0 = never */
} rb_scenario_t;

typedef struct {
    /* lifecycle */
    volatile bool      should_stop;
    pthread_t          threads[RB_MAX_CLASSES];
    int                thread_count;

    /* transport */
    rb_transport_t    *transport;

    /* evidence */
    rb_frame_stats_t   stats[RB_MAX_FRAMES];
    unsigned long      policies_seen;   /* bitmask of policies actually granted */
    uint64_t           deadline_misses;

    /* faults */
    rb_scenario_t      scenario;

    /* run bookkeeping */
    uint64_t           run_start_ns;
    int                duration_ms;
} rb_state_t;

extern rb_state_t rb_state;

/* time */
uint64_t rb_monotonic_ns(void);

/* lifecycle */
void rb_state_init(rb_transport_t *transport);
void rb_state_request_stop(void);
int  rb_state_running(void);

/* per-frame helpers, called from the class threads */
uint8_t rb_state_bump_counter(int frame_index);
void    rb_state_fill_payload(uint32_t frame_id, uint8_t *payload);
void    rb_state_note_sent(int frame_index, bool ok);
void    rb_state_note_expected(int frame_index);
void    rb_state_note_policy(int policy);

/* fault handling */
bool rb_fault_should_skip(uint32_t frame_id);
bool rb_fault_should_corrupt(uint32_t frame_id);
bool rb_fault_should_freeze(uint32_t frame_id);
int  rb_fault_arm(rb_fault_t kind, uint32_t frame_id, int duration_ms);
void rb_fault_clear(void);

/* scheduler */
int rb_sched_start(void);
void rb_sched_join(void);

/* evidence */
void rb_report_print(void);
int  rb_report_write(const char *path);

#endif /* RESTBENCH_RESTBUSD_H */
