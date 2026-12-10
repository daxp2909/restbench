/*
 * can_virtual.c — the virtual bus: a shared-memory ring, no hardware required.
 *
 * Why this exists: the OSS edition of QNX 8.0 ships an x86_64 QEMU target with
 * no CAN controller. A bench that needs hardware cannot be demonstrated. This
 * transport keeps the entire pipeline — scheduler, rate classes, protection,
 * fault injection, DUT supervision — and swaps only the last centimetre.
 *
 * Why shared memory and not a plain in-process queue: the bench and the DUT are
 * two separate processes, exactly as they are on a real target. An in-process
 * queue made the two silently independent, so the DUT never saw a frame. A
 * POSIX shared-memory segment fixes that and is honest about the architecture.
 * On QNX this maps to /dev/shmem, which is the same mechanism a resource
 * manager would use to hand frames between clients.
 *
 * What this is not: CAN arbitration, bit timing, error frames, or bus-off
 * behaviour. The QNX claim in this project is about scheduling, not about the
 * physical layer, and the report says so.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "can_transport.h"

#define RB_SHM_MAGIC   0x52425342u     /* "RBSB" */
#define RB_SHM_VERSION 1u
#define RB_VQ_DEPTH    256

typedef struct {
    uint32_t frame_id;
    uint8_t  data[8];
    uint8_t  dlc;
} rb_vframe_t;

/*
 * The shared segment.
 *
 * head/tail are only ever modified while `lock` is held, so they need no
 * atomics of their own. The counters live here too, so a reader in another
 * process can see how many frames were really transmitted.
 */
typedef struct {
    uint32_t magic;
    uint32_t version;

    volatile uint32_t head;         /* next write index */
    volatile uint32_t tail;         /* next read index  */
    volatile uint32_t count;

    uint64_t sent;
    uint64_t received;
    uint64_t overwritten;

    uint32_t closed;                /* writer shut down: readers may finish */
    uint32_t readers;

    pthread_mutex_t lock;
    pthread_cond_t  cond;

    rb_vframe_t slots[RB_VQ_DEPTH];
} rb_shm_t;

static rb_shm_t     *shm;
static char          shm_name[64] = "/restbench_bus";
static int           shm_is_owner;
static int           shm_fd = -1;

static int v_open(rb_transport_t *self)
{
    int    fresh = 0;
    struct stat st;

    (void)self;

    shm_fd = shm_open(shm_name, O_CREAT | O_RDWR, 0666);
    if (shm_fd < 0) {
        fprintf(stderr, "can_virtual: shm_open(%s) failed: %s\n",
                shm_name, strerror(errno));
        return -1;
    }

    /* A brand-new segment has size zero. Only the creator initialises the
     * header; the second process must not clobber a live bus. */
    if (fstat(shm_fd, &st) == 0 && st.st_size == 0) {
        fresh = 1;
        if (ftruncate(shm_fd, (off_t)sizeof(rb_shm_t)) != 0) {
            fprintf(stderr, "can_virtual: ftruncate failed: %s\n", strerror(errno));
            close(shm_fd);
            return -1;
        }
    }

    shm = mmap(NULL, sizeof(rb_shm_t), PROT_READ | PROT_WRITE, MAP_SHARED,
               shm_fd, 0);
    if (shm == MAP_FAILED) {
        fprintf(stderr, "can_virtual: mmap failed: %s\n", strerror(errno));
        shm = NULL;
        close(shm_fd);
        return -1;
    }

    if (fresh) {
        pthread_mutexattr_t ma;
        pthread_condattr_t  ca;

        memset(shm, 0, sizeof *shm);

        /* Process-shared: the mutex must work across two address spaces. */
        pthread_mutexattr_init(&ma);
        pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
        pthread_mutex_init(&shm->lock, &ma);
        pthread_mutexattr_destroy(&ma);

        pthread_condattr_init(&ca);
        pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED);
        pthread_cond_init(&shm->cond, &ca);
        pthread_condattr_destroy(&ca);

        shm->version = RB_SHM_VERSION;
        shm->magic   = RB_SHM_MAGIC;     /* last, so a half-init is detectable */
        shm_is_owner = 1;
    } else if (shm->magic != RB_SHM_MAGIC) {
        fprintf(stderr, "can_virtual: %s exists but is not a restbench bus\n",
                shm_name);
        munmap(shm, sizeof *shm);
        shm = NULL;
        close(shm_fd);
        return -1;
    }

    return 0;
}

static int v_send(rb_transport_t *self, uint32_t frame_id,
                  const uint8_t *data, uint8_t dlc)
{
    if (shm == NULL)
        return -1;

    if (dlc > 8u) {
        self->errors++;          /* genuinely malformed: refuse it */
        return -1;
    }

    pthread_mutex_lock(&shm->lock);

    if (shm->count >= RB_VQ_DEPTH) {
        /*
         * A full ring means the reader is behind. On a real bus a late reader
         * misses frames; it does not stop the sender. So overwrite the oldest
         * and count it as overwritten, NOT as an error — the transmission
         * succeeded. Conflating the two would make the report lie.
         */
        shm->tail = (shm->tail + 1u) % RB_VQ_DEPTH;
        shm->count--;
        shm->overwritten++;
        self->overwritten++;
    }

    {
        rb_vframe_t *slot = &shm->slots[shm->head];
        slot->frame_id = frame_id;
        slot->dlc      = dlc;
        memset(slot->data, 0, sizeof slot->data);
        memcpy(slot->data, data, dlc);
        shm->head = (shm->head + 1u) % RB_VQ_DEPTH;
        shm->count++;
    }

    shm->sent++;
    self->sent++;
    pthread_cond_broadcast(&shm->cond);
    pthread_mutex_unlock(&shm->lock);
    return 0;
}

/*
 * Non-blocking receive, as the transport contract requires. The DUT calls this
 * in a loop with a short sleep; that keeps the transport interface identical to
 * what a real CAN read would look like, where you either have a frame or you
 * do not.
 */
static int v_recv(rb_transport_t *self, uint32_t *frame_id,
                  uint8_t *data, uint8_t *dlc)
{
    int got = 0;

    if (shm == NULL)
        return -1;

    pthread_mutex_lock(&shm->lock);
    if (shm->count > 0) {
        rb_vframe_t *slot = &shm->slots[shm->tail];
        *frame_id = slot->frame_id;
        *dlc      = slot->dlc;
        memcpy(data, slot->data, slot->dlc);

        shm->tail = (shm->tail + 1u) % RB_VQ_DEPTH;
        shm->count--;
        shm->received++;
        self->received++;
        got = 1;
    }
    pthread_mutex_unlock(&shm->lock);
    return got;
}

static rb_transport_t virtual_transport = {
    .name = "virtual",
    .open = v_open,
    .send = v_send,
    .recv = v_recv,
    .sent = 0,
    .received = 0,
    .overwritten = 0,
    .errors = 0,
    .priv = NULL,
};

rb_transport_t *rb_transport_virtual(void)
{
    return &virtual_transport;
}

/* Set the segment name before open(), so two benches can run side by side. */
void rb_transport_virtual_set_name(const char *name)
{
    if (name != NULL && strlen(name) < sizeof shm_name) {
        strncpy(shm_name, name, sizeof shm_name - 1);
        shm_name[sizeof shm_name - 1] = '\0';
    }
}

/* Remove the segment. Called by --reset-bus, and worth having because a stale
 * segment survives a crash and would otherwise confuse the next run. */
void rb_transport_virtual_reset(void)
{
    shm_unlink(shm_name);
}
