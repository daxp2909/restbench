/*
 * dut.c — a deliberately small "ECU under test".
 *
 * Why this exists: a bench that only transmits is half a bench. The interesting
 * claim is not "we can send CAN frames" — anyone can. It is "we can inject a
 * fault and show an ECU noticing it". So restbench ships a minimal DUT that
 * supervises its inputs the way a real one does and records diagnostic trouble
 * codes when the bench misbehaves.
 *
 * The DUT is intentionally naive and readable. It is a test fixture, not a
 * product: its job is to be obviously correct, so that when it raises a DTC you
 * believe the DTC.
 *
 * Supervision, per monitored message:
 *
 *   TIMEOUT    no frame for 3x the cycle time          -> DTC 0x0101
 *   CRC        CRC byte does not match bytes 0..6      -> DTC 0x0102
 *   COUNTER    alive counter did not advance by 1      -> DTC 0x0103
 *   RANGE      a signal outside its plausible window   -> DTC 0x0104
 *
 * It also transmits its own status frame (0x500, 50 ms) carrying the current
 * fault mask, so the bench can prove the loop closes on the wire rather than
 * only on a console.
 *
 * A bug worth remembering, because it is the kind that survives review: the DTC
 * codes were initially used directly as bit flags. 0x0103 is 0x0101 | 0x0102,
 * so a counter DTC also tested positive for TIMEOUT and CRC, one fault latched
 * three codes, and clearing any of them cleared the others. Codes are codes;
 * flags are flags. They are separate tables below.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../restbusd/can_transport.h"
#include "../restbusd/frames.h"
#include "../restbusd/protection.h"

/* ------------------------------------------------------- fault flags vs codes */

/* Single-bit masks. These are what get OR-ed together. */
#define DTC_F_TIMEOUT  (1u << 0)
#define DTC_F_CRC      (1u << 1)
#define DTC_F_COUNTER  (1u << 2)
#define DTC_F_RANGE    (1u << 3)

/* Diagnostic code numbers. These are what a tester would read out. */
#define DTC_C_TIMEOUT  0x0101u
#define DTC_C_CRC      0x0102u
#define DTC_C_COUNTER  0x0103u
#define DTC_C_RANGE    0x0104u

/*
 * How long the DUT lets the bus come alive before treating silence as a fault.
 * Without this, a DUT started a few milliseconds before the bench latched a
 * timeout on a perfectly healthy run, which poisoned every later result.
 */
#define DUT_STARTUP_GRACE_MS 2000

/* What the DUT watches. Mirrors the bench's senders, minus its own frame. */
typedef struct {
    uint32_t    frame_id;
    const char *name;
    uint16_t    cycle_ms;

    /* supervision state */
    uint64_t last_seen_ns;   /* 0 = never seen since supervision began */
    uint8_t  last_counter;
    bool     have_previous;
    uint64_t frames_valid;
    uint64_t frames_invalid;
    uint32_t dtc_live;       /* currently failing, as flags */
    uint32_t dtc_latched;    /* has failed at some point this run, as flags */
} monitored_t;

static monitored_t watched[] = {
    /* id      name           cycle  last_seen counter have_prev valid invalid live latched */
    { 0x1A0u, "ESP_Speed",   20u,   0, 0, false, 0, 0, 0, 0 },
    { 0x2B0u, "Engine_Data", 20u,   0, 0, false, 0, 0, 0, 0 },
    { 0x3C0u, "Body_Status", 100u,  0, 0, false, 0, 0, 0, 0 },
};

static volatile bool   dut_running = true;
static rb_transport_t *dut_transport;
static uint64_t        startup_grace_ns;
static uint32_t        dtc_live_all;     /* aggregate, for the status frame */
static pthread_mutex_t dtc_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* ------------------------------------------------------------------ DTC logic */

