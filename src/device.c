/* DevLink device: session, rate calibration, packet dispatch and TTY
 * buffering on top of dl_link. Hardware independent; the console bus is the
 * exchange callback (sdk/ps1 SIO0, devlink.irx SIO2, a model in host tests). */
#include "devlink/device.h"

#include <string.h>

enum { MAX_MISSES = 4, CALIBRATION_TRIALS = 4, PRINT_POLL_BUDGET = 256 };

typedef char dl_device_rings_power_of_two[
    (DL_TTY_OUT_SIZE & (DL_TTY_OUT_SIZE - 1)) == 0 &&
    (DL_TTY_IN_SIZE & (DL_TTY_IN_SIZE - 1)) == 0 ? 1 : -1];

/* Only memcpy, memset and memcmp are required from the C library. */
static size_t text_length(const char *text)
{
    size_t length = 0;
    while (text[length]) {
        ++length;
    }
    return length;
}

static void spin(unsigned count)
{
    for (volatile unsigned i = 0; i < count; ++i) {
    }
}

void dl_device_init(dl_device *device, dl_exchange_fn exchange, void *context, uint32_t seed)
{
    memset(device, 0, sizeof(*device));
    device->slot = 1;
    device->gap = 128;
    device->exchange = exchange;
    device->exchange_context = context;
    device->session_seed = seed;
    dl_link_init(&device->link, DL_INITIATOR);
}

bool dl_device_linked(const dl_device *device)
{
    return device->link.active;
}

bool dl_device_busy(const dl_device *device)
{
    return device->response_length || device->deferred || device->out_count ||
           device->link.tx_count;
}

static void discard_requests(dl_device *device)
{
    device->response_length = 0;
    device->deferred = false;
    if (device->response_ack == DL_RESPONSE_PENDING) {
        device->response_ack = DL_RESPONSE_LOST;
    }
}

void dl_device_disconnect(dl_device *device)
{
    uint16_t rx_max = device->link.rx_max;
    dl_link_init(&device->link, DL_INITIATOR);
    device->link.rx_max = rx_max;
    discard_requests(device);
    device->rate = device->rate_standard;
    device->misses = 0;
}

static void start_session(dl_device *device)
{
    if (!++device->session_seed) {
        ++device->session_seed;
    }
    (void)dl_link_start(&device->link, device->session_seed);
}

/* One exchange of device->tx; one retry gives a responder that is still
 * finishing the previous exchange time to re-arm. */
static size_t exchange(dl_device *device, uint16_t rate, size_t length)
{
    size_t exchanged = 0;
    for (unsigned attempt = 0; attempt < 2 && !exchanged; ++attempt) {
        exchanged = device->exchange(device->exchange_context, device->slot, rate,
                                     device->tx, length, device->rx);
        spin(device->gap);
    }
    return exchanged;
}

/* ------------------------------------------------------------ calibration */

static bool probe(dl_device *device, uint16_t rate, uint8_t type, uint8_t *reply_type)
{
    /* Window 0 and no acknowledgement: probes leave the link state alone
     * and stop the adapter from spending data frames on them. */
    dl_frame frame = {.type = type, .session = device->link.session};
    if (type == DL_HELLO) {
        frame.length = DL_HELLO_PAYLOAD;
        frame.payload[0] = (uint8_t)device->link.rx_max;
        frame.payload[1] = (uint8_t)(device->link.rx_max >> 8);
    }
    size_t length = dl_frame_encode(&frame, DL_SIO_ID, device->tx);
    size_t exchanged = exchange(device, rate, length);
    dl_frame reply;
    if (!exchanged || device->rx[0] != DL_TURNAROUND ||
        !dl_frame_decode(&reply, device->rx, exchanged) ||
        reply.session != device->link.session) {
        return false;
    }
    *reply_type = reply.type;
    return true;
}

/* The adapter answers a HELLO with a HELLO in the following exchange, so a
 * HELLO/IDLE pair proves both directions at `rate`. The leading IDLE at
 * the standard rate consumes any HELLO reply still pending. */
