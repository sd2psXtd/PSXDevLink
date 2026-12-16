/* SIF RPC servers for the EE library (contract: devlink/ps2.h). The RECV
 * server has its own thread so a waiting receiver never delays calls. */
#include "irx_imports.h"
#include "devlink_iop.h"

enum { RPC_PRIORITY = 0x40 };

static SifRpcDataQueue_t call_queue, recv_queue;
static SifRpcServerData_t call_server, recv_server;
static uint8_t call_buffer[DL_PS2_RPC_BUFFER] __attribute__((aligned(16)));
static uint8_t recv_buffer[DL_PS2_RPC_BUFFER] __attribute__((aligned(16)));

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | get16(p + 2) << 16;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void reply_status(uint8_t *buffer)
{
    dl_ps2_status status;
    dl_lock();
    dl_inbox_fill_status(&status);
    dl_unlock();
    memcpy(buffer, &status, sizeof(status));
}

static void *call(int function, void *data, int length)
{
    uint8_t *buffer = data;
    size_t size = length > 0 ? (size_t)length : 0;
    switch (function) {
    case DL_PS2_ATTACH:
        buffer[size < DL_PS2_RPC_BUFFER ? size : DL_PS2_RPC_BUFFER - 1] = 0;
        dl_lock();
        (void)dl_inbox_attach((const char *)buffer);
        dl_unlock();
        reply_status(buffer);
        break;
    case DL_PS2_DETACH:
        dl_lock();
        dl_inbox_detach();
        dl_unlock();
        reply_status(buffer);
        break;
    case DL_PS2_STATUS:
        reply_status(buffer);
        break;
    case DL_PS2_SET_MAILBOX:
        dl_lock();
        dl_set_mailbox(size >= 4 ? get32(buffer) : 0);
        dl_unlock();
        reply_status(buffer);
        break;
    case DL_PS2_TTY_WRITE: {
        uint32_t n = size >= 4 ? get32(buffer) : 0;
        if (n > size - 4) {
            n = 0;
        }
        put32(buffer, (uint32_t)dl_tty_write_blocking(buffer + 4, n));
        break;
    }
    case DL_PS2_TTY_READ: {
        uint32_t capacity = size >= 4 ? get32(buffer) : 0;
        if (capacity > DL_PS2_RPC_BUFFER - 4) {
            capacity = DL_PS2_RPC_BUFFER - 4;
        }
        dl_lock();
        put32(buffer, (uint32_t)dl_device_tty_read(&dl_dev, buffer + 4, capacity));
        dl_unlock();
        break;
    }
    case DL_PS2_SEND_EVENT: {
        uint32_t ok = 0;
        if (size >= 8 && get16(buffer + 2) <= size - 8) {
            dl_lock();
            ok = dl_device_send_event(&dl_dev, (uint16_t)get16(buffer), get32(buffer + 4),
                                      buffer + 8, get16(buffer + 2));
            dl_unlock();
        }
        put32(buffer, ok);
        break;
    }
    case DL_PS2_RESPOND: {
        uint32_t ok = 0;
        if (size >= 8 && get32(buffer + 4) <= size - 8) {
            dl_lock();
            ok = dl_device_respond(&dl_dev, (enum dl_app_status)get32(buffer), buffer + 8,
                                   get32(buffer + 4));
            dl_unlock();
        }
        put32(buffer, ok);
        break;
    }
    case DL_PS2_EXECUTE_ACK: {
        uint32_t ok = size >= 12 &&
                      dl_inbox_execute_ack(get32(buffer), get32(buffer + 4), get32(buffer + 8));
        put32(buffer, ok);
        break;
    }
    default:
        put32(buffer, 0);
        break;
    }
    return buffer;
}

static void *receive(int function, void *data, int length)
{
    uint8_t *buffer = data;
    uint32_t timeout = length >= 4 ? get32(buffer) : 0;
    if (function != DL_PS2_RECV) {
        put32(buffer, 0);
        return buffer;
    }
    (void)dl_inbox_receive(buffer, DL_PS2_RPC_BUFFER, timeout);
    return buffer;
}

static void call_thread(void *argument)
{
    (void)argument;
    SifInitRpc(0);
    SifSetRpcQueue(&call_queue, GetThreadId());
    SifRegisterRpc(&call_server, DL_PS2_RPC_CALL, call, call_buffer, NULL, NULL, &call_queue);
    SifRpcLoop(&call_queue);
}

static void recv_thread(void *argument)
{
    (void)argument;
    SifInitRpc(0);
    SifSetRpcQueue(&recv_queue, GetThreadId());
    SifRegisterRpc(&recv_server, DL_PS2_RPC_RECV, receive, recv_buffer, NULL, NULL,
                   &recv_queue);
    SifRpcLoop(&recv_queue);
}

static int start(void (*entry)(void *))
{
    iop_thread_t thread = {
        .attr = TH_C, .option = 0, .thread = entry, .stacksize = 0x800,
        .priority = RPC_PRIORITY};
    int id = CreateThread(&thread);
    return id < 0 ? id : StartThread(id, NULL);
}

int dl_rpc_start(void)
{
    int result = start(call_thread);
    return result < 0 ? result : start(recv_thread);
}
