#undef NDEBUG
/* Launcher as the handler of a PS1 SDK device, against a simulated adapter
 * (responder link, PS1 exchange-length rule). */
#include "launcher.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static dl_link peer;
static unsigned char ram[0x10000];
static bool unplugged, corrupt_reply;

static size_t exchange(void *ctx, unsigned slot, uint16_t reload, const uint8_t *tx,
                       size_t tx_length, uint8_t rx[DL_FRAME_MAX])
{
    (void)ctx; (void)reload;
    if (unplugged || slot != 1) return 0;
    uint8_t reply[DL_FRAME_MAX] = {0}, in[DL_FRAME_MAX] = {0};
    size_t reply_length = dl_link_prepare(&peer, reply);
    size_t length = dl_exchange_length(reply_length, tx, tx_length);
    assert(length >= tx_length && length <= DL_FRAME_MAX);
    memcpy(in, tx, tx_length);
    memcpy(rx, reply, DL_FRAME_MAX);
    rx[0] = DL_TURNAROUND;
    (void)dl_link_complete(&peer, reply, in, length);
    if (corrupt_reply) rx[10] ^= 0x80;
    return length;
}

static bool write_mem(void *ctx, uint32_t a, const uint8_t *p, size_t n) {
    (void)ctx; assert(a >= DL_PSX_APP_RAM_MIN && a - DL_PSX_APP_RAM_MIN + n <= sizeof(ram));
    memcpy(ram + (a - DL_PSX_APP_RAM_MIN), p, n); return true;
}
static bool zero_mem(void *ctx, uint32_t a, size_t n) {
    (void)ctx; assert(a >= DL_PSX_APP_RAM_MIN && a - DL_PSX_APP_RAM_MIN + n <= sizeof(ram));
    memset(ram + (a - DL_PSX_APP_RAM_MIN), 0, n); return true;
}

static dl_device device;
static dl_ps1_launcher l;

static void send(uint16_t cmd, uint8_t kind, uint32_t run, const uint8_t *body, size_t size)
{
    uint8_t raw[DL_PAYLOAD_MAX];
    dl_packet p = {cmd, kind, DL_APP_OK, 42, run, body, size};
    size_t n = dl_packet_encode(&p, raw);
    assert(n);
    while (!dl_link_queue(&peer, raw, n)) assert(dl_device_poll(&device) == DL_POLL_EXCHANGED);
}

static uint8_t request(uint16_t cmd, uint32_t run, const uint8_t *body, size_t size, uint8_t *reply)
{
    send(cmd, DL_APP_REQUEST, run, body, size);
    for (unsigned i = 0; i < 100; i++) {
        (void)dl_device_poll(&device);
        uint8_t raw[DL_PAYLOAD_MAX];
        size_t n = dl_link_take(&peer, raw, sizeof(raw));
        dl_packet p;
        if (n && dl_packet_decode(&p, raw, n) && p.kind == DL_APP_RESPONSE) {
            assert(p.command == cmd && p.request_id == 42 && p.run_id == run);
            if (reply) memcpy(reply, p.body, p.length);
            return p.status;
        }
    }
    assert(0); return 0xff;
}

static void upload(uint32_t run, const uint8_t *image, size_t size, uint32_t crc)
{
    uint8_t body[DL_APP_MAX_BODY];
    body[0] = 1; dl_put32(body + 1, (uint32_t)size); dl_put32(body + 5, crc);
    assert(request(0x100, run, body, 9, NULL) == DL_APP_OK);
    for (uint32_t off = 0; off < size;) {
        size_t n = size - off; if (n > DL_APP_DATA_STEP) n = DL_APP_DATA_STEP;
        dl_put32(body, off); memcpy(body + 4, image + off, n);
        send(0x101, DL_APP_EVENT, run, body, n + 4);
        off += (uint32_t)n;
    }
}

static void connect(uint32_t seed)
{
    unplugged = false;
    dl_link_init(&peer, DL_RESPONDER);
    dl_ps1_init(&device, exchange, NULL, seed);
    device.identity = "test loader";
    device.handler = dl_ps1_launcher_handle;
    device.handler_context = &l;
    device.gap = 0;
    for (unsigned i = 0; i < 20 && !dl_device_linked(&device); i++) (void)dl_device_poll(&device);
    assert(dl_device_linked(&device));
}

