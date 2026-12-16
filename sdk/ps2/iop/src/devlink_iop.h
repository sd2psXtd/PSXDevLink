#ifndef DEVLINK_IOP_H
#define DEVLINK_IOP_H
/* devlink.irx internals: one DevLink device shared by the poll thread, the
 * RPC servers and the tty driver, guarded by dl_lock/dl_unlock. */
#include "devlink/device.h"
#include "devlink/ps2.h"

extern dl_device dl_dev;

void dl_lock(void);
void dl_unlock(void);

/* SIO2 transport (sio2.c): probe + 256-byte exchange under the sio2man lock. */
size_t dl_sio2_exchange(void *context, unsigned slot, uint16_t rate, const uint8_t *tx,
                        size_t tx_length, uint8_t rx[DL_FRAME_MAX]);

/* SIO2 counters for dl_ps2_status (sio2.c). */
typedef struct {
    uint32_t tries, probe_ok, frame_ok;
    uint32_t probe_stat, probe_bytes, frame_stat, frame_bytes;
} dl_sio2_stats;
extern dl_sio2_stats dl_sio2;

/* Host packets for the EE client (main.c). Called with the lock held. */
void dl_inbox_fill_status(dl_ps2_status *status);
bool dl_inbox_attach(const char *identity);
void dl_inbox_detach(void);
void dl_set_mailbox(uint32_t ee_address);
/* Acknowledge the matching EE EXECUTE and detach after the link ACK. Takes
 * the lock itself and leaves the poll thread running while it waits. */
bool dl_inbox_execute_ack(uint32_t session, uint32_t request_id, uint32_t run_id);
/* Copies queued packets into `out` (DL_PS2_RECV layout); waits up to
 * timeout_ms (0: forever) for the first one. Takes the lock itself. */
size_t dl_inbox_receive(uint8_t *out, size_t capacity, uint32_t timeout_ms);

/* TTY output from any thread: waits (bounded) while the ring is full and
 * the link is up. Takes the lock itself. */
size_t dl_tty_write_blocking(const void *data, size_t length);

int dl_rpc_start(void);
int dl_tty_install(void);

#endif
