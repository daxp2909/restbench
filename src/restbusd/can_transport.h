/*
 * can_transport.h — where frames actually go.
 *
 * The bench's whole value is that it does not care. On QEMU there is no CAN
 * hardware, so the "virtual" transport is the default: it loops frames back
 * inside the process and lets the DUT read them. On a real target the same
 * interface is backed by the QNX CAN DDK (libcan) or a SocketCAN bridge.
 *
 * Keeping this behind an interface is the reason the project is runnable today
 * on a laptop and tomorrow on a board without rewriting the scheduler.
 */

#ifndef RESTBENCH_CAN_TRANSPORT_H
#define RESTBENCH_CAN_TRANSPORT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct rb_transport rb_transport_t;

struct rb_transport {
    const char *name;

    /* Open the transport. Returns 0 on success. */
    int  (*open)(rb_transport_t *self);

    /* Send one frame. Returns 0 on success. Must not block the caller for long. */
    int  (*send)(rb_transport_t *self, uint32_t frame_id,
                 const uint8_t *data, uint8_t dlc);

    /* Receive one frame, non-blocking. Returns 1 when a frame was read, 0 when
     * the queue is empty, negative on error. */
    int  (*recv)(rb_transport_t *self, uint32_t *frame_id,
                 uint8_t *data, uint8_t *dlc);

    /* Counters used for the evidence report. */
    uint64_t sent;
    uint64_t received;      /* not `recv`: that would collide with the member above */
    uint64_t overwritten;   /* ring buffer evicted a frame the reader missed */
    uint64_t errors;

    void *priv;
};

/* In-guest shared-memory bus: no hardware required. The default on QEMU. */
rb_transport_t *rb_transport_virtual(void);
void rb_transport_virtual_set_name(const char *name);   /* before open() */
void rb_transport_virtual_reset(void);                  /* unlink the segment */

/* Optional: real CAN via the QNX CAN DDK. Returns NULL if unavailable. */
rb_transport_t *rb_transport_libcan(const char *device);

#endif /* RESTBENCH_CAN_TRANSPORT_H */