static bool probe_rate(dl_device *device, uint16_t rate)
{
    uint8_t type;
    if (!probe(device, device->rate_standard, DL_IDLE, &type)) {
        return false;
    }
    for (unsigned trial = 0; trial < CALIBRATION_TRIALS; ++trial) {
        if (!probe(device, rate, DL_HELLO, &type) || type == DL_HELLO ||
            !probe(device, rate, DL_IDLE, &type) || type != DL_HELLO) {
            return false;
        }
    }
    return true;
}

/* Fastest even rate passing all trials, by bisection (MMCE SDK approach).
 * Lower values are faster (PS1 SIO0 reload). */
uint16_t dl_device_calibrate(dl_device *device)
{
    if (!device->link.active || device->rate_min >= device->rate_standard) {
        return device->rate;
    }
    unsigned passing = device->rate_standard / 2u;
    unsigned failing = 0;
    if (probe_rate(device, device->rate_standard)) {
        unsigned candidate = device->rate_min / 2u;
        while (passing - failing > 1) {
            if (probe_rate(device, (uint16_t)(candidate * 2))) {
                passing = candidate;
            } else {
                failing = candidate;
            }
            candidate = (passing + failing) / 2;
        }
    }
    device->rate = (uint16_t)(passing * 2);
    return device->rate;
}

/* ------------------------------------------------------------------- TTY */

size_t dl_device_tty_write(dl_device *device, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    size_t accepted = 0;
    while (accepted < length && device->out_count < DL_TTY_OUT_SIZE) {
        uint16_t at = (uint16_t)((device->out_head + device->out_count) & (DL_TTY_OUT_SIZE - 1));
        device->tty_out[at] = bytes[accepted++];
        ++device->out_count;
    }
    device->tty_dropped += (uint32_t)(length - accepted);
    return accepted;
}

size_t dl_device_tty_available(const dl_device *device)
{
    return device->in_count;
}

size_t dl_device_tty_read(dl_device *device, void *data, size_t capacity)
{
    uint8_t *bytes = data;
    size_t count = 0;
    while (count < capacity && device->in_count) {
        bytes[count++] = device->tty_in[device->in_head];
        device->in_head = (uint16_t)((device->in_head + 1) & (DL_TTY_IN_SIZE - 1));
        --device->in_count;
    }
    return count;
}

static void tty_in(dl_device *device, const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length && device->in_count < DL_TTY_IN_SIZE; ++i) {
        uint16_t at = (uint16_t)((device->in_head + device->in_count) & (DL_TTY_IN_SIZE - 1));
        device->tty_in[at] = data[i];
        ++device->in_count;
    }
}

/* -------------------------------------------------------------- packets */

static bool queue_packet(dl_device *device, const dl_packet *packet)
{
    /* device->tx is free between exchanges and serves as scratch. */
    size_t length = dl_packet_encode(packet, device->tx);
    return length && dl_link_queue(&device->link, device->tx, length);
}

bool dl_device_send_event(dl_device *device, uint16_t command, uint32_t run_id, const void *body,
                       size_t length)
{
    dl_packet packet = {command, DL_APP_EVENT, DL_APP_OK, 0, run_id, body, length};
    return length <= DL_APP_MAX_BODY && queue_packet(device, &packet);
}

/* Responses first; TTY output leaves one slot free for the next response. */
static void send_queued(dl_device *device)
{
    if (device->response_length &&
        dl_link_queue(&device->link, device->response, device->response_length)) {
        if (device->response_ack == DL_RESPONSE_PENDING) {
            device->response_sequence = (uint16_t)(device->link.tx_base + device->link.tx_count - 1u);
        }
        device->response_length = 0;
    }
    while (device->out_count && !device->response_length &&
           dl_link_tx_free(&device->link) > 1) {
        uint8_t *body = device->tx + DL_APP_HEADER;
        size_t length = device->out_count < DL_APP_MAX_BODY ? device->out_count : DL_APP_MAX_BODY;
        for (size_t i = 0; i < length; ++i) {
            body[i] = device->tty_out[(device->out_head + i) & (DL_TTY_OUT_SIZE - 1)];
        }
        dl_packet packet = {DL_CMD_TTY_OUT, DL_APP_EVENT, DL_APP_OK, 0, 0, body, length};
        if (!queue_packet(device, &packet)) {
            break;
        }
        device->out_head = (uint16_t)((device->out_head + length) & (DL_TTY_OUT_SIZE - 1));
        device->out_count = (uint16_t)(device->out_count - length);
    }
}