int main(void)
{
    uint8_t image[4096] = {0}, body[DL_APP_MAX_BODY], reply[DL_APP_MAX_BODY];
    struct dl_psx_exe_plan plan;
    struct dl_ps1_execution execution;
    struct dl_psx_exe_memory mem = {DL_PSX_APP_RAM_MIN, DL_PSX_APP_RAM_MIN + sizeof(ram),
                                    DL_PSX_APP_RAM_MIN + sizeof(ram), 1024, NULL, write_mem,
                                    zero_mem, 0};
    assert(dl_ps1_launcher_init(&l, &mem));
    connect(0);
    memcpy(image, "PS-X EXE", 8); dl_put32(image + 0x10, DL_PSX_APP_RAM_MIN);
    dl_put32(image + 0x18, DL_PSX_APP_RAM_MIN); dl_put32(image + 0x1c, 2048); image[2048] = 0x42;
    uint32_t crc = dl_crc32(image, sizeof(image));

    assert(request(0x1, 0, NULL, 0, reply) == DL_APP_OK && !memcmp(reply, "test loader", 11));
    assert(request(0x102, 9, NULL, 0, NULL) == DL_APP_WRONG_STATE);

    /* Upload with DATA events, verify, status. */
    upload(9, image, sizeof(image), crc);
    assert(request(0x102, 9, NULL, 0, NULL) == DL_APP_OK);
    assert(dl_ps1_launcher_plan(&l, &plan) && plan.pc == DL_PSX_APP_RAM_MIN && ram[0] == 0x42);
    assert(request(0x3, 0, NULL, 0, reply) == DL_APP_OK && reply[0] == DL_PS1_READY &&
           dl_get32(reply + 2) == sizeof(image) && dl_get32(reply + 6) == sizeof(image));

    /* EXECUTE validation. */
    assert(request(0x104, 8, NULL, 0, NULL) == DL_APP_WRONG_STATE);
    body[0] = 'x'; assert(request(0x104, 9, body, 1, NULL) == DL_APP_INVALID);
    body[0] = 0xc0; body[1] = 0; assert(request(0x104, 9, body, 2, NULL) == DL_APP_INVALID);
    assert(request(0x103, 8, NULL, 0, NULL) == DL_APP_WRONG_STATE && dl_ps1_launcher_plan(&l, &plan));
    assert(request(0x103, 9, NULL, 0, NULL) == DL_APP_OK && !dl_ps1_launcher_plan(&l, &plan));

    /* Bad CRC fails at END. */
    upload(10, image, sizeof(image), 0);
    assert(request(0x102, 10, NULL, 0, NULL) == DL_APP_CHECKSUM && !dl_ps1_launcher_plan(&l, &plan));

    /* A rejected DATA event (wrong offset) latches and fails END. */
    body[0] = 1; dl_put32(body + 1, sizeof(image)); dl_put32(body + 5, crc);
    assert(request(0x100, 11, body, 9, NULL) == DL_APP_OK);
    assert(request(0x100, 12, body, 9, NULL) == DL_APP_BUSY);
    dl_put32(body, 100); body[4] = 0; send(0x101, DL_APP_EVENT, 11, body, 5);
    assert(request(0x102, 11, NULL, 0, NULL) == DL_APP_INVALID);

    /* Full run with arguments up to the maximum body; lossy link. */
    upload(13, image, sizeof(image), crc);
    corrupt_reply = true;
    for (unsigned i = 0; i < 3; i++) assert(dl_device_poll(&device) == DL_POLL_BAD_FRAME);
    corrupt_reply = false;
    assert(request(0x102, 13, NULL, 0, NULL) == DL_APP_OK);
    memset(body, 'a', sizeof(body)); body[sizeof(body) - 1] = 0;
    assert(request(0x104, 13, body, sizeof(body), reply) == DL_APP_OK);
    for (unsigned i = 0; i < 10 && !dl_ps1_launcher_take_execution(&l, &device, &execution); i++)
        (void)dl_device_poll(&device);
    assert(execution.run == 13 && execution.plan.pc == DL_PSX_APP_RAM_MIN &&
           execution.arguments_length == sizeof(body) && !memcmp(execution.arguments, body, sizeof(body)));
    assert(!dl_ps1_launcher_take_execution(&l, &device, &execution));

    /* An EXECUTE whose response is not yet acknowledged is not taken; a
     * lost session cancels it. */
    connect(100);
    dl_ps1_launcher_reset(&l);
    upload(14, image, sizeof(image), crc);
    assert(request(0x102, 14, NULL, 0, NULL) == DL_APP_OK);
    send(0x104, DL_APP_REQUEST, 14, NULL, 0);
    for (unsigned i = 0; i < 20 && !l.execution_session; i++) (void)dl_device_poll(&device);
    assert(l.execution_session && dl_device_busy(&device));
    assert(!dl_ps1_launcher_take_execution(&l, &device, &execution));
    unplugged = true;
    for (unsigned i = 0; i < 4; i++) assert(dl_device_poll(&device) == DL_POLL_NO_ADAPTER);
    assert(!dl_device_linked(&device));
    assert(!dl_ps1_launcher_take_execution(&l, &device, &execution));
    puts("PS1 launcher tests passed");
    return 0;
}
