/* devlink.irx: DevLink device on the IOP.
 *
 * Arguments: "slot=0" or "slot=1" (first memory card slot searched,
 * default 1 = slot 2), "notty" (keep the existing tty driver).
 *
 * The poll thread runs one SIO2 exchange at a time: back to back while data
 * moves, every few ms when idle, every 20 ms while no adapter answers. It
 * stops polling while the EE inbox could not take a full window of
 * packets, so the adapter holds host data instead of the IOP dropping it. */
#include "irx_imports.h"
#include "devlink_iop.h"

#define MODNAME "devlink"
IRX_ID(MODNAME, 1, 0);

enum {
    INBOX_SLOTS = 16,
    DELAY_ACTIVE_US = 200,
    DELAY_IDLE_US = 4000,
    DELAY_SEARCH_US = 20000,
    RESPONSE_TIMEOUT_US = 1000000,
    POLL_PRIORITY = 0x50,
};

dl_device dl_dev;
static int lock_sema = -1;
static uint32_t response_timeout_ticks;

void dl_lock(void)
{
    WaitSema(lock_sema);
}

void dl_unlock(void)
{
    SignalSema(lock_sema);
}

static uint32_t clock_ticks(void)
{
    iop_sys_clock_t clock;
    GetSystemTime(&clock);
    return clock.lo;
}

static bool response_timed_out(uint32_t started)
{
    return clock_ticks() - started >= response_timeout_ticks;
}

/* ------------------------------------------------------------------ inbox */

static struct {
    bool attached;
    uint32_t session;
    unsigned head, count;
    uint16_t length[INBOX_SLOTS];
    uint8_t data[INBOX_SLOTS][DL_PAYLOAD_MAX];
    char identity[64];
} inbox;

static void inbox_clear(void)
{
    inbox.head = inbox.count = 0;
}

static bool inbox_push(const dl_packet *packet)
{
    if (inbox.count == INBOX_SLOTS) {
        return false;
    }
    unsigned at = (inbox.head + inbox.count) % INBOX_SLOTS;
    size_t length = dl_packet_encode(packet, inbox.data[at]);
    if (!length) {
        return false;
    }
    inbox.length[at] = (uint16_t)length;
    ++inbox.count;
    return true;
}

/* ------------------------------------------------------- reset mailbox */

static uint32_t mailbox_ee;
static uint32_t mailbox_message[4] __attribute__((aligned(16)));
static bool reset_pending;
static uint32_t reset_started;

void dl_set_mailbox(uint32_t ee_address)
{
    mailbox_ee = ee_address & 0x01ffffc0u;
}

/* Raw SIF DMA to the EE (no EE RPC involved), with the SIF0 interrupt. */
static bool mailbox_post(uint32_t message)
{
    if (!mailbox_ee) {
        return false;
    }
    mailbox_message[0] = message;
    mailbox_message[1] = mailbox_message[2] = mailbox_message[3] = 0;
    SifDmaTransfer_t transfer = {
        .src = mailbox_message,
        .dest = (void *)(uintptr_t)mailbox_ee,
        .size = sizeof(mailbox_message),
        .attr = SIF_DMA_INT_O,
    };
    int state;
    CpuSuspendIntr(&state);
    int id = sceSifSetDma(&transfer, 1);
    CpuResumeIntr(state);
    return id != 0;
}

/* Called after the poll returns, when a deferred RESET can be answered. */
static void service_reset(void)
{
    if (!reset_pending) {
        return;
    }
    if (dl_dev.deferred) {
        (void)dl_device_respond_tracked(&dl_dev, DL_APP_OK, NULL, 0);
        reset_started = clock_ticks();
    }
    if (dl_dev.response_ack == DL_RESPONSE_LOST || response_timed_out(reset_started) ||
        (dl_dev.response_ack == DL_RESPONSE_ACKED && mailbox_post(DL_PS2_MAILBOX_RESET))) {
        (void)dl_device_finish_response(&dl_dev);
        reset_pending = false;
    }
}

