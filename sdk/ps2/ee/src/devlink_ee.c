/* libdevlink: EE client of devlink.irx (contract: devlink/ps2.h). */
#include "devlink/ee.h"

#include <kernel.h>
#include <loadfile.h>
#include <sifrpc.h>
#include <string.h>

static SifRpcClientData_t call_client __attribute__((aligned(64)));
static SifRpcClientData_t recv_client __attribute__((aligned(64)));
static uint8_t call_buffer[DL_PS2_RPC_BUFFER] __attribute__((aligned(64)));
static uint8_t recv_request[64] __attribute__((aligned(64)));
static int call_sema = -1;
static bool bound;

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

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | get16(p + 2) << 16;
}

static size_t round64(size_t size)
{
    return (size + 63u) & ~(size_t)63u;
}

static bool bind(SifRpcClientData_t *client, uint32_t sid)
{
    return SifBindRpc(client, (int)sid, 0) >= 0 && client->server;
}

bool dl_ee_present(void)
{
    static SifRpcClientData_t probe __attribute__((aligned(64)));
    memset(&probe, 0, sizeof(probe));
    return bind(&probe, DL_PS2_RPC_CALL);
}

int dl_ee_load_irx(const void *irx, size_t size, const char *args)
{
    if (dl_ee_present()) {
        return 0;
    }
    int result = 0;
    size_t arg_length = args ? strlen(args) + 1 : 0;
    int id = SifExecModuleBuffer((void *)irx, (u32)size, (u32)arg_length, args, &result);
    if (id < 0) {
        return id;
    }
    return result == 1 /* MODULE_NO_RESIDENT_END */ ? -1 : 0;
}

int dl_ee_init(void)
{
    if (bound) {
        return 0;
    }
    if (call_sema < 0) {
        ee_sema_t sema = {.init_count = 1, .max_count = 1, .option = 0};
        call_sema = CreateSema(&sema);
        if (call_sema < 0) {
            return call_sema;
        }
    }
    while (!bind(&call_client, DL_PS2_RPC_CALL)) {
        nopdelay();
    }
    while (!bind(&recv_client, DL_PS2_RPC_RECV)) {
        nopdelay();
    }
    bound = true;
    return 0;
}

/* One call: `length` request bytes are in call_buffer, the reply replaces
 * them (reply_size bytes). Caller holds call_sema. */
static int call(int function, size_t length, size_t reply_size)
{
    if (!bound) {
        return -1;
    }
    return SifCallRpc(&call_client, function, 0, call_buffer, (int)round64(length), call_buffer,
                      (int)round64(reply_size), NULL, NULL) < 0
               ? -1
               : 0;
}

static int status_call(int function, const char *text, dl_ps2_status *status)
{
    size_t length = 0;
    WaitSema(call_sema);
    if (text) {
        length = strlen(text);
        if (length > DL_PS2_RPC_BUFFER - 1) {
            length = DL_PS2_RPC_BUFFER - 1;
        }
        memcpy(call_buffer, text, length);
    }
    call_buffer[length] = 0;
    int result = call(function, length + 1, sizeof(dl_ps2_status));
    if (!result && status) {
        memcpy(status, call_buffer, sizeof(*status));
    }
    SignalSema(call_sema);
    return result;
}

int dl_ee_status(dl_ps2_status *status)
{
    return status_call(DL_PS2_STATUS, NULL, status);
}

int dl_ee_attach(const char *identity)
{
    return status_call(DL_PS2_ATTACH, identity ? identity : "", NULL);
}

int dl_ee_detach(void)
{
    return status_call(DL_PS2_DETACH, NULL, NULL);
}

int dl_ee_set_mailbox(void *mailbox)
{
    WaitSema(call_sema);
    put32(call_buffer, (uint32_t)(uintptr_t)mailbox & 0x01ffffffu);
    int result = call(DL_PS2_SET_MAILBOX, 4, sizeof(dl_ps2_status));
    SignalSema(call_sema);
    return result;
}

