#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "devlink/link.h"
#include "devlink/usb.h"

static void test_golden(const char *path)
{
    FILE *file = fopen(path, "r");
    assert(file);
    char layer[4], name[24], hex[2 * DL_FRAME_MAX + 1];
    unsigned count = 0;
    while (fscanf(file, "%3s %23s %512s", layer, name, hex) == 3) {
        uint8_t wire[DL_FRAME_MAX], encoded[DL_FRAME_MAX];
        size_t length = strlen(hex) / 2;
        assert(strlen(hex) % 2 == 0 && length <= sizeof(wire));
        for (size_t i = 0; i < length; ++i) {
            unsigned byte;
            assert(sscanf(hex + 2 * i, "%2x", &byte) == 1);
            wire[i] = (uint8_t)byte;
        }
        if (!strcmp(layer, "SIO")) {
            dl_frame frame;
            assert(dl_frame_peek_length(wire, length) == length);
            assert(dl_frame_decode(&frame, wire, length));
            assert(dl_frame_encode(&frame, wire[0], encoded) == length);
            assert(!memcmp(wire, encoded, length));
            assert(!dl_frame_decode(&frame, wire, length - 1));
            wire[length - 1] ^= 1;
            assert(!dl_frame_decode(&frame, wire, length));
        } else {
            assert(!strcmp(layer, "USB"));
            dl_usb_decoder decoder = {0};
            dl_usb_record record;
            for (size_t i = 0; i + 1 < length; ++i) {
                assert(dl_usb_feed(&decoder, wire[i], &record) == DL_USB_MORE);
            }
            assert(dl_usb_feed(&decoder, wire[length - 1], &record) == DL_USB_RECORD);
            assert(dl_usb_encode(&record, encoded) == length);
            assert(!memcmp(wire, encoded, length));
        }
        ++count;
    }
    assert(count == 10 && feof(file));
    fclose(file);
}

static void test_frame_rules(void)
{
    uint8_t wire[DL_FRAME_MAX + 8];
    dl_frame frame = {.type = DL_DATA, .session = 7, .length = 3, .payload = {1, 2, 3}};
    size_t length = dl_frame_encode(&frame, DL_SIO_ID, wire);
    assert(length == DL_FRAME_OVERHEAD + 3);
    memset(wire + length, 0xa5, 8); /* padding after the CRC is ignored */
    dl_frame decoded;
    assert(dl_frame_decode(&decoded, wire, length + 8) && decoded.length == 3);
    assert(dl_frame_peek_length(wire, DL_LENGTH_KNOWN - 1) == 0);
    assert(dl_frame_peek_length(wire, DL_LENGTH_KNOWN) == length);
    assert(dl_exchange_length(DL_FRAME_OVERHEAD, wire, DL_LENGTH_KNOWN) == length);
    assert(dl_exchange_length(200, wire, DL_LENGTH_KNOWN) == 200);
    frame.length = DL_PAYLOAD_MAX + 1;
    assert(!dl_frame_encode(&frame, DL_SIO_ID, wire));
    frame = (dl_frame){.type = DL_HELLO, .session = 1, .length = 1};
    assert(!dl_frame_encode(&frame, DL_SIO_ID, wire));
    frame = (dl_frame){.type = DL_IDLE, .window = 1};
    assert(!dl_frame_encode(&frame, DL_SIO_ID, wire));
    frame = (dl_frame){.type = DL_ACK, .session = 1, .flags = 2};
    assert(!dl_frame_encode(&frame, DL_SIO_ID, wire));
}

/* One PS1-style exchange. drop_console/drop_adapter corrupt the frame that
 * the other side receives; abort skips both completions. */
static void exchange(dl_link *console, dl_link *adapter, bool drop_console, bool drop_adapter)
{
    uint8_t tx[DL_FRAME_MAX] = {0}, rx[DL_FRAME_MAX] = {0};
    size_t tx_length = dl_link_prepare(console, tx);
    size_t rx_length = dl_link_prepare(adapter, rx);
    assert(tx_length && rx_length);
    size_t length = tx_length > rx_length ? tx_length : rx_length;
    uint8_t to_adapter[DL_FRAME_MAX], to_console[DL_FRAME_MAX];
    memcpy(to_adapter, tx, sizeof(tx));
    memcpy(to_console, rx, sizeof(rx));
    if (drop_console) {
        to_adapter[5] ^= 1;
    }
    if (drop_adapter) {
        to_console[5] ^= 1;
    }
    dl_link_complete(adapter, rx, to_adapter, length);
    dl_link_complete(console, tx, to_console, length);
}

static void connect(dl_link *console, dl_link *adapter, uint32_t session)
{
    dl_link_init(console, DL_INITIATOR);
    dl_link_init(adapter, DL_RESPONDER);
    assert(dl_link_start(console, session));
    for (unsigned i = 0; i < 3; ++i) {
        exchange(console, adapter, false, false);
    }
    assert(console->active && adapter->active);
}

