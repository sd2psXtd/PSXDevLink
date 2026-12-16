/* PS1 SDK device against the firmware reference responder (dl_sio_respond). */
#include "devlink/ps1.h"
#include "sio_exchange.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

/* Adapter model: a responder link behind the firmware exchange rules. */
typedef struct {
    dl_link link;
    unsigned slot;          /* slot the adapter sits in */
    uint16_t fastest;       /* lowest reload that still works */
    unsigned drop_every;    /* corrupt every n-th exchange (0: never) */
    unsigned exchanges, corrupted, max_length;
    bool unplugged;
    bool reset_next;
    const uint8_t *tx;
    size_t tx_length, offset;
    uint8_t *rx;
} adapter;

static bool exchange_byte(void *context, uint8_t out, bool last, uint8_t *in)
{
    adapter *a = context;
    (void)last;
    CHECK(a->offset < DL_FRAME_MAX);
    a->rx[a->offset] = out;
    *in = a->offset < a->tx_length ? a->tx[a->offset] : 0;
    ++a->offset;
    return true;
}

static size_t exchange(void *context, unsigned slot, uint16_t reload, const uint8_t *tx,
                       size_t tx_length, uint8_t rx[DL_FRAME_MAX])
{
    adapter *a = context;
    CHECK(tx_length >= DL_FRAME_OVERHEAD && tx_length <= DL_FRAME_MAX && tx[0] == DL_SIO_ID);
    if (a->unplugged || slot != a->slot) {
        return 0;
    }
    if (reload < a->fastest) {
        memset(rx, 0x5a, DL_FRAME_MAX);
        return reload + 2u < a->fastest ? 0 : tx_length; /* garbage or no ACK */
    }
    uint8_t reply[DL_FRAME_MAX];
    size_t reply_length;
    if (a->reset_next) {
        dl_frame reset = {.type = DL_RESET, .session = a->link.session};
        reply_length = dl_frame_encode(&reset, DL_TURNAROUND, reply);
        a->reset_next = false;
    } else {
        reply_length = dl_link_prepare(&a->link, reply);
    }
    a->tx = tx;
    a->tx_length = tx_length;
    a->rx = rx;
    a->offset = 1;
    rx[0] = DL_TURNAROUND;
    struct dl_sio_access access = {DL_SIO_BUS_PS1, true, true, false};
    CHECK(dl_sio_respond(&a->link, access, tx[0], reply, reply_length, exchange_byte, a) ==
          DL_SIO_COMPLETE);
    ++a->exchanges;
    if (a->offset > a->max_length) {
        a->max_length = (unsigned)a->offset;
    }
    if (a->drop_every && a->exchanges % a->drop_every == 0) {
        rx[20] ^= 0x40;
        ++a->corrupted;
    }
    return a->offset;
}

/* Host side: queue a request on the adapter link and run until it answers. */
static size_t host_request(dl_device *device, adapter *a, uint16_t command, uint32_t run,
                           const void *body, size_t length, uint8_t *out, dl_packet *response)
{
    static uint32_t request_id = 100;
    uint8_t raw[DL_PAYLOAD_MAX];
    dl_packet request = {command, DL_APP_REQUEST, DL_APP_OK, ++request_id, run, body, length};
    size_t raw_length = dl_packet_encode(&request, raw);
    CHECK(raw_length && dl_link_queue(&a->link, raw, raw_length));
    for (unsigned i = 0; i < 200; ++i) {
        CHECK(dl_device_poll(device) != DL_POLL_NO_ADAPTER);
        size_t n;
        while ((n = dl_link_take(&a->link, out, DL_PAYLOAD_MAX))) {
            CHECK(dl_packet_decode(response, out, n));
            if (response->kind == DL_APP_RESPONSE) {
                CHECK(response->command == command && response->request_id == request_id &&
                      response->run_id == run);
                return n;
            }
        }
    }
    CHECK(0 && "no response");
    return 0;
}

static unsigned handled_events, handled_requests;