static enum dl_app_status handler(void *context, dl_device *device, const dl_packet *packet,
                                  uint8_t *reply, size_t *reply_length)
{
    (void)context;
    (void)device;
    (void)reply_length;
    if (reply && packet->command == DL_CMD_RESET && mailbox_ee) {
        if (packet->length) {
            return DL_APP_INVALID;
        }
        reset_pending = true;
        return DL_APP_DEFERRED;
    }
    if (!inbox.attached) {
        return reply ? DL_APP_NOT_SUPPORTED : DL_APP_OK;
    }
    if (!inbox_push(packet)) {
        return reply ? DL_APP_BUSY : DL_APP_OK;
    }
    return reply ? DL_APP_DEFERRED : DL_APP_OK;
}

void dl_inbox_fill_status(dl_ps2_status *status)
{
    memset(status, 0, sizeof(*status));
    status->version = DL_PS2_VERSION;
    status->linked = dl_device_linked(&dl_dev);
    status->session = dl_dev.link.session;
    status->slot = dl_dev.slot;
    status->polls = dl_dev.polls;
    status->tty_dropped = dl_dev.tty_dropped;
    status->attached = inbox.attached;
    status->deferred = dl_dev.deferred;
    status->queued = inbox.count;
    status->sio2_tries = dl_sio2.tries;
    status->sio2_probe_ok = dl_sio2.probe_ok;
    status->sio2_frame_ok = dl_sio2.frame_ok;
    status->probe_stat = dl_sio2.probe_stat;
    status->probe_bytes = dl_sio2.probe_bytes;
    status->frame_stat = dl_sio2.frame_stat;
    status->frame_bytes = dl_sio2.frame_bytes;
}

bool dl_inbox_attach(const char *identity)
{
    size_t length = 0;
    while (length + 1 < sizeof(inbox.identity) && identity[length]) {
        inbox.identity[length] = identity[length];
        ++length;
    }
    inbox.identity[length] = 0;
    if (length) {
        dl_dev.identity = inbox.identity;
    }
    inbox.attached = true;
    return true;
}

void dl_inbox_detach(void)
{
    inbox.attached = false;
    inbox_clear();
    (void)dl_device_respond(&dl_dev, DL_APP_NOT_SUPPORTED, NULL, 0);
}

bool dl_inbox_execute_ack(uint32_t session, uint32_t request_id, uint32_t run_id)
{
    dl_lock();
    if (dl_dev.link.session != session || dl_dev.pending.command != DL_CMD_EXECUTE ||
        dl_dev.pending.request_id != request_id || dl_dev.pending.run_id != run_id ||
        !dl_device_respond_tracked(&dl_dev, DL_APP_OK, NULL, 0)) {
        dl_unlock();
        return false;
    }

    uint32_t started = clock_ticks();
    while (dl_dev.response_ack == DL_RESPONSE_PENDING && !response_timed_out(started)) {
        dl_unlock();
        DelayThread(1000);
        dl_lock();
    }
    bool acked = dl_device_finish_response(&dl_dev);
    if (acked) {
        dl_inbox_detach();
    } else if (!dl_device_linked(&dl_dev)) {
        inbox_clear();
    }
    dl_unlock();
    return acked;
}

static void put16(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value)
{
    put16(p, value);
    put16(p + 2, value >> 16);
}

size_t dl_inbox_receive(uint8_t *out, size_t capacity, uint32_t timeout_ms)
{
    for (uint32_t waited = 0;; ++waited) {
        dl_lock();
        if (inbox.count || (timeout_ms && waited >= timeout_ms)) {
            break;
        }
        dl_unlock();
        DelayThread(1000);
    }
    size_t used = 8;
    uint32_t count = 0;
    while (inbox.count && used + 2 + inbox.length[inbox.head] <= capacity) {
        put16(out + used, inbox.length[inbox.head]);
        memcpy(out + used + 2, inbox.data[inbox.head], inbox.length[inbox.head]);
        used += 2u + inbox.length[inbox.head];
        inbox.head = (inbox.head + 1) % INBOX_SLOTS;
        --inbox.count;
        ++count;
    }
    put32(out, count);
    put32(out + 4, dl_dev.link.session);
    dl_unlock();
    return used;
}