static void test_handshake(void)
{
    static dl_link console, adapter;
    dl_link_init(&console, DL_INITIATOR);
    dl_link_init(&adapter, DL_RESPONDER);
    uint8_t byte = 0x5a;
    assert(!dl_link_queue(&console, &byte, 1));
    assert(!dl_link_start(&console, 0));
    assert(dl_link_start(&console, 99));
    assert(!dl_link_start(&console, 99));
    uint8_t tx[DL_FRAME_MAX], repeated[DL_FRAME_MAX];
    size_t length = dl_link_prepare(&console, tx);
    assert(length == DL_FRAME_OVERHEAD + DL_HELLO_PAYLOAD);
    assert(dl_link_prepare(&console, repeated) == length); /* aborted exchange */
    assert(!memcmp(tx, repeated, length));
    exchange(&console, &adapter, false, true); /* lose the first responder HELLO */
    assert(!console.active && adapter.active);
    exchange(&console, &adapter, false, false);
    assert(console.active);

    /* Receive limits travel in HELLO. */
    static dl_link small;
    dl_link_init(&small, DL_INITIATOR);
    small.rx_max = 64;
    dl_link_init(&adapter, DL_RESPONDER);
    assert(dl_link_start(&small, 5));
    exchange(&small, &adapter, false, false);
    exchange(&small, &adapter, false, false);
    assert(adapter.peer_max == 64 && small.peer_max == DL_PAYLOAD_MAX);
    uint8_t big[65] = {0};
    assert(!dl_link_queue(&adapter, big, 65) && dl_link_queue(&adapter, big, 64));

    /* An unbound adapter (power cycle) drops the console session. */
    connect(&console, &adapter, 100);
    dl_link_init(&adapter, DL_RESPONDER);
    exchange(&console, &adapter, false, false);
    assert(!console.active && !console.session);
}

/* Streaming: with the window open, every exchange carries a new frame. */
static void test_streaming(void)
{
    static dl_link console, adapter;
    connect(&console, &adapter, 7);
    uint8_t payload[DL_PAYLOAD_MAX], out[DL_PAYLOAD_MAX];
    unsigned sent = 0, received = 0;
    for (unsigned poll = 0; poll < 200; ++poll) {
        while (sent < 150) {
            memset(payload, (int)sent, sizeof(payload));
            payload[0] = (uint8_t)sent;
            if (!dl_link_queue(&adapter, payload, sizeof(payload)))
                break;
            ++sent;
        }
        exchange(&console, &adapter, false, false);
        size_t length;
        while ((length = dl_link_take(&console, out, sizeof(out))) != 0) {
            assert(length == DL_PAYLOAD_MAX && out[0] == (uint8_t)received);
            ++received;
        }
    }
    assert(received == 150);
    /* After a two-exchange start-up, one frame per exchange. */
    assert(adapter.exchanges < 3 + 150 + 205);

    connect(&console, &adapter, 8);
    unsigned exchanges = 0;
    sent = received = 0;
    while (received < 100) {
        while (sent < 100 && dl_link_queue(&adapter, payload, 100))
            ++sent;
        exchange(&console, &adapter, false, false);
        ++exchanges;
        while (dl_link_take(&console, out, sizeof(out)))
            ++received;
    }
    assert(exchanges <= 102);
}

/* Loss in both directions, a full receiver and sequence wrap. */
static void test_loss_and_wrap(void)
{
    static dl_link console, adapter;
    connect(&console, &adapter, 9);
    console.tx_base = console.tx_next = console.tx_high = console.tx_limit = 0xfff0;
    adapter.next_rx = 0xfff0;
    adapter.tx_base = adapter.tx_next = adapter.tx_high = adapter.tx_limit = 0xfffa;
    console.next_rx = 0xfffa;
    exchange(&console, &adapter, false, false); /* refresh windows */

    uint8_t payload[50], out[DL_PAYLOAD_MAX];
    unsigned to_adapter = 0, to_console = 0, at_adapter = 0, at_console = 0;
    unsigned taken = 0;
    for (unsigned poll = 0; poll < 400 && (at_adapter < 60 || at_console < 60); ++poll) {
        memset(payload, 0, sizeof(payload));
        payload[0] = (uint8_t)to_adapter;
        while (to_adapter < 60 && dl_link_queue(&console, payload, sizeof(payload)))
            payload[0] = (uint8_t)++to_adapter;
        payload[0] = (uint8_t)to_console;
        while (to_console < 60 && dl_link_queue(&adapter, payload, sizeof(payload)))
            payload[0] = (uint8_t)++to_console;
        exchange(&console, &adapter, poll % 7 == 3, poll % 5 == 1);
        size_t length;
        while ((length = dl_link_take(&adapter, out, sizeof(out))) != 0) {
            assert(length == sizeof(payload) && out[0] == (uint8_t)at_adapter);
            ++at_adapter;
        }
        /* A slow console: take at most one frame every third exchange. */
        if (poll % 3 == 0 && (length = dl_link_take(&console, out, sizeof(out))) != 0) {
            assert(length == sizeof(payload) && out[0] == (uint8_t)at_console);
            ++at_console;
            ++taken;
        }
    }
    assert(at_adapter == 60 && at_console == 60 && taken == 60);
    for (unsigned i = 0; i < 4; ++i)
        exchange(&console, &adapter, false, false);
    assert(!console.tx_count && !adapter.tx_count);
}