static void handle(dl_device *device, const dl_packet *packet)
{
    if (packet->kind == DL_APP_EVENT) {
        size_t unused = 0;
        if (packet->command == DL_CMD_TTY_IN) {
            tty_in(device, packet->body, packet->length);
        } else if (device->handler) {
            (void)device->handler(device->handler_context, device, packet, NULL, &unused);
        }
        return;
    }
    if (packet->kind != DL_APP_REQUEST) {
        return;
    }
    uint8_t *reply = device->response + DL_APP_HEADER;
    size_t length = 0;
    enum dl_app_status status = DL_APP_NOT_SUPPORTED;
    if (packet->command == DL_CMD_PING) {
        memcpy(reply, packet->body, packet->length);
        length = packet->length;
        status = DL_APP_OK;
    } else if (packet->command == DL_CMD_GET_INFO && device->identity) {
        status = DL_APP_INVALID;
        if (!packet->length) {
            length = text_length(device->identity);
            length = length < DL_APP_MAX_BODY ? length : DL_APP_MAX_BODY;
            memcpy(reply, device->identity, length);
            status = DL_APP_OK;
        }
    } else if (device->handler) {
        status = device->handler(device->handler_context, device, packet, reply, &length);
        if (status == DL_APP_DEFERRED) {
            device->pending = *packet;
            device->pending.body = NULL;
            device->pending.length = 0;
            device->deferred = true;
            return;
        }
    }
    dl_packet response = dl_packet_response(packet, status);
    response.body = reply;
    response.length = length <= DL_APP_MAX_BODY ? length : 0;
    device->response_length = (uint16_t)dl_packet_encode(&response, device->response);
}

bool dl_device_respond(dl_device *device, enum dl_app_status status, const void *body,
                       size_t length)
{
    if (!device->deferred || status == DL_APP_DEFERRED || length > DL_APP_MAX_BODY ||
        (length && !body)) {
        return false;
    }
    dl_packet response = dl_packet_response(&device->pending, status);
    response.body = body;
    response.length = length;
    device->response_length = (uint16_t)dl_packet_encode(&response, device->response);
    device->deferred = false;
    return true;
}

bool dl_device_respond_tracked(dl_device *device, enum dl_app_status status, const void *body,
                               size_t length)
{
    if (device->response_ack != DL_RESPONSE_NONE ||
        !dl_device_respond(device, status, body, length)) {
        return false;
    }
    device->response_ack = DL_RESPONSE_PENDING;
    return true;
}

bool dl_device_finish_response(dl_device *device)
{
    bool acked = device->response_ack == DL_RESPONSE_ACKED;
    if (device->response_ack == DL_RESPONSE_PENDING) {
        dl_device_disconnect(device);
    }
    device->response_ack = DL_RESPONSE_NONE;
    return acked;
}

/* Packets in order; stop at a request whose response cannot be queued yet. */
static void dispatch(dl_device *device)
{
    for (unsigned guard = 0;
         guard < DL_LINK_SLOTS && !device->response_length && !device->deferred &&
             device->response_ack == DL_RESPONSE_NONE;
         ++guard) {
        const uint8_t *raw;
        size_t length = dl_link_peek(&device->link, &raw);
        if (!length) {
            break;
        }
        dl_packet packet;
        if (dl_packet_decode(&packet, raw, length)) {
            handle(device, &packet);
        }
        dl_link_drop(&device->link);
        send_queued(device);
    }
}