static enum dl_app_status handler(void *context, dl_device *device, const dl_packet *packet,
                                  uint8_t *reply, size_t *reply_length)
{
    (void)context;
    (void)device;
    if (packet->kind == DL_APP_EVENT) {
        CHECK(!reply && packet->command == 0x7000);
        ++handled_events;
        return DL_APP_OK;
    }
    ++handled_requests;
    if (packet->command == 0x7001) {
        reply[0] = (uint8_t)packet->length;
        *reply_length = 1;
        return DL_APP_OK;
    }
    if (packet->command == 0x7002) {
        return DL_APP_DEFERRED;
    }
    return DL_APP_NOT_SUPPORTED;
}

static size_t collect_tty(adapter *a, uint8_t *out, size_t capacity)
{
    uint8_t raw[DL_PAYLOAD_MAX];
    size_t n, total = 0;
    while ((n = dl_link_take(&a->link, raw, sizeof(raw)))) {
        dl_packet packet;
        CHECK(dl_packet_decode(&packet, raw, n));
        if (packet.kind == DL_APP_EVENT && packet.command == DL_CMD_TTY_OUT) {
            CHECK(total + packet.length <= capacity);
            memcpy(out + total, packet.body, packet.length);
            total += packet.length;
        }
    }
    return total;
}

static void test_search_link_calibrate(void)
{
    static adapter a;
    static dl_device device;
    dl_link_init(&a.link, DL_RESPONDER);
    a.slot = 0;
    a.fastest = 0x12;
    dl_ps1_init(&device, exchange, &a, 7);
    device.gap = 0;
    device.identity = "test device";
    /* Slot 2 first: no adapter there, so the search moves to slot 1. */
    unsigned polls = 0;
    while (!dl_device_linked(&device)) {
        CHECK(++polls < 20);
        (void)dl_device_poll(&device);
    }
    CHECK(device.slot == 0 && device.adapter[0] && !device.adapter[1]);
    CHECK(device.rate == 0x12);
    CHECK(a.link.session == device.link.session && a.link.active);

    uint8_t out[DL_PAYLOAD_MAX];
    dl_packet response;
    host_request(&device, &a, DL_CMD_GET_INFO, 0, NULL, 0, out, &response);
    CHECK(response.status == DL_APP_OK && response.length == 11 &&
          !memcmp(response.body, "test device", 11));
    host_request(&device, &a, DL_CMD_PING, 0, "abc", 3, out, &response);
    CHECK(response.status == DL_APP_OK && response.length == 3 && !memcmp(response.body, "abc", 3));
    host_request(&device, &a, 0x7777, 0, NULL, 0, out, &response);
    CHECK(response.status == DL_APP_NOT_SUPPORTED);

    /* The calibrated rate stops working: fall back to standard, keep the link. */
    a.fastest = 0x40;
    for (unsigned i = 0; i < 10; ++i) {
        (void)dl_device_poll(&device);
    }
    CHECK(dl_device_linked(&device) && device.rate == DL_PS1_RELOAD_STANDARD);
}

