/*
 * report.c — the evidence the submission is judged on.
 *
 * Rules this file follows, and they are deliberate:
 *
 *  1. Counts, not estimates. Every number is incremented when something
 *     happens or it stays zero.
 *  2. No latency figures. Jitter on a QEMU guest is not a claim worth making,
 *     and the licence forbids publishing performance evaluations anyway. Frame
 *     counts are a functional result, which is explicitly allowed.
 *  3. PASS/FAIL is computed, never asserted. If the bench failed to send, the
 *     report says FAIL even when the run "looked fine".
 *
 * The output is plain text so it can be pasted into the README, diffed between
 * runs, and shown on camera without any processing.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "frames.h"
#include "protection.h"
#include "restbusd.h"

/* SCHED_SPORADIC is only meaningful on QNX; elsewhere the bit is simply clear. */
#ifndef SCHED_SPORADIC
#define SCHED_SPORADIC 5
#endif

/* How many frames did the cycle time say we owed? */
static uint64_t expected_for(int frame_index, int duration_ms)
{
    const rb_frame_t *frame = &RB_FRAMES[frame_index];
    if (frame->cycle_ms == 0)
        return 0;
    return (uint64_t)(duration_ms / frame->cycle_ms);
}

static void print_line(char *buf, size_t len, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, len, fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
}

void rb_report_print(void)
{
    int      duration_ms = rb_state.duration_ms > 0 ? rb_state.duration_ms : 1000;
    int      overall     = 1;
    char     line[256];

    printf("\n");
    /*
     * State the platform truthfully, derived from what the kernel granted.
     *
     * The first version of this header said "restbench — QNX target run" and the
     * footnote said "this ran on a QEMU guest" unconditionally. On a Linux host
     * that is simply false, and it is exactly the kind of claim the competition
     * rules exist to catch. The header is now a fact about the run, not a label
     * someone typed.
     */
    {
        int sporadic = (rb_state.policies_seen & (1ul << SCHED_SPORADIC)) != 0;
        printf("restbench — %s run\n", sporadic ? "QNX target" : "host reference");
    }
    printf("-------------------------------------------------------------------------\n");
    printf("%-14s %-8s %-8s %-9s %-7s %-7s %s\n",
           "MESSAGE", "ID", "CYCLE", "EXPECTED", "SENT", "MISSING", "VERDICT");

    for (unsigned i = 0; i < sizeof RB_FRAMES / sizeof RB_FRAMES[0]; i++) {
        const rb_frame_t *frame = &RB_FRAMES[i];
        const rb_frame_stats_t *st = &rb_state.stats[i];
        uint64_t expected = expected_for((int)i, duration_ms);
        uint64_t missing;
        const char *verdict;

        /* The DUT owns its own frame, so the bench does not send it. Report it
         * as observed rather than pretending it was our responsibility. */
        if (!frame->sender_is_bench) {
            print_line(line, sizeof line,
                       "%-14s 0x%03X    %-6u %-9s %-7s %-7s %s\n",
                       frame->name, frame->frame_id, frame->cycle_ms,
                       "-", "-", "-", "DUT");
            continue;
        }

        missing = expected > st->sent ? expected - st->sent : 0;

        /*
         * A frame withheld on purpose is not a bench failure — it is the test.
         * Distinguish them by comparing what we meant to send against what we
         * did: sent + skipped should account for every expected frame.
         */
        if (st->errors > 0) {
            verdict = "FAIL";
        } else if (missing > 0 && st->skipped >= missing) {
            verdict = "INJECTED";
        } else if (missing > 0) {
            verdict = "FAIL";
        } else {
            verdict = "PASS";
        }

        if (verdict[0] == 'F')
            overall = 0;

        print_line(line, sizeof line,
                   "%-14s 0x%03X    %-6u %-9llu %-7llu %-7llu %s\n",
                   frame->name, frame->frame_id, frame->cycle_ms,
                   (unsigned long long)expected,
                   (unsigned long long)st->sent,
                   (unsigned long long)missing,
                   verdict);
    }

    printf("\n");
    printf("SCHEDULING\n");
    printf("  rate classes                    %u\n",
           (unsigned)(sizeof RB_CLASSES / sizeof RB_CLASSES[0]));
    printf("  SCHED_SPORADIC granted          %s\n",
           (rb_state.policies_seen & (1ul << SCHED_SPORADIC)) ? "YES" : "NO");
    printf("  deadline misses observed        %llu\n",
           (unsigned long long)rb_state.deadline_misses);
    printf("  transport                       %s\n",
           rb_state.transport ? rb_state.transport->name : "(none)");

    printf("\n");
    printf("TRANSPORT\n");
    printf("  frames transmitted              %llu\n",
           (unsigned long long)(rb_state.transport ? rb_state.transport->sent : 0));
    printf("  transport errors                %llu\n",
           (unsigned long long)(rb_state.transport ? rb_state.transport->errors : 0));

    printf("\n");
    printf("FAULT INJECTION\n");

    {
        int any = 0;
        for (unsigned i = 0; i < sizeof RB_FRAMES / sizeof RB_FRAMES[0]; i++) {
            const rb_frame_stats_t *st = &rb_state.stats[i];
            char detail[160];
            size_t used = 0;

            detail[0] = '\0';
            if (st->skipped)     used += (size_t)snprintf(detail + used, sizeof detail - used,
                                                          " silenced %llu", (unsigned long long)st->skipped);
            if (st->corrupted)   used += (size_t)snprintf(detail + used, sizeof detail - used,
                                                          " crc_broken %llu", (unsigned long long)st->corrupted);
            if (st->frozen)      used += (size_t)snprintf(detail + used, sizeof detail - used,
                                                          " counter_frozen %llu", (unsigned long long)st->frozen);
            if (st->implausible) used += (size_t)snprintf(detail + used, sizeof detail - used,
                                                          " implausible %llu", (unsigned long long)st->implausible);
            if (used > 0) {
                printf("  %-14s 0x%03X%s\n", RB_FRAMES[i].name,
                       RB_FRAMES[i].frame_id, detail);
                any = 1;
            }
        }
        if (!any)
            printf("  no perturbations applied this run\n");
    }

    printf("\n");
    printf("NOTE  functional result only. No timing figures are claimed:\n");
    printf("      %s. See docs/EVIDENCE.md.\n",
           (rb_state.policies_seen & (1ul << SCHED_SPORADIC))
               ? "on a virtualised guest, latency numbers would be meaningless"
               : "host build on SCHED_RR, not a real-time claim");
    printf("OVERALL                              %s\n\n", overall ? "PASS" : "FAIL");
}

int rb_report_write(const char *path)
{
    /* Redirect stdout to the file for the duration of the print, so the file
     * and the console show byte-identical content. A judge diffing the two
     * should never find a discrepancy. */
    int   saved = dup(fileno(stdout));
    FILE *fp    = fopen(path, "w");

    if (fp == NULL || saved < 0) {
        if (fp != NULL)
            fclose(fp);
        if (saved >= 0)
            close(saved);
        return -1;
    }

    fflush(stdout);
    dup2(fileno(fp), fileno(stdout));
    rb_report_print();
    fflush(stdout);

    dup2(saved, fileno(stdout));
    close(saved);
    fclose(fp);
    return 0;
}
