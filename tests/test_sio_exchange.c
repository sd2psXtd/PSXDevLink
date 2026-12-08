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

struct virtual_bus {
    uint8_t cmd[DL_FRAME_MAX];
    uint8_t dat[DL_FRAME_MAX];
    size_t offset;
    size_t abort_at;
    unsigned acks;
};

static bool exchange_byte(void *context, uint8_t tx, bool last, uint8_t *rx)
{
    struct virtual_bus *bus = context;
    CHECK(bus->offset < DL_FRAME_MAX);
    if (bus->offset == bus->abort_at) {
        return false;
    }
    bus->dat[bus->offset] = tx;
    *rx = bus->cmd[bus->offset];
    ++bus->offset;
    bus->acks += !last;
    return true;
}

static struct virtual_bus prepare_bus(const dl_link *console)
{
    struct virtual_bus bus = {.offset = 1, .abort_at = DL_FRAME_MAX};
    bus.dat[0] = DL_TURNAROUND;
    CHECK(dl_link_prepare(console, bus.cmd) >= DL_FRAME_OVERHEAD);
    CHECK(bus.cmd[0] == DL_SIO_ID);
    return bus;
}

static const struct dl_sio_access ps1 = {.bus = DL_SIO_BUS_PS1, .opt_in = true, .serial_profile = true};
static const struct dl_sio_access ps2 = {
    .bus = DL_SIO_BUS_PS2_RETAIL, .opt_in = true, .serial_profile = true, .ps2_host_confirmed = true,
};

static void check_ignored_and_aborted(void)
{
    dl_link console, responder;
    dl_link_init(&console, DL_INITIATOR);
    dl_link_init(&responder, DL_RESPONDER);
    CHECK(dl_link_start(&console, 1));

    static uint8_t before[sizeof(dl_link)];
    memcpy(before, &responder, sizeof(before));
    uint8_t reply[DL_FRAME_MAX];
    size_t reply_length = dl_link_prepare(&responder, reply);
    CHECK(reply_length == DL_FRAME_OVERHEAD);

    const struct dl_sio_access ignored[] = {
        {.bus = DL_SIO_BUS_DISABLED, .opt_in = true, .serial_profile = true},
        {.bus = DL_SIO_BUS_PS1, .serial_profile = true},
        {.bus = DL_SIO_BUS_PS1, .opt_in = true},
        {.bus = DL_SIO_BUS_PS2_RETAIL, .opt_in = true, .serial_profile = true},
    };
    struct virtual_bus bus = prepare_bus(&console);
    for (size_t i = 0; i < sizeof(ignored) / sizeof(ignored[0]); ++i) {
        CHECK(dl_sio_respond(&responder, ignored[i], bus.cmd[0], reply, reply_length,
                             exchange_byte, &bus) == DL_SIO_IGNORED);
    }
    CHECK(dl_sio_respond(&responder, ps2, 0x81, reply, reply_length, exchange_byte, &bus) ==
          DL_SIO_IGNORED);
    CHECK(bus.offset == 1);
    CHECK(memcmp(before, &responder, sizeof(before)) == 0);

    const size_t abort_offsets[] = {1, 14, DL_FRAME_MAX - 1};
    for (size_t i = 0; i < sizeof(abort_offsets) / sizeof(abort_offsets[0]); ++i) {
        bus = prepare_bus(&console);
        bus.abort_at = abort_offsets[i];
        CHECK(dl_sio_respond(&responder, ps2, bus.cmd[0], reply, reply_length,
                             exchange_byte, &bus) == DL_SIO_ABORTED);
        CHECK(bus.offset == bus.abort_at);
        CHECK(memcmp(before, &responder, sizeof(before)) == 0);
    }

    /* A corrupt CRC is rejected after a full exchange. */
    bus = prepare_bus(&console);
    size_t hello = dl_frame_peek_length(bus.cmd, DL_LENGTH_KNOWN);
    bus.cmd[hello - 1] ^= 1;
    CHECK(dl_sio_respond(&responder, ps1, bus.cmd[0], reply, reply_length,
                         exchange_byte, &bus) == DL_SIO_REJECTED);
    CHECK(bus.offset == hello);
    CHECK(!responder.active);

    bus = prepare_bus(&console);
    CHECK(dl_sio_respond(&responder, ps2, bus.cmd[0], reply, reply_length,
                         exchange_byte, &bus) == DL_SIO_COMPLETE);
    CHECK(bus.offset == DL_FRAME_MAX && bus.acks == DL_FRAME_MAX - 2);
    CHECK(responder.active);
}

/* PS1 exchanges end after the longer frame; the last byte has no ACK. */
static void check_variable_length(void)
{
    dl_link console, responder;
    dl_link_init(&console, DL_INITIATOR);
    dl_link_init(&responder, DL_RESPONDER);
    CHECK(dl_link_start(&console, 22));

    uint8_t reply[DL_FRAME_MAX];
    struct virtual_bus bus;
    for (unsigned poll = 0; poll < 3; ++poll) {
        bus = prepare_bus(&console);
        size_t reply_length = dl_link_prepare(&responder, reply);
        CHECK(dl_sio_respond(&responder, ps1, bus.cmd[0], reply, reply_length,
                             exchange_byte, &bus) == DL_SIO_COMPLETE);
        size_t console_length = dl_frame_peek_length(bus.cmd, DL_LENGTH_KNOWN);
        size_t expected = reply_length > console_length ? reply_length : console_length;
        CHECK(bus.offset == expected && bus.acks == expected - 2);
        CHECK(memcmp(reply + 1, bus.dat + 1, reply_length - 1) == 0);
        CHECK(dl_link_complete(&console, bus.cmd, bus.dat, bus.offset));
    }
    CHECK(console.active && responder.active && console.session == responder.session);

    /* Long adapter frame, short console frame: the console's length wins nothing. */
    uint8_t data[200];
    memset(data, 0x5a, sizeof(data));
    CHECK(dl_link_queue(&responder, data, sizeof(data)));
    bus = prepare_bus(&console);
    size_t reply_length = dl_link_prepare(&responder, reply);
    CHECK(reply_length == DL_FRAME_OVERHEAD + sizeof(data));
    CHECK(dl_sio_respond(&responder, ps1, bus.cmd[0], reply, reply_length,
                         exchange_byte, &bus) == DL_SIO_COMPLETE);
    CHECK(bus.offset == reply_length);
    CHECK(dl_link_complete(&console, bus.cmd, bus.dat, bus.offset));
    uint8_t out[DL_PAYLOAD_MAX];
    CHECK(dl_link_take(&console, out, sizeof(out)) == sizeof(data) && !memcmp(out, data, sizeof(data)));

    /* Long console frame, short reply: the exchange follows the console. */
    CHECK(dl_link_queue(&console, data, 100));
    bus = prepare_bus(&console);
    reply_length = dl_link_prepare(&responder, reply);
    CHECK(dl_sio_respond(&responder, ps1, bus.cmd[0], reply, reply_length,
                         exchange_byte, &bus) == DL_SIO_COMPLETE);
    CHECK(bus.offset == DL_FRAME_OVERHEAD + 100 && bus.offset > reply_length);
    CHECK(dl_link_take(&responder, out, sizeof(out)) == 100);
}

int main(void)
{
    check_ignored_and_aborted();
    check_variable_length();
    return 0;
}
