#ifndef DEVLINK_PS2_H
#define DEVLINK_PS2_H
/*
 * PS2 DevLink: SIF RPC contract between devlink.irx (IOP) and the EE
 * library (libdevlink). Shared by both sides; plain C types only.
 *
 * devlink.irx runs the DevLink device on the IOP: it owns the SIO2
 * exchanges with the adapter, keeps the link alive whatever the EE does,
 * and replaces the IOP "tty" device so IOP and EE printf output goes to
 * the host. EE programs use two RPC servers:
 *
 *   DL_PS2_RPC_CALL  short calls (status, TTY, events, responses)
 *   DL_PS2_RPC_RECV  one blocking call that waits for host packets
 *
 * Host requests and events the IOP device does not answer itself (PING,
 * GET_INFO and TTY_IN are built in) are queued for the attached EE client
 * and fetched with DL_PS2_RECV. A request is answered with DL_PS2_RESPOND;
 * no further host packet is delivered until then. Without an attached
 * client, requests get NOT_SUPPORTED.
 */
#include <stdint.h>

#define DL_PS2_RPC_CALL 0x8D0E0001u
#define DL_PS2_RPC_RECV 0x8D0E0002u
#define DL_PS2_VERSION 1u

/* Largest RPC request or reply (multiple of 64 for the EE cache). */
#define DL_PS2_RPC_BUFFER 2048u

enum dl_ps2_call {
    /* in: NUL-terminated identity for GET_INFO (may be empty); out: status */
    DL_PS2_ATTACH = 1,
    /* in: -; out: status. Requests are refused again. */
    DL_PS2_DETACH = 2,
    /* in: -; out: status */
    DL_PS2_STATUS = 3,
    /* in: u32 length, bytes; out: u32 accepted */
    DL_PS2_TTY_WRITE = 4,
    /* in: u32 capacity; out: u32 length, bytes */
    DL_PS2_TTY_READ = 5,
    /* in: u16 command, u16 length, u32 run_id, body; out: u32 1 sent, 0 link down/full */
    DL_PS2_SEND_EVENT = 6,
    /* in: u32 status, u32 length, body; out: u32 1 answered, 0 nothing deferred */
    DL_PS2_RESPOND = 7,
    /* in: u32 EE address of a 16-byte, 64-byte aligned mailbox (0: none);
     * out: status. With a mailbox set, the module answers the host's RESET
     * request (DL_CMD_RESET) itself and waits for the link ACK before writing
     * DL_PS2_MAILBOX_RESET to the mailbox's first word by SIF DMA, with the
     * EE-side SIF0 interrupt. A loader can be reset while the program it started owns
     * the EE's SIF RPC state (ps2link's model). */
    DL_PS2_SET_MAILBOX = 8,
    /* in: u32 session, u32 request ID, u32 run ID; out: u32 1 if the matching
     * EXECUTE response was acknowledged and the EE client detached, 0 on
     * a request mismatch, lost session or timeout. */
    DL_PS2_EXECUTE_ACK = 9,
    /* RECV server. in: u32 timeout in ms (0: wait forever);
     * out: u32 count, u32 session the packets belong to, then per packet
     * u16 length and the encoded packet (dl_packet_decode), packed. A new
     * session drops packets still queued from the previous one. */
    DL_PS2_RECV = 16,
};

typedef struct {
    uint32_t version;     /* DL_PS2_VERSION */
    uint32_t linked;      /* session with the adapter is up */
    uint32_t session;
    uint32_t slot;        /* memory card slot 0 or 1 */
    uint32_t polls;
    uint32_t tty_dropped; /* TTY output bytes lost because the ring was full */
    uint32_t attached;    /* an EE client receives host packets */
    uint32_t deferred;    /* a request waits for DL_PS2_RESPOND */
    uint32_t queued;      /* host packets waiting for DL_PS2_RECV */
    /* SIO2 counters: exchanges attempted, probes answered 0x2b 0x55,
     * frames transferred, the last probe's stat6c and 4 bytes (byte 0 in
     * the low byte), the last frame's stat6c and first 4 bytes. */
    uint32_t sio2_tries;
    uint32_t sio2_probe_ok;
    uint32_t sio2_frame_ok;
    uint32_t probe_stat;
    uint32_t probe_bytes;
    uint32_t frame_stat;
    uint32_t frame_bytes;
} dl_ps2_status;

#define DL_PS2_MAILBOX_RESET 0x52455345u /* "RESE" */

#endif