/* ----------------------------------------------------------------- poll */

static enum dl_poll_result miss(dl_device *device, enum dl_poll_result result)
{
    /* A calibrated rate that stops working falls back to the standard rate
     * first; repeated misses end the session and, without a known adapter,
     * move the search to the other slot. */
    device->rate = device->rate_standard;
    if (++device->misses >= MAX_MISSES) {
        unsigned slot = device->slot;
        bool known = device->adapter[slot];
        dl_device_disconnect(device);
        if (!known) {
            device->slot = slot ^ 1u;
        }
    }
    return result;
}

static enum dl_poll_result poll(dl_device *device)
{
    ++device->polls;
    if (device->slot > 1) {
        device->slot = 1;
    }
    if (!device->link.session) {
        start_session(device);
    }
    if (device->link.active) {
        send_queued(device);
    }
    size_t length = dl_link_prepare(&device->link, device->tx);
    size_t exchanged = length ? exchange(device, device->rate, length) : 0;
    if (!exchanged) {
        return miss(device, DL_POLL_NO_ADAPTER);
    }
    bool was_active = device->link.active;
    uint16_t tx_base = device->link.tx_base;
    if (device->rx[0] != DL_TURNAROUND ||
        !dl_link_complete(&device->link, device->tx, device->rx, exchanged)) {
        return miss(device, DL_POLL_BAD_FRAME);
    }
    device->misses = 0;
    device->adapter[device->slot] = true;
    if (!device->link.session) {
        /* The adapter ended the session (IDLE without session). */
        dl_device_disconnect(device);
        return DL_POLL_EXCHANGED;
    }
    if (was_active && !device->link.active) {
        /* Link-level RESET keeps the session ID but drops its queues. */
        discard_requests(device);
        return DL_POLL_EXCHANGED;
    }
    if (device->response_ack == DL_RESPONSE_PENDING && !device->response_length &&
        (uint16_t)(device->response_sequence - tx_base) <
            (uint16_t)(device->link.tx_base - tx_base)) {
        device->response_ack = DL_RESPONSE_ACKED;
    }
    if (!was_active && device->link.active && device->calibrate) {
        (void)dl_device_calibrate(device);
    }
    dispatch(device);
    return DL_POLL_EXCHANGED;
}

enum dl_poll_result dl_device_poll(dl_device *device)
{
    if (device->polling) {
        return DL_POLL_EXCHANGED; /* called from the handler: nothing to do */
    }
    device->polling = true;
    enum dl_poll_result result = poll(device);
    device->polling = false;
    return result;
}

bool dl_device_flush(dl_device *device, unsigned max_polls)
{
    for (unsigned i = 0; i < max_polls && device->link.active &&
                         (device->out_count || device->response_length);
         ++i) {
        (void)dl_device_poll(device);
    }
    return !device->out_count;
}

/* ---------------------------------------------------------------- print */

typedef void (*sink_fn)(void *context, char c);

static void emit_padding(sink_fn sink, void *context, char pad, size_t count, size_t *total)
{
    while (count--) {
        sink(context, pad);
        ++*total;
    }
}

