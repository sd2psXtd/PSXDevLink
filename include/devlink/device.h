#ifndef DEVLINK_DEVICE_H
#define DEVLINK_DEVICE_H
/*
 * DevLink device: the console side of DevLink for any program, independent
 * of the console. The transport is one callback that clocks an exchange
 * (PS1: dl_ps1_sio0_exchange in sdk/ps1; PS2: the SIO2 transport in
 * devlink.irx; host tests: a model of the adapter).
 *
 *   static dl_device dev;
 *   dl_ps1_init(&dev, dl_ps1_sio0_exchange, NULL, seed);   // or dl_device_init
 *   dev.identity = "My game";
 *   for (;;) {
 *       dl_device_poll(&dev);   // one exchange, never blocks for long
 *       ...
 *       dl_device_printf(&dev, "frame %u\n", n);
 *   }
 *
 * The device searches both slots (starting with `slot`), starts a session,
 * optionally calibrates the transport rate, answers PING and GET_INFO,
 * buffers TTY output and input, and passes everything else to `handler`.
 */
#include "devlink/app.h"
#include "devlink/link.h"
#include <stdarg.h>

#ifndef DL_TTY_OUT_SIZE
#define DL_TTY_OUT_SIZE 2048 /* power of two */
#endif
#ifndef DL_TTY_IN_SIZE
#define DL_TTY_IN_SIZE 256   /* power of two */
#endif

/* Clocks one exchange: sends tx (tx_length bytes, then zero padding) and
 * stores what the adapter sent in rx. `rate` is the transport's speed
 * setting (PS1: the SIO0 baud reload; ignored by transports without one).
 * Returns the exchanged length, 0 when the adapter did not answer. */
typedef size_t (*dl_exchange_fn)(void *context, unsigned slot, uint16_t rate,
                                 const uint8_t *tx, size_t tx_length,
                                 uint8_t rx[DL_FRAME_MAX]);

typedef struct dl_device dl_device;

/* Handler result for a request whose response comes later through
 * dl_device_respond (not a wire status). */
#define DL_APP_DEFERRED ((enum dl_app_status)0xFF)

/* Called for every request and event the device does not handle itself.
 * Requests: write up to DL_APP_MAX_BODY bytes to `reply`, set
 * `*reply_length` and return the status, or return DL_APP_DEFERRED and
 * answer later with dl_device_respond (copy what you need from the packet:
 * it is only valid during the call). Events: `reply` is NULL and the
 * result is ignored. Packets are delivered in order; no packet is taken
 * while a response is queued or deferred. */
typedef enum dl_app_status (*dl_device_handler)(void *context, dl_device *device,
                                                const dl_packet *packet, uint8_t *reply,
                                                size_t *reply_length);

enum dl_poll_result {
    DL_POLL_NO_ADAPTER, /* the exchange was not answered (no adapter, wrong slot) */
    DL_POLL_BAD_FRAME,  /* exchanged, but the reply was not a valid frame */
    DL_POLL_EXCHANGED,
};

enum dl_response_ack {
    DL_RESPONSE_NONE,
    DL_RESPONSE_PENDING,
    DL_RESPONSE_ACKED,
    DL_RESPONSE_LOST,
};

struct dl_device {
    /* Configuration: set after init, before the first poll. */
    const char *identity;       /* GET_INFO reply; NULL passes GET_INFO to the handler */
    dl_device_handler handler;
    void *handler_context;
    bool calibrate;             /* find the fastest rate after each link-up */
    uint16_t rate_standard;     /* rate used to search and after errors */
    uint16_t rate_min;          /* calibration lower bound (rates are even) */
    unsigned slot;              /* first slot searched (0 or 1, default 1) */
    unsigned gap;               /* spin iterations after each exchange */

    /* State, read-only for the caller. */
    dl_link link;
    dl_exchange_fn exchange;
    void *exchange_context;
    uint16_t rate;
    bool adapter[2];            /* a valid DevLink frame was seen in this slot */
    uint32_t session_seed;
    unsigned misses;
    bool polling;
    bool deferred;              /* a request waits for dl_device_respond */
    uint32_t polls, tty_dropped;
    uint16_t response_length;
    enum dl_response_ack response_ack;
    uint16_t response_sequence;
    uint16_t out_head, out_count, in_head, in_count;
    dl_packet pending;          /* header of the deferred request (no body) */
    uint8_t response[DL_PAYLOAD_MAX];
    uint8_t tx[DL_FRAME_MAX], rx[DL_FRAME_MAX];
    uint8_t tty_out[DL_TTY_OUT_SIZE];
    uint8_t tty_in[DL_TTY_IN_SIZE];
};

/* `seed` makes session identifiers differ across resets (e.g. a timer).
 * Defaults: no calibration, rate 0, slot 1. */
void dl_device_init(dl_device *device, dl_exchange_fn exchange, void *context, uint32_t seed);

/* One exchange: send queued responses and TTY output, receive and
 * dispatch packets, keep the session alive, search for the adapter. */
enum dl_poll_result dl_device_poll(dl_device *device);
/* True while a session with the adapter is up. */
bool dl_device_linked(const dl_device *device);
/* Drop the session; the next poll starts a fresh one at the standard rate. */
void dl_device_disconnect(dl_device *device);
/* Run the rate calibration now (the link must be up). Returns the rate. */
uint16_t dl_device_calibrate(dl_device *device);
/* True when a response or TTY output still waits for the link. */
bool dl_device_busy(const dl_device *device);
/* Answer the deferred request. False when none is deferred. */
bool dl_device_respond(dl_device *device, enum dl_app_status status, const void *body,
                       size_t length);
/* Answer a deferred request and hold further dispatch until the caller
 * finishes waiting. `response_ack` tracks this response's link ACK. */
bool dl_device_respond_tracked(dl_device *device, enum dl_app_status status, const void *body,
                               size_t length);
/* Release dispatch. If the response is still pending, drop its session
 * so a timed-out response cannot be delivered later. True after an ACK. */
bool dl_device_finish_response(dl_device *device);
/* Send an event (application defined command). False when the link is
 * down or full; poll and retry. */
bool dl_device_send_event(dl_device *device, uint16_t command, uint32_t run_id,
                          const void *body, size_t length);

/* TTY output, buffered and sent as TTY_OUT events. tty_write never
 * blocks and returns the number of bytes accepted; the rest is counted in
 * tty_dropped. puts/printf poll (bounded) while the buffer is full and the
 * link is up, so output is not lost while a host is attached (not from
 * inside the handler, where a full buffer drops output). */
size_t dl_device_tty_write(dl_device *device, const void *data, size_t length);
void dl_device_puts(dl_device *device, const char *text);
void dl_device_printf(dl_device *device, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
void dl_device_vprintf(dl_device *device, const char *format, va_list arguments);
/* Poll until all TTY output is sent, at most `max_polls` exchanges. */
bool dl_device_flush(dl_device *device, unsigned max_polls);
/* TTY input from the host (TTY_IN events). */
size_t dl_device_tty_read(dl_device *device, void *data, size_t capacity);
size_t dl_device_tty_available(const dl_device *device);

/* Small freestanding formatter: %c %s %d %i %u %x %X %p %%, flags '-' '0',
 * width, 'l'/'z' length modifiers. Returns the full length; writes at most
 * capacity - 1 characters and a terminating NUL when capacity > 0. */
size_t dl_vformat(char *out, size_t capacity, const char *format, va_list arguments);
size_t dl_format(char *out, size_t capacity, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

#endif