static const char *flag_name(uint32_t flag)
{
    switch (flag) {
    case DTC_F_TIMEOUT: return "TIMEOUT";
    case DTC_F_CRC:     return "CRC";
    case DTC_F_COUNTER: return "COUNTER";
    case DTC_F_RANGE:   return "RANGE";
    default:            return "?";
    }
}

static uint32_t flag_code(uint32_t flag)
{
    switch (flag) {
    case DTC_F_TIMEOUT: return DTC_C_TIMEOUT;
    case DTC_F_CRC:     return DTC_C_CRC;
    case DTC_F_COUNTER: return DTC_C_COUNTER;
    case DTC_F_RANGE:   return DTC_C_RANGE;
    default:            return 0;
    }
}

/*
 * DTCs latch. A real ECU records a confirmed fault and keeps it until a tester
 * clears it. If the DUT cleared the code the moment frames resumed, a run that
 * injected a fault and then recovered would end with an empty fault list —
 * exactly the moment the evidence is most wanted.
 */
static void raise_dtc(monitored_t *m, uint32_t flag, const char *detail)
{
    pthread_mutex_lock(&dtc_lock);
    if ((m->dtc_live & flag) == 0) {
        printf("dut: DTC 0x%04X %-6s RAISED  %-12s %s%s\n",
               flag_code(flag), flag_name(flag), m->name, detail,
               (m->dtc_latched & flag) ? "  (recurring)" : "");
        fflush(stdout);
    }
    m->dtc_live    |= flag;
    m->dtc_latched |= flag;

    dtc_live_all = 0;
    for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++)
        dtc_live_all |= watched[i].dtc_live;

    pthread_mutex_unlock(&dtc_lock);
}

static void clear_dtc(monitored_t *m, uint32_t flag)
{
    pthread_mutex_lock(&dtc_lock);
    if (m->dtc_live & flag) {
        m->dtc_live &= ~flag;
        printf("dut: DTC 0x%04X %-6s CLEARED %-12s (still latched)\n",
               flag_code(flag), flag_name(flag), m->name);
        fflush(stdout);
    }
    dtc_live_all = 0;
    for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++)
        dtc_live_all |= watched[i].dtc_live;
    pthread_mutex_unlock(&dtc_lock);
}

/* -------------------------------------------------------- frame supervision */

static void supervise(uint32_t frame_id, const uint8_t *data, uint8_t dlc)
{
    monitored_t *m = NULL;

    for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++)
        if (watched[i].frame_id == frame_id)
            m = &watched[i];

    if (m == NULL || dlc < RB_DLC)
        return;

    /*
     * Record the arrival FIRST. A frame with a broken CRC still arrived, and a
     * timeout is about silence, not validity. Conflating the two made a single
     * CRC fault also latch TIMEOUT, which made the fault-to-DTC mapping
     * ambiguous — the one thing this fixture must get right.
     */
    m->last_seen_ns = now_ns();
    clear_dtc(m, DTC_F_TIMEOUT);

    /* --- CRC --- */
    {
        uint8_t expected = rb_crc8(data, RB_CRC_BYTE);
        if (expected != data[RB_CRC_BYTE]) {
            m->frames_invalid++;
            raise_dtc(m, DTC_F_CRC, "crc mismatch");
            return;      /* do not trust anything else in this frame */
        }
        m->frames_valid++;
        clear_dtc(m, DTC_F_CRC);
    }

    /*
     * Anti-aliasing guard on the alive counter.
     *
     * The counter is 4 bits, so it repeats every 16 frames. At 20 ms that is
     * 320 ms — and when the bus ring is being filled faster than this thread
     * drains it, consecutive reads can straddle 16 or more frames. The counter
     * then appears not to have advanced by exactly one, and the DUT raises a
     * COUNTER fault on a message that was never faulted.
     *
     * A real ECU does not see this: it reads a real controller, at real rate,
     * with no buffering. The guard is here so the fixture stays honest about
     * what it can and cannot infer from a lossy ring. A genuine frozen counter
     * is still caught, because the counter then does not advance at all across
     * many consecutive frames.
     */
    {
        uint64_t gap_ns = now_ns() - m->last_seen_ns;
        uint64_t window_ns = (uint64_t)m->cycle_ms * 8ull * 1000000ull;

        if (gap_ns > window_ns) {
            /* Too long between reads to infer anything about the counter. */
            clear_dtc(m, DTC_F_COUNTER);
            m->last_counter  = rb_read_counter(data);
            m->have_previous = true;
            return;
        }
    }

    /* --- alive counter --- */
    {
        uint8_t counter = rb_read_counter(data);
        if (m->have_previous && !rb_counter_advanced(m->last_counter, counter))
            raise_dtc(m, DTC_F_COUNTER, "alive counter did not advance");
        else
            clear_dtc(m, DTC_F_COUNTER);

        m->last_counter  = counter;
        m->have_previous = true;
    }

    /* --- range check on the first signal --- */
    if (frame_id == 0x1A0u) {
        /* VehicleSpeed, factor 0.01: plausible 0..300 km/h */
        uint16_t raw = (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
        if ((double)raw * 0.01 > 300.0)
            raise_dtc(m, DTC_F_RANGE, "vehicle speed out of range");
        else
            clear_dtc(m, DTC_F_RANGE);
    }
}