static void test_handler_tty_and_loss(void)
{
    static adapter a;
    static dl_device device;
    dl_link_init(&a.link, DL_RESPONDER);
    a.slot = 1;
    a.fastest = 2;
    dl_ps1_init(&device, exchange, &a, 0xffffffffu); /* seed wraps past zero */
    device.gap = 0;
    device.handler = handler;
    while (!dl_device_linked(&device)) {
        (void)dl_device_poll(&device);
    }
    CHECK(device.link.session == 1 && device.rate == 2);
    a.drop_every = 5;

    uint8_t out[DL_PAYLOAD_MAX];
    dl_packet response;
    host_request(&device, &a, 0x7001, 9, "xyz", 3, out, &response);
    CHECK(response.status == DL_APP_OK && response.length == 1 && response.body[0] == 3);
    host_request(&device, &a, DL_CMD_GET_INFO, 0, NULL, 0, out, &response);
    CHECK(response.status == DL_APP_NOT_SUPPORTED && handled_requests == 2);

    /* Events in order with requests; TTY_IN lands in the input buffer. */
    uint8_t raw[DL_PAYLOAD_MAX];
    dl_packet event = {0x7000, DL_APP_EVENT, DL_APP_OK, 0, 0, NULL, 0};
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&event, raw)));
    }
    dl_packet input = {DL_CMD_TTY_IN, DL_APP_EVENT, DL_APP_OK, 0, 0, (const uint8_t *)"hi\n", 3};
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&input, raw)));
    host_request(&device, &a, DL_CMD_PING, 0, NULL, 0, out, &response);
    CHECK(handled_events == 3 && dl_device_tty_available(&device) == 3);
    char line[8] = {0};
    CHECK(dl_device_tty_read(&device, line, sizeof(line)) == 3 && !strcmp(line, "hi\n"));

    /* TTY output: 5000 bytes through a 2 KiB buffer, nothing lost, in order. */
    static uint8_t expected[5000], received[6000];
    size_t got = 0;
    for (size_t i = 0; i < sizeof(expected); ++i) {
        expected[i] = (uint8_t)('a' + i % 26);
    }
    for (size_t i = 0; i < sizeof(expected); i += 100) {
        for (size_t j = 0; j < 100; ++j) {
            dl_device_printf(&device, "%c", expected[i + j]);
        }
        got += collect_tty(&a, received + got, sizeof(received) - got);
    }
    for (unsigned i = 0; i < 200 && dl_device_busy(&device); ++i) {
        (void)dl_device_poll(&device);
        got += collect_tty(&a, received + got, sizeof(received) - got);
    }
    for (unsigned i = 0; i < 20; ++i) {
        (void)dl_device_poll(&device);
        got += collect_tty(&a, received + got, sizeof(received) - got);
    }
    CHECK(got == sizeof(expected) && !memcmp(received, expected, got));
    CHECK(device.tty_dropped == 0 && a.corrupted > 10);
    CHECK(a.max_length <= DL_FRAME_MAX);

    /* Unplugged: the session ends after a few misses; the adapter slot is kept. */
    a.unplugged = true;
    dl_device_puts(&device, "offline");
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(dl_device_poll(&device) == DL_POLL_NO_ADAPTER);
    }
    CHECK(!dl_device_linked(&device) && device.slot == 1 && !dl_device_busy(&device));
}

static void test_streaming_rate(void)
{
    /* Host to console: frames should flow at about one per exchange. */
    static adapter a;
    static dl_device device;
    dl_link_init(&a.link, DL_RESPONDER);
    a.slot = 1;
    a.fastest = 2;
    dl_ps1_init(&device, exchange, &a, 1);
    device.gap = 0;
    device.handler = handler;
    while (!dl_device_linked(&device)) {
        (void)dl_device_poll(&device);
    }
    uint8_t raw[DL_PAYLOAD_MAX] = {0};
    dl_packet event = {0x7000, DL_APP_EVENT, DL_APP_OK, 0, 0, raw + DL_APP_HEADER,
                       DL_APP_MAX_BODY};
    size_t length = dl_packet_encode(&event, raw);
    unsigned queued = 0, polls = 0;
    handled_events = 0;
    while (handled_events < 200) {
        while (queued < 200 && dl_link_queue(&a.link, raw, length)) {
            ++queued;
        }
        (void)dl_device_poll(&device);
        CHECK(++polls < 400);
    }
    printf("streaming: 200 full frames in %u exchanges\n", polls);
    CHECK(polls <= 230);
}

static void test_format(void)
{
    char text[64];
    CHECK(dl_format(text, sizeof(text), "%d %u %x %X %5s|%-4d|%04x %c %%", -12, 34u, 0xabu,
                    0xcdu, "ab", 7, 0x1fu, 'z') == 32);
    CHECK(!strcmp(text, "-12 34 ab CD    ab|7   |001f z %"));
    CHECK(dl_format(text, 4, "%s", "abcdef") == 6 && !strcmp(text, "abc"));
    CHECK(dl_format(text, sizeof(text), "%lu %ld", 4000000000ul, -5l) == 13);
}