static size_t format(sink_fn sink, void *context, const char *fmt, va_list arguments)
{
    static const char lower[] = "0123456789abcdef";
    static const char upper[] = "0123456789ABCDEF";
    size_t total = 0;
    while (*fmt) {
        char c = *fmt++;
        if (c != '%') {
            sink(context, c);
            ++total;
            continue;
        }
        bool left = false, zero = false, is_long = false;
        for (;; ++fmt) {
            if (*fmt == '-') {
                left = true;
            } else if (*fmt == '0') {
                zero = true;
            } else {
                break;
            }
        }
        size_t width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (size_t)(*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'z') {
            is_long = true;
            ++fmt;
        }
        char conversion = *fmt;
        if (!conversion) {
            break;
        }
        ++fmt;
        char digits[24];
        const char *text = digits;
        size_t length = 0;
        bool negative = false;
        if (conversion == 's') {
            text = va_arg(arguments, const char *);
            if (!text) {
                text = "(null)";
            }
            length = text_length(text);
        } else if (conversion == 'c') {
            digits[0] = (char)va_arg(arguments, int);
            length = 1;
        } else if (conversion == '%') {
            digits[0] = '%';
            length = 1;
        } else {
            unsigned long value;
            unsigned base = 10;
            const char *set = lower;
            if (conversion == 'd' || conversion == 'i') {
                long signed_value = is_long ? va_arg(arguments, long) : va_arg(arguments, int);
                negative = signed_value < 0;
                value = negative ? 0ul - (unsigned long)signed_value : (unsigned long)signed_value;
            } else if (conversion == 'p') {
                value = (unsigned long)(uintptr_t)va_arg(arguments, void *);
                base = 16;
                zero = true;
                width = sizeof(void *) * 2;
            } else {
                value = is_long ? va_arg(arguments, unsigned long) : va_arg(arguments, unsigned);
                if (conversion == 'x' || conversion == 'X') {
                    base = 16;
                    set = conversion == 'X' ? upper : lower;
                } else if (conversion != 'u') {
                    continue; /* unknown conversion: skipped */
                }
            }
            char reversed[24];
            do {
                reversed[length++] = set[value % base];
                value /= base;
            } while (value);
            for (size_t i = 0; i < length; ++i) {
                digits[i] = reversed[length - 1 - i];
            }
        }
        size_t shown = length + (negative ? 1 : 0);
        size_t pad = width > shown ? width - shown : 0;
        if (!left && !zero) {
            emit_padding(sink, context, ' ', pad, &total);
        }
        if (negative) {
            sink(context, '-');
            ++total;
        }
        if (!left && zero) {
            emit_padding(sink, context, '0', pad, &total);
        }
        for (size_t i = 0; i < length; ++i) {
            sink(context, text[i]);
        }
        total += length;
        if (left) {
            emit_padding(sink, context, ' ', pad, &total);
        }
    }
    return total;
}

typedef struct {
    char *out;
    size_t capacity, used;
} buffer_sink;

static void to_buffer(void *context, char c)
{
    buffer_sink *buffer = context;
    if (buffer->used + 1 < buffer->capacity) {
        buffer->out[buffer->used] = c;
    }
    ++buffer->used;
}

size_t dl_vformat(char *out, size_t capacity, const char *fmt, va_list arguments)
{
    buffer_sink buffer = {out, capacity, 0};
    size_t total = format(to_buffer, &buffer, fmt, arguments);
    if (capacity) {
        out[buffer.used < capacity ? buffer.used : capacity - 1] = 0;
    }
    return total;
}

size_t dl_format(char *out, size_t capacity, const char *fmt, ...)
{
    va_list arguments;
    va_start(arguments, fmt);
    size_t total = dl_vformat(out, capacity, fmt, arguments);
    va_end(arguments);
    return total;
}

typedef struct {
    dl_device *device;
    unsigned budget;
} device_sink;

static void to_device(void *context, char c)
{
    device_sink *sink = context;
    dl_device *device = sink->device;
    while (device->out_count == DL_TTY_OUT_SIZE && sink->budget && device->link.active &&
           !device->polling) {
        --sink->budget;
        (void)dl_device_poll(device);
    }
    (void)dl_device_tty_write(device, &c, 1);
}

void dl_device_vprintf(dl_device *device, const char *fmt, va_list arguments)
{
    device_sink sink = {device, PRINT_POLL_BUDGET};
    (void)format(to_device, &sink, fmt, arguments);
}

void dl_device_printf(dl_device *device, const char *fmt, ...)
{
    va_list arguments;
    va_start(arguments, fmt);
    dl_device_vprintf(device, fmt, arguments);
    va_end(arguments);
}

void dl_device_puts(dl_device *device, const char *text)
{
    dl_device_printf(device, "%s\n", text);
}
