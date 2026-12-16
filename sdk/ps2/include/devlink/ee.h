#ifndef DEVLINK_EE_H
#define DEVLINK_EE_H
/*
 * EE side of PS2 DevLink (libdevlink). devlink.irx must be loaded on the
 * IOP (dl_ee_load_irx with an embedded copy, or SifLoadModule).
 *
 *   SifInitRpc(0);
 *   dl_ee_load_irx(devlink_irx, size_devlink_irx, NULL);  // unless loaded
 *   dl_ee_init();
 *   printf("hello\n");                // reaches the host through the tty driver
 *   dl_ee_tty_read(buffer, size);     // host input
 *
 * Programs that answer host requests attach and receive packets:
 *
 *   dl_ee_attach("My program");
 *   dl_ee_batch batch;
 *   dl_packet packet;
 *   if (dl_ee_receive(&batch, 100) > 0)
 *       while (dl_ee_next(&batch, &packet))
 *           ... requests: dl_ee_respond(status, body, length)
 *
 * All calls are synchronous SIF RPCs; dl_ee_receive blocks the calling
 * thread only (other EE threads keep running) and is meant for one thread.
 */
#include "devlink/app.h"
#include "devlink/ps2.h"

typedef struct {
    uint8_t data[DL_PS2_RPC_BUFFER] __attribute__((aligned(64)));
    uint32_t count, session;
    size_t offset;
} dl_ee_batch;

/* Loads devlink.irx from EE memory unless it already runs. `args` is a
 * space-free argument such as "slot=0" or NULL. 0 or a negative error. */
int dl_ee_load_irx(const void *irx, size_t size, const char *args);
/* True when devlink.irx answers. */
bool dl_ee_present(void);
/* Binds both RPC servers (waits until devlink.irx is up). 0 or < 0. */
int dl_ee_init(void);

int dl_ee_status(dl_ps2_status *status);
/* Becomes the receiver of host requests and events; identity is the
 * GET_INFO reply (NULL keeps the current one). */
int dl_ee_attach(const char *identity);
int dl_ee_detach(void);
/* Loader use: devlink.irx answers the host's RESET itself and signals it by
 * SIF DMA to `mailbox` (16 bytes, 64-byte aligned; NULL: off) after the ACK. */
int dl_ee_set_mailbox(void *mailbox);

/* Returns bytes accepted (waits up to ~0.2 s while the ring is full and a
 * host is linked), or < 0. printf to stdout does the same through tty. */
int dl_ee_tty_write(const void *data, size_t length);
/* Host input: bytes read (0 when none), or < 0. */
int dl_ee_tty_read(void *data, size_t capacity);
/* 1 sent, 0 link down or window full (retry), < 0 error. */
int dl_ee_send_event(uint16_t command, uint32_t run_id, const void *body, size_t length);

/* Waits up to timeout_ms (0: forever) for host packets. Returns the number
 * of packets in the batch, 0 on timeout, < 0 on error. */
int dl_ee_receive(dl_ee_batch *batch, uint32_t timeout_ms);
/* Next packet of the batch; the body points into the batch. */
bool dl_ee_next(dl_ee_batch *batch, dl_packet *packet);
/* Answers the request the device holds (one at a time, in order).
 * 1 answered, 0 nothing waiting, < 0 error. */
int dl_ee_respond(enum dl_app_status status, const void *body, size_t length);
/* Loader use: respond OK to this EE EXECUTE request and wait for its link
 * ACK. 1 on ACK and detach, 0 on rejection, link loss or a one-second
 * timeout, < 0 on RPC error. */
int dl_ee_execute_ack(uint32_t session, const dl_packet *request);

#endif