/* ------------------------------------------------------------- timeout thread */

/*
 * A timeout is the absence of an event, so it needs its own clock. Three missed
 * periods is the conventional threshold and forgiving enough that one late
 * frame does not raise a DTC.
 */
static void *timeout_thread(void *arg)
{
    (void)arg;

    while (dut_running) {
        uint64_t now = now_ns();

        for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++) {
            monitored_t *m = &watched[i];
            uint64_t     limit_ns;

            /*
             * Startup grace, then the real rule. After the grace period a
             * message that has never appeared DOES time out — that is the
             * silent-sender case and it must be caught.
             */
            if (m->last_seen_ns == 0) {
                if (now > startup_grace_ns)
                    raise_dtc(m, DTC_F_TIMEOUT, "no frame, timeout");
                continue;
            }

            limit_ns = (uint64_t)m->cycle_ms * 3ull * 1000000ull;
            if (now - m->last_seen_ns > limit_ns)
                raise_dtc(m, DTC_F_TIMEOUT, "no frame");
        }

        {
            struct timespec ts = { 0, 10 * 1000000L };   /* 10 ms */
            nanosleep(&ts, NULL);
        }
    }
    return NULL;
}

/* -------------------------------------------------------------- status sender */

/*
 * The DUT's own frame. It carries the live fault mask so the bench can observe
 * the ECU's reaction on the bus instead of reading a console. That closes the
 * loop: fault in, DTC out, both on the wire.
 */
