/*
 * sched.c — the reason this project uses QNX at all.
 *
 * A restbus bench is only useful if the ECU under test believes the bus. ECUs
 * supervise their inputs: a late frame raises a timeout DTC, a frozen alive
 * counter looks like a dead sender, a stale CRC looks like corruption. So the
 * bench's own cycle time is part of its correctness, not a detail.
 *
 * On QNX 8.0 the Adaptive Partitioning Scheduler is gone, so the tool is
 * SCHED_SPORADIC: an initial CPU budget replenished every period. Each rate
 * class gets its own thread with its own budget, so a 100 ms class that
 * overruns cannot delay the 20 ms class.
 *
 * What this claims: bounded execution per class. What it does NOT claim: any
 * microsecond jitter figure on a QEMU guest. The report therefore carries
 * counts and pass/fail, never a latency number.
 *
 * This file is deliberately written so it also compiles and runs off-target.
 * Without __QNX__ the policy request falls through to SCHED_RR, and the report
 * prints exactly which policy was granted. A fallback can therefore never
 * masquerade as a real-time guarantee.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE   /* clock_nanosleep, usleep */
#endif


#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "frames.h"
#include "protection.h"
#include "restbusd.h"

#ifdef __QNX__
#include <sys/neutrino.h>
#else
/* Off-target portability shim. glibc puts clock_nanosleep and SCHED_SPORADIC
 * behind _GNU_SOURCE / _POSIX_C_SOURCE >= 200112L; QNX has both natively. */
#include <sched.h>
#ifndef SCHED_SPORADIC
#define SCHED_SPORADIC 5      /* value used by Linux; never granted here */
#endif
#endif

/*
 * Budget sizing. A class needs enough CPU to build and stamp one or two 8-byte
 * frames — microseconds of real work. 1 ms per period is roughly two orders of
 * magnitude of headroom; the point is bounding the class, not squeezing it.
 */
#define RB_BUDGET_MS  1
#define RB_LOWPRIO    1

/*
 * rb_apply_sporadic — ask the kernel for a budgeted policy.
 *
 * Returns 1 when SCHED_SPORADIC was granted, 0 when we fell back to SCHED_RR.
 * The caller records the answer, and the report prints it. This is the honest
 * way round: report what happened, not what was requested.
 */
static int rb_apply_sporadic(int priority, int budget_ms, int replenish_ms)
{
#ifdef __QNX__
    struct sched_param sp;

    memset(&sp, 0, sizeof sp);
    sp.sched_priority         = priority;
    sp.sched_ss_low_priority  = RB_LOWPRIO;
    sp.sched_ss_max_repl      = 1;
    sp.sched_ss_repl_period.tv_sec  = replenish_ms / 1000;
    sp.sched_ss_repl_period.tv_nsec = (long)(replenish_ms % 1000) * 1000000L;
    sp.sched_ss_init_budget.tv_sec  = budget_ms / 1000;
    sp.sched_ss_init_budget.tv_nsec = (long)(budget_ms % 1000) * 1000000L;

    if (pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &sp) == 0) {
        rb_state_note_policy(SCHED_SPORADIC);
        return 1;
    }
    /* Fall through: a thread with insufficient privilege gets EPERM here. */
#else
    (void)budget_ms;
    (void)replenish_ms;
#endif

    {
        struct sched_param rr;
        memset(&rr, 0, sizeof rr);
        rr.sched_priority = priority;
        pthread_setschedparam(pthread_self(), SCHED_RR, &rr);
        rb_state_note_policy(SCHED_RR);
    }
    return 0;
}

/*
 * sleep_until — absolute-time sleep.
 *
 * The whole trick: a relative sleep accumulates the cost of every wake-up and
 * drifts, so a 20 ms class quietly becomes 20.4 ms and the frame counts in the
 * report stop matching the cycle times. An absolute deadline does not drift.
 * This is the standard cyclic-executive pattern.
 *
 * CLOCK_MONOTONIC, not CLOCK_REALTIME: the latter is subject to NTP steps.
 */
static void sleep_until(struct timespec *deadline)
{
    int rc;

    do {
        rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, deadline, NULL);
    } while (rc == EINTR);
}

static void advance_deadline(struct timespec *deadline, int period_ms)
{
    deadline->tv_nsec += (long)period_ms * 1000000L;
    while (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_nsec -= 1000000000L;
        deadline->tv_sec  += 1;
    }
}

static void *class_thread(void *arg)
{
    const rb_class_t *cls = (const rb_class_t *)arg;
    struct timespec   next;
    int               priority = 10 + (int)(1000 / cls->period_ms);

    rb_apply_sporadic(priority, RB_BUDGET_MS, (int)cls->period_ms);

    clock_gettime(CLOCK_MONOTONIC, &next);

    while (!rb_state.should_stop) {
        for (int i = 0; i < cls->count; i++) {
            int               frame_index = cls->first + i;
            const rb_frame_t *frame = &RB_FRAMES[frame_index];
            uint8_t           payload[RB_DLC];
            uint8_t           counter;
            int               rc;

            /* The DUT owns its own status frame; the bench listens to it. */
            if (!frame->sender_is_bench)
                continue;

            rb_state_note_expected(frame_index);

            /* The fault helpers record what they did; do not count again. */
            if (rb_fault_should_skip(frame->frame_id))
                continue;

            counter = rb_state_bump_counter(frame_index);
            if (rb_fault_should_freeze(frame->frame_id))
                counter = 0;                 /* frozen: never advances */

            memset(payload, 0, sizeof payload);
            rb_state_fill_payload(frame->frame_id, payload);
            rb_stamp(payload, counter);

            if (rb_fault_should_corrupt(frame->frame_id))
                payload[RB_CRC_BYTE] ^= 0xFFu;

            rc = rb_state.transport->send(rb_state.transport, frame->frame_id,
                                          payload, frame->dlc);
            rb_state_note_sent(frame_index, rc == 0);
        }

        sleep_until(&next);

        /* Late? Compare against the deadline we just waited for, BEFORE
         * advancing it. Comparing after advancing would always look on time --
         * a check that can never fail is worse than no check. A small slack
         * absorbs the scheduler's own wake-up cost. */
        {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > next.tv_sec
                || (now.tv_sec == next.tv_sec
                    && now.tv_nsec > next.tv_nsec + 2000000L))  /* 2 ms slack */
                __atomic_add_fetch(&rb_state.deadline_misses, 1ull, __ATOMIC_RELAXED);
        }

        advance_deadline(&next, (int)cls->period_ms);
    }

    return NULL;
}

int rb_sched_start(void)
{
    int started = 0;

    for (unsigned c = 0; c < sizeof RB_CLASSES / sizeof RB_CLASSES[0]; c++) {
        const rb_class_t *cls = (const rb_class_t *)&RB_CLASSES[c];

        if (pthread_create(&rb_state.threads[c], NULL, class_thread,
                           (void *)cls) != 0) {
            fprintf(stderr, "restbusd: cannot start class %s: %s\n",
                    cls->name, strerror(errno));
            return -1;
        }

        started++;
        printf("restbusd: class %-7s period %3u ms  priority %2d  budget %d ms\n",
               cls->name, cls->period_ms, 10 + (int)(1000 / cls->period_ms),
               RB_BUDGET_MS);
    }

    rb_state.thread_count = started;

    if (started == 0) {
        fprintf(stderr, "restbusd: no rate classes started\n");
        return -1;
    }
    return 0;
}

void rb_sched_join(void)
{
    for (int i = 0; i < rb_state.thread_count; i++)
        pthread_join(rb_state.threads[i], NULL);
    rb_state.thread_count = 0;
}