/* -------------------------------------------------------------------- tty */

size_t dl_tty_write_blocking(const void *data, size_t length)
{
    const uint8_t *bytes = data;
    size_t done = 0;
    unsigned waits = 0;
    while (done < length) {
        dl_lock();
        size_t space = DL_TTY_OUT_SIZE - dl_dev.out_count;
        size_t chunk = length - done;
        bool wait = dl_device_linked(&dl_dev) && space < chunk && waits < 200;
        if (wait) {
            chunk = space;
        }
        size_t accepted = dl_device_tty_write(&dl_dev, bytes + done, chunk);
        done += accepted;
        dl_unlock();
        if (!wait && accepted < chunk) {
            break; /* not linked or waited long enough: the rest is dropped */
        }
        if (wait && done < length) {
            ++waits;
            DelayThread(1000);
        }
    }
    return done;
}

/* ------------------------------------------------------------------- poll */

static void poll_thread(void *argument)
{
    (void)argument;
    for (;;) {
        dl_lock();
        if (INBOX_SLOTS - inbox.count < DL_LINK_SLOTS &&
            dl_dev.response_ack == DL_RESPONSE_NONE) {
            dl_unlock();
            DelayThread(1000);
            continue;
        }
        uint16_t next_rx = dl_dev.link.next_rx;
        uint32_t session = dl_dev.link.session;
        bool linked = dl_device_linked(&dl_dev);
        enum dl_poll_result result = dl_device_poll(&dl_dev);
        service_reset();
        if (dl_dev.link.session != session || (linked && !dl_device_linked(&dl_dev))) {
            inbox_clear();
        }
        bool active = dl_device_busy(&dl_dev) || reset_pending || dl_dev.link.next_rx != next_rx;
        dl_unlock();
        DelayThread(result == DL_POLL_NO_ADAPTER ? DELAY_SEARCH_US
                    : active                     ? DELAY_ACTIVE_US
                                                 : DELAY_IDLE_US);
    }
}

static bool equals(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

int _start(int argc, char *argv[])
{
    bool tty = true;
    unsigned slot = 1;
    for (int i = 1; i < argc; ++i) {
        if (equals(argv[i], "notty")) {
            tty = false;
        } else if (equals(argv[i], "slot=0")) {
            slot = 0;
        } else if (equals(argv[i], "slot=1")) {
            slot = 1;
        }
    }

    iop_sema_t sema = {.attr = 0, .option = 0, .initial = 1, .max = 1};
    lock_sema = CreateSema(&sema);
    if (lock_sema < 0) {
        return MODULE_NO_RESIDENT_END;
    }

    iop_sys_clock_t clock;
    GetSystemTime(&clock);
    dl_device_init(&dl_dev, dl_sio2_exchange, NULL, clock.lo ^ clock.hi);
    USec2SysClock(RESPONSE_TIMEOUT_US, &clock);
    response_timeout_ticks = clock.lo;
    dl_dev.slot = slot;
    dl_dev.gap = 0;
    dl_dev.identity = "PS2 DevLink (IOP)";
    dl_dev.handler = handler;

    iop_thread_t thread = {
        .attr = TH_C, .option = 0, .thread = poll_thread, .stacksize = 0x800,
        .priority = POLL_PRIORITY};
    int id = CreateThread(&thread);
    if (id < 0 || StartThread(id, NULL) < 0 || dl_rpc_start() < 0) {
        return MODULE_NO_RESIDENT_END;
    }
    if (tty) {
        (void)dl_tty_install();
    }
    printf("DevLink %u.%u: polling memory card slot %u\n", 1u, 0u, slot + 1);
    return MODULE_RESIDENT_END;
}