static void *status_thread(void *arg)
{
    (void)arg;
    struct timespec next;
    uint8_t counter = 0;

    clock_gettime(CLOCK_MONOTONIC, &next);

    while (dut_running) {
        uint8_t payload[RB_DLC];

        memset(payload, 0, sizeof payload);

        pthread_mutex_lock(&dtc_lock);
        payload[0] = (uint8_t)(dtc_live_all & 0xFFu);       /* DutState */
        payload[1] = (uint8_t)((dtc_live_all >> 8) & 0xFFu);/* DutFaultFlags */
        pthread_mutex_unlock(&dtc_lock);

        counter = rb_next_counter(counter);
        rb_stamp(payload, counter);

        if (dut_transport != NULL)
            dut_transport->send(dut_transport, 0x500u, payload, RB_DLC);

        /* 50 ms on an absolute deadline, same discipline as the bench. A DUT
         * that drifts would be a poor example to hold up as the fixture. */
        next.tv_nsec += 50 * 1000000L;
        while (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec  += 1;
        }
        {
            int rc;
            do {
                rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
            } while (rc == EINTR);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------- receive */

static void *receive_thread(void *arg)
{
    (void)arg;

    while (dut_running) {
        uint32_t frame_id;
        uint8_t  data[8];
        uint8_t  dlc;
        int      got = dut_transport->recv(dut_transport, &frame_id, data, &dlc);

        if (got > 0) {
            if (frame_id != 0x500u)      /* skip our own status frame */
                supervise(frame_id, data, dlc);
            continue;
        }

        {
            struct timespec ts = { 0, 1000000L };   /* 1 ms */
            nanosleep(&ts, NULL);
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int       duration_ms = 0;
    pthread_t rx, tx, to;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            duration_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--version") == 0) {
            printf("dut 0.1.0 (restbench) — QNX 8.0\n");
            return 0;
        } else {
            fprintf(stderr, "usage: %s [--duration MS] [--version]\n", argv[0]);
            return 2;
        }
    }

    /*
     * NOTE for the target port: in this milestone the DUT and the bench are
     * separate processes sharing the virtual bus segment, which is already the
     * right shape. On QNX the shared segment becomes the resource manager's
     * /dev/restbus/frames node. See docs/BUILD.md, step 7.
     */
    dut_transport = rb_transport_virtual();
    if (dut_transport->open(dut_transport) != 0) {
        fprintf(stderr, "dut: cannot open transport\n");
        return 1;
    }

    /*
     * Drain anything already queued. A segment can outlive the process that
     * filled it, and a DUT that starts on a stale ring replays frames from a
     * finished run: the alive counters look wrong and it raises COUNTER faults
     * for messages nobody faulted. Supervision starts from an empty bus.
     */
    {
        uint32_t drain_id;
        uint8_t  drain_data[8];
        uint8_t  drain_dlc;
        int      drained = 0;

        while (drained < 4096
               && dut_transport->recv(dut_transport, &drain_id,
                                      drain_data, &drain_dlc) > 0)
            drained++;

        if (drained > 0)
            printf("dut: discarded %d stale frame(s) left on the bus\n", drained);
    }

    startup_grace_ns = now_ns() + (uint64_t)DUT_STARTUP_GRACE_MS * 1000000ull;

    printf("dut 0.1.0 — supervising %u messages (startup grace %d ms)\n",
           (unsigned)(sizeof watched / sizeof watched[0]), DUT_STARTUP_GRACE_MS);

    pthread_create(&rx, NULL, receive_thread, NULL);
    pthread_create(&tx, NULL, status_thread, NULL);
    pthread_create(&to, NULL, timeout_thread, NULL);

    if (duration_ms > 0) {
        struct timespec ts = { duration_ms / 1000,
                               (long)(duration_ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
    } else {
        int c;
        while ((c = getchar()) != EOF && c != '\n')
            ;
    }

    dut_running = false;
    pthread_join(rx, NULL);
    pthread_join(tx, NULL);
    pthread_join(to, NULL);

    printf("\n");
    printf("dut: supervision summary\n");
    printf("  %-12s %-7s %-7s %-8s %s\n",
           "MESSAGE", "ID", "VALID", "INVALID", "DTCs LATCHED");
    for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++) {
        char codes[96];

        codes[0] = '\0';
        for (unsigned f = 0; f < 4; f++) {
            uint32_t flag = 1u << f;
            if (watched[i].dtc_latched & flag) {
                char piece[24];
                snprintf(piece, sizeof piece, "0x%04X %s ",
                         flag_code(flag), flag_name(flag));
                strncat(codes, piece, sizeof codes - strlen(codes) - 1);
            }
        }
        if (codes[0] == '\0')
            strcpy(codes, "none");

        printf("  %-12s 0x%03X   %-7llu %-8llu %s\n",
               watched[i].name, watched[i].frame_id,
               (unsigned long long)watched[i].frames_valid,
               (unsigned long long)watched[i].frames_invalid,
               codes);
    }

    {
        uint32_t any = 0;
        for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++)
            any |= watched[i].dtc_latched;
        printf("\ndut: %s\n", any ? "FAULTS DETECTED" : "ALL INPUTS HEALTHY");
    }
    return 0;
}