static void test_reset(void)
{
    static dl_link console, adapter;
    connect(&console, &adapter, 11);
    uint8_t byte = 1;
    assert(dl_link_queue(&console, &byte, 1));
    uint8_t rx[DL_FRAME_MAX], tx[DL_FRAME_MAX];
    dl_frame reset = {.type = DL_RESET, .session = 11};
    size_t rx_length = dl_frame_encode(&reset, DL_TURNAROUND, rx);
    size_t tx_length = dl_link_prepare(&console, tx);
    assert(dl_link_complete(&console, tx, rx, rx_length > tx_length ? rx_length : tx_length));
    assert(!console.active && console.session == 11 && !console.tx_count);
    exchange(&console, &adapter, false, false);
    exchange(&console, &adapter, false, false);
    assert(console.active);
}

/* A console that powers up again with the same session ID (fixed seed) is
   a new session: the adapter drops the old sequence state. Calibration
   probes (HELLO with window 0) in a running session are not. */
static void test_same_session_restart(void)
{
    static dl_link console, adapter;
    connect(&console, &adapter, 0x0e2b0e0b);
    uint8_t byte = 0x42, out[DL_PAYLOAD_MAX];
    for (unsigned i = 0; i < 3; ++i) {
        assert(dl_link_queue(&console, &byte, 1) && dl_link_queue(&adapter, &byte, 1));
        for (unsigned j = 0; j < 4; ++j)
            exchange(&console, &adapter, false, false);
        assert(dl_link_take(&adapter, out, sizeof(out)) == 1);
        assert(dl_link_take(&console, out, sizeof(out)) == 1);
    }
    uint32_t starts = adapter.starts;
    assert(adapter.established && adapter.next_rx == 3);

    /* Probe: HELLO with window 0 and no acknowledgement. */
    uint8_t tx[DL_FRAME_MAX], rx[DL_FRAME_MAX];
    dl_frame probe = {.type = DL_HELLO, .session = 0x0e2b0e0b, .length = DL_HELLO_PAYLOAD,
                      .payload = {DL_PAYLOAD_MAX & 0xff, DL_PAYLOAD_MAX >> 8}};
    size_t tx_length = dl_frame_encode(&probe, DL_SIO_ID, tx);
    size_t rx_length = dl_link_prepare(&adapter, rx);
    assert(dl_link_complete(&adapter, rx, tx, tx_length > rx_length ? tx_length : rx_length));
    assert(adapter.starts == starts && adapter.next_rx == 3);

    /* Power cycle: the console starts over with the same ID. */
    dl_link_init(&console, DL_INITIATOR);
    assert(dl_link_start(&console, 0x0e2b0e0b));
    for (unsigned i = 0; i < 3; ++i)
        exchange(&console, &adapter, false, false);
    assert(console.active && adapter.active && adapter.starts == starts + 1);
    assert(dl_link_queue(&console, &byte, 1) && dl_link_queue(&adapter, &byte, 1));
    for (unsigned j = 0; j < 4; ++j)
        exchange(&console, &adapter, false, false);
    assert(dl_link_take(&adapter, out, sizeof(out)) == 1);
    assert(dl_link_take(&console, out, sizeof(out)) == 1);
}

static void test_usb_recovery(void)
{
    dl_usb_decoder decoder = {0};
    dl_usb_record record = {.kind = DL_USB_LINK, .length = DL_USB_LINK_SIZE, .payload = {1, 2}};
    uint8_t encoded[DL_USB_RECORD_MAX];
    size_t length = dl_usb_encode(&record, encoded);
    assert(length);
    for (size_t i = 0; i < DL_USB_RECORD_MAX + 10; ++i) {
        assert(dl_usb_feed(&decoder, 1, &record) == DL_USB_MORE);
    }
    assert(dl_usb_feed(&decoder, 0, &record) == DL_USB_INVALID);
    assert(dl_usb_feed(&decoder, 0, &record) == DL_USB_MORE);
    for (size_t i = 0; i + 1 < length; ++i) {
        assert(dl_usb_feed(&decoder, encoded[i], &record) == DL_USB_MORE);
    }
    assert(dl_usb_feed(&decoder, 0, &record) == DL_USB_RECORD);
    assert(record.kind == DL_USB_LINK && record.length == DL_USB_LINK_SIZE && record.payload[1] == 2);
    record.length = 1;
    assert(!dl_usb_encode(&record, encoded));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(dl_crc32("123456789", 9) == UINT32_C(0xcbf43926));
    assert(dl_crc32_update(dl_crc32("1234", 4), "56789", 5) == UINT32_C(0xcbf43926));
    test_golden(argv[1]);
    test_frame_rules();
    test_handshake();
    test_streaming();
    test_loss_and_wrap();
    test_reset();
    test_same_session_restart();
    test_usb_recovery();
}