int dl_ee_tty_write(const void *data, size_t length)
{
    const uint8_t *bytes = data;
    size_t done = 0;
    while (done < length) {
        size_t chunk = length - done;
        if (chunk > DL_PS2_RPC_BUFFER - 4) {
            chunk = DL_PS2_RPC_BUFFER - 4;
        }
        WaitSema(call_sema);
        put32(call_buffer, (uint32_t)chunk);
        memcpy(call_buffer + 4, bytes + done, chunk);
        int result = call(DL_PS2_TTY_WRITE, chunk + 4, 4);
        uint32_t accepted = result ? 0 : get32(call_buffer);
        SignalSema(call_sema);
        if (result) {
            return result;
        }
        done += accepted;
        if (accepted < chunk) {
            break;
        }
    }
    return (int)done;
}

int dl_ee_tty_read(void *data, size_t capacity)
{
    if (capacity > DL_PS2_RPC_BUFFER - 4) {
        capacity = DL_PS2_RPC_BUFFER - 4;
    }
    WaitSema(call_sema);
    put32(call_buffer, (uint32_t)capacity);
    int result = call(DL_PS2_TTY_READ, 4, capacity + 4);
    uint32_t length = result ? 0 : get32(call_buffer);
    if (length > capacity) {
        length = 0;
    }
    memcpy(data, call_buffer + 4, length);
    SignalSema(call_sema);
    return result ? result : (int)length;
}

int dl_ee_send_event(uint16_t command, uint32_t run_id, const void *body, size_t length)
{
    if (length > DL_APP_MAX_BODY) {
        return -1;
    }
    WaitSema(call_sema);
    put16(call_buffer, command);
    put16(call_buffer + 2, (uint32_t)length);
    put32(call_buffer + 4, run_id);
    memcpy(call_buffer + 8, body, length);
    int result = call(DL_PS2_SEND_EVENT, length + 8, 4);
    int sent = result ? result : (int)get32(call_buffer);
    SignalSema(call_sema);
    return sent;
}

int dl_ee_respond(enum dl_app_status status, const void *body, size_t length)
{
    if (length > DL_APP_MAX_BODY) {
        return -1;
    }
    WaitSema(call_sema);
    put32(call_buffer, (uint32_t)status);
    put32(call_buffer + 4, (uint32_t)length);
    memcpy(call_buffer + 8, body, length);
    int result = call(DL_PS2_RESPOND, length + 8, 4);
    int answered = result ? result : (int)get32(call_buffer);
    SignalSema(call_sema);
    return answered;
}

int dl_ee_execute_ack(uint32_t session, const dl_packet *request)
{
    if (request->command != DL_CMD_EXECUTE || request->kind != DL_APP_REQUEST) {
        return -1;
    }
    WaitSema(call_sema);
    put32(call_buffer, session);
    put32(call_buffer + 4, request->request_id);
    put32(call_buffer + 8, request->run_id);
    int result = call(DL_PS2_EXECUTE_ACK, 12, 4);
    int acked = result ? result : (int)get32(call_buffer);
    SignalSema(call_sema);
    return acked;
}

int dl_ee_receive(dl_ee_batch *batch, uint32_t timeout_ms)
{
    batch->count = batch->session = 0;
    batch->offset = 8;
    if (!bound) {
        return -1;
    }
    put32(recv_request, timeout_ms);
    if (SifCallRpc(&recv_client, DL_PS2_RECV, 0, recv_request, sizeof(recv_request),
                   batch->data, sizeof(batch->data), NULL, NULL) < 0) {
        return -1;
    }
    batch->count = get32(batch->data);
    batch->session = get32(batch->data + 4);
    return (int)batch->count;
}

bool dl_ee_next(dl_ee_batch *batch, dl_packet *packet)
{
    while (batch->count) {
        if (batch->offset + 2 > sizeof(batch->data)) {
            batch->count = 0;
            return false;
        }
        size_t length = get16(batch->data + batch->offset);
        const uint8_t *raw = batch->data + batch->offset + 2;
        if (batch->offset + 2 + length > sizeof(batch->data)) {
            batch->count = 0;
            return false;
        }
        batch->offset += 2 + length;
        --batch->count;
        if (dl_packet_decode(packet, raw, length)) {
            return true;
        }
    }
    return false;
}