/* Generic device (no calibration): a deferred request holds back later
 * packets until dl_device_respond, and responses keep their order. */
static void test_deferred(void)
{
    static adapter a;
    static dl_device device;
    dl_link_init(&a.link, DL_RESPONDER);
    a.slot = 1;
    dl_device_init(&device, exchange, &a, 40);
    device.gap = 0;
    device.handler = handler;
    unsigned polls = 0;
    while (!dl_device_linked(&device)) {
        CHECK(++polls < 20);
        (void)dl_device_poll(&device);
    }
    CHECK(device.rate == 0);
    uint8_t raw[DL_PAYLOAD_MAX], out[DL_PAYLOAD_MAX];
    dl_packet deferred = {0x7002, DL_APP_REQUEST, DL_APP_OK, 1, 9, NULL, 0};
    dl_packet ping = {DL_CMD_PING, DL_APP_REQUEST, DL_APP_OK, 2, 9, (const uint8_t *)"x", 1};
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&deferred, raw)));
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&ping, raw)));
    for (unsigned i = 0; i < 20; ++i) {
        (void)dl_device_poll(&device);
        CHECK(!dl_link_take(&a.link, out, sizeof(out)));
    }
    CHECK(device.deferred && dl_device_busy(&device));
    CHECK(!dl_device_respond(&device, DL_APP_DEFERRED, NULL, 0));
    CHECK(dl_device_respond(&device, DL_APP_OK, "done", 4));
    CHECK(!dl_device_respond(&device, DL_APP_OK, NULL, 0));
    uint32_t expected = 1;
    for (unsigned i = 0; i < 40 && expected <= 2; ++i) {
        (void)dl_device_poll(&device);
        size_t n;
        dl_packet response;
        while ((n = dl_link_take(&a.link, out, sizeof(out)))) {
            CHECK(dl_packet_decode(&response, out, n) && response.kind == DL_APP_RESPONSE);
            CHECK(response.request_id == expected && response.run_id == 9);
            if (expected == 1) {
                CHECK(response.command == 0x7002 && response.length == 4 &&
                      !memcmp(response.body, "done", 4));
            } else {
                CHECK(response.command == DL_CMD_PING && response.length == 1);
            }
            ++expected;
        }
    }
    CHECK(expected == 3 && !device.deferred);
}

