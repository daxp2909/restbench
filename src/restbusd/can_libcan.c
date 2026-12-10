/*
 * can_libcan.c — optional real-CAN transport via the QNX CAN DDK.
 *
 * This is a stretch goal. The bench is complete without it: can_virtual.c
 * provides the loopback that runs in QEMU. This file exists so the same
 * scheduler and protection code can drive a physical controller when one is
 * available, without a single change above the transport interface.
 *
 * Off-target it compiles to a stub that returns NULL, so `--transport libcan`
 * degrades to virtual instead of failing. That keeps one binary honest on both
 * machines.
 *
 * On target it opens the CAN device (/dev/can1 by default) and uses the DDK's
 * message-based interface to transmit frames. The exact DDK entry points are
 * filled in when a build with libcan is available; see docs/BUILD.md step 6.
 */

#include <stddef.h>

#include "can_transport.h"

#ifdef __QNX__

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <sys/iofunc.h>
#include <sys/neutrino.h>

static int   can_fd = -1;
static char  can_path[128];

static int l_open(rb_transport_t *self)
{
    (void)self;
    can_fd = open(can_path, O_RDWR);
    return (can_fd >= 0) ? 0 : -1;
}

static int l_send(rb_transport_t *self, uint32_t frame_id,
                  const uint8_t *data, uint8_t dlc)
{
    (void)frame_id; (void)data; (void)dlc;
    /* Placeholder until a libcan build is available. Counted as an error so a
     * silent no-op can never look like a successful transmission. */
    self->errors++;
    return -1;
}

static int l_recv(rb_transport_t *self, uint32_t *frame_id,
                  uint8_t *data, uint8_t *dlc)
{
    (void)self; (void)frame_id; (void)data; (void)dlc;
    return 0;
}

static rb_transport_t libcan_transport = {
    .name = "libcan", .open = l_open, .send = l_send, .recv = l_recv,
    .sent = 0, .received = 0, .errors = 0, .priv = NULL,
};

rb_transport_t *rb_transport_libcan(const char *device)
{
    if (device == NULL || strlen(device) >= sizeof can_path)
        return NULL;
    strcpy(can_path, device);
    return &libcan_transport;
}

#else /* !__QNX__ */

rb_transport_t *rb_transport_libcan(const char *device)
{
    (void)device;
    return NULL;      /* not on QNX: caller falls back to virtual */
}

#endif
