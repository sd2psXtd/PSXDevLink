#ifndef DEVLINK_APP_H
#define DEVLINK_APP_H

#include "devlink/frame.h"

/*
 * Application packets: one link payload is one packet, a 12-byte header
 * (u16 command, u8 kind, u8 status, u32 request ID, u32 run ID, little
 * endian) and up to DL_APP_MAX_BODY bytes. A request gets exactly one
 * response with the same command, request ID and run ID; an event gets
 * none. See docs/protocol.md.
 */
enum {
    DL_APP_HEADER = 12,
    DL_APP_MAX_BODY = DL_PAYLOAD_MAX - DL_APP_HEADER, /* 223 */
    DL_APP_DATA_STEP = DL_APP_MAX_BODY - 4,           /* file bytes per UPLOAD_DATA */
};

enum dl_app_kind { DL_APP_REQUEST, DL_APP_RESPONSE, DL_APP_EVENT };

enum dl_app_status {
    DL_APP_OK,
    DL_APP_NOT_SUPPORTED,
    DL_APP_INVALID,
    DL_APP_BUSY,
    DL_APP_WRONG_STATE,
    DL_APP_CHECKSUM,
};

enum dl_app_command {
    DL_CMD_GET_INFO = 0x0001,
    DL_CMD_PING = 0x0002,
    DL_CMD_GET_STATUS = 0x0003,
    DL_CMD_UPLOAD_BEGIN = 0x0100,
    DL_CMD_UPLOAD_DATA = 0x0101,   /* event: u32 offset, data */
    DL_CMD_UPLOAD_END = 0x0102,
    DL_CMD_UPLOAD_ABORT = 0x0103,
    DL_CMD_EXECUTE = 0x0104,
    DL_CMD_RESET = 0x0105,         /* stop the running program, restart the loader */
    DL_CMD_TTY_OUT = 0x0200,       /* event, console to host */
    DL_CMD_TTY_IN = 0x0201,        /* event, host to console */
    DL_CMD_APP_FIRST = 0x8000,     /* 0x8000-0xFFFF: defined by the program */
};

enum dl_app_target { DL_TARGET_PS1_EXE = 1, DL_TARGET_EE_ELF = 2, DL_TARGET_IOP_IRX = 3 };

typedef struct {
    uint16_t command;
    uint8_t kind;
    uint8_t status;
    uint32_t request_id;
    uint32_t run_id;
    const uint8_t *body;
    size_t length;
} dl_packet;

/* False for a short or oversized payload or an unknown kind. `body` points
 * into `raw`. */
bool dl_packet_decode(dl_packet *packet, const uint8_t *raw, size_t length);
/* Returns the payload length, 0 if the body is too long. The body may
 * already be in place at out + DL_APP_HEADER. */
size_t dl_packet_encode(const dl_packet *packet, uint8_t out[DL_PAYLOAD_MAX]);
/* The response header for `request` with `status` and no body. */
dl_packet dl_packet_response(const dl_packet *request, enum dl_app_status status);

uint16_t dl_get16(const uint8_t *bytes);
uint32_t dl_get32(const uint8_t *bytes);
void dl_put16(uint8_t *bytes, uint16_t value);
void dl_put32(uint8_t *bytes, uint32_t value);

#endif