static void test_response_ack(void)
{
    static adapter a;
    static dl_device device;
    dl_link_init(&a.link, DL_RESPONDER);
    a.slot = 1;
    dl_device_init(&device, exchange, &a, 14);
    device.gap = 0;
    device.handler = handler;
    for (unsigned i = 0; i < 10 && !dl_device_linked(&device); ++i) {
        (void)dl_device_poll(&device);
    }
    CHECK(dl_device_linked(&device));

    (void)dl_device_poll(&device); /* consume the duplicate HELLO reply */

    /* Earlier output wraps the sequence before the tracked response. */
    a.link.next_rx = device.link.tx_base = device.link.tx_next = device.link.tx_high = 0xfffe;
    device.link.tx_limit = (uint16_t)(device.link.tx_base + DL_LINK_SLOTS);
    CHECK(dl_device_send_event(&device, DL_CMD_TTY_OUT, 0, "a", 1));
    CHECK(dl_device_send_event(&device, DL_CMD_TTY_OUT, 0, "b", 1));

    uint8_t raw[DL_PAYLOAD_MAX];
    dl_packet deferred = {0x7002, DL_APP_REQUEST, DL_APP_OK, 1, 9, NULL, 0};
    dl_packet ping = {DL_CMD_PING, DL_APP_REQUEST, DL_APP_OK, 2, 9, NULL, 0};
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&deferred, raw)));
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&ping, raw)));
    (void)dl_device_poll(&device);
    CHECK(dl_device_respond_tracked(&device, DL_APP_OK, NULL, 0));
    (void)dl_device_poll(&device);
    CHECK(device.link.tx_base == 0xffff && device.response_ack == DL_RESPONSE_PENDING);
    (void)dl_device_poll(&device);
    CHECK(device.link.tx_base == 0 && device.response_ack == DL_RESPONSE_PENDING);
    (void)dl_device_poll(&device);
    CHECK(device.link.tx_base == 1 && device.response_ack == DL_RESPONSE_ACKED);
    CHECK(device.link.rx_count == 1);
    CHECK(dl_device_finish_response(&device));
    (void)dl_device_poll(&device);
    CHECK(device.link.rx_count == 0);

    /* A link-level RESET drops an in-flight response even with the same ID. */
    ++deferred.request_id;
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&deferred, raw)));
    (void)dl_device_poll(&device);
    CHECK(dl_device_respond_tracked(&device, DL_APP_OK, NULL, 0));
    (void)dl_device_poll(&device);
    CHECK(device.response_ack == DL_RESPONSE_PENDING);
    a.reset_next = true;
    (void)dl_device_poll(&device);
    CHECK(device.link.session == 15 && !dl_device_linked(&device));
    CHECK(device.response_ack == DL_RESPONSE_LOST && !dl_device_finish_response(&device));

    for (unsigned i = 0; i < 10 && !dl_device_linked(&device); ++i) {
        (void)dl_device_poll(&device);
    }
    CHECK(dl_device_linked(&device));

    (void)dl_device_poll(&device); /* consume the duplicate HELLO reply */

    /* Finish on timeout cancels a response still waiting to go out. */
    ++deferred.request_id;
    CHECK(dl_link_queue(&a.link, raw, dl_packet_encode(&deferred, raw)));
    (void)dl_device_poll(&device);
    CHECK(dl_device_respond_tracked(&device, DL_APP_OK, NULL, 0));
    CHECK(!dl_device_finish_response(&device));
    CHECK(!device.link.session && !dl_device_busy(&device));
}

/* PS2 transport: every exchange clocks DL_FRAME_MAX bytes, the bytes after
 * the adapter's frame are zero, and there is no rate calibration. */
static size_t exchange_ps2(void *context, unsigned slot, uint16_t rate, const uint8_t *tx,
                           size_t tx_length, uint8_t rx[DL_FRAME_MAX])
{
    size_t n = exchange(context, slot, rate, tx, tx_length, rx);
    if (!n) {
        return 0;
    }
    memset(rx + n, 0, DL_FRAME_MAX - n);
    return DL_FRAME_MAX;
}

static void test_ps2_exchange(void)
{
    static adapter a;
    static dl_device device;
    dl_link_init(&a.link, DL_RESPONDER);
    a.slot = 1;
    dl_device_init(&device, exchange_ps2, &a, 77);
    device.gap = 0;
    device.identity = "ps2";
    unsigned polls = 0;
    while (!dl_device_linked(&device)) {
        CHECK(++polls < 20);
        (void)dl_device_poll(&device);
    }
    uint8_t out[DL_PAYLOAD_MAX];
    dl_packet response;
    host_request(&device, &a, DL_CMD_GET_INFO, 1, NULL, 0, out, &response);
    CHECK(response.status == DL_APP_OK && response.length == 3 && !memcmp(response.body, "ps2", 3));
    static uint8_t big[DL_APP_MAX_BODY];
    memset(big, 0xa5, sizeof(big));
    host_request(&device, &a, DL_CMD_PING, 1, big, sizeof(big), out, &response);
    CHECK(response.length == sizeof(big) && !memcmp(response.body, big, sizeof(big)));
}

int main(void)
{
    test_format();
    test_search_link_calibrate();
    test_handler_tty_and_loss();
    test_streaming_rate();
    test_deferred();
    test_response_ack();
    test_ps2_exchange();
    puts("device tests passed");
    return 0;
}
