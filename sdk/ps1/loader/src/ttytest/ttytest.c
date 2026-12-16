/* DevLink TTY test application (PS1 SDK example).
 *
 * Runs its own DevLink device: answers GET_INFO and PING, prints a status
 * line every 1000 polls and echoes TTY input. Typed commands:
 *   flood [KIB]   send KIB KiB (default 64) of numbered lines as fast as possible
 *   stats         print counters
 * Start it with `devlink run devlink-ps1-ttytest.exe --tty`. */
#include "devlink/ps1.h"
#include "regs.h"
#include "text.h"

static dl_device device;

static void log_line(const char *line)
{
    /* Mirror the screen log to TTY as well. */
    size_t length = 0;
    while (line[length])
        ++length;
    dl_device_tty_write(&device, line, length);
    dl_device_tty_write(&device, "\n", 1);
}

static unsigned parse_number(const char *text, unsigned fallback)
{
    unsigned value = 0;
    bool any = false;
    while (*text == ' ')
        ++text;
    while (*text >= '0' && *text <= '9') {
        value = value * 10 + (unsigned)(*text++ - '0');
        any = true;
    }
    return any ? value : fallback;
}

static bool starts_with(const char *text, const char *prefix)
{
    while (*prefix)
        if (*text++ != *prefix++)
            return false;
    return true;
}

static void flood(unsigned kib)
{
    uint32_t start = device.polls;
    unsigned long total = (unsigned long)kib * 1024u, sent = 0;
    unsigned line = 0;
    char text[80];
    while (sent < total && dl_device_linked(&device)) {
        size_t n = dl_format(text, sizeof(text), "%06u 0123456789abcdefghijklmnopqrstuvwxyz0123456789ABCDEF\n", line);
        if (DL_TTY_OUT_SIZE - device.out_count < n) {
            (void)dl_device_poll(&device);
            continue;
        }
        dl_device_tty_write(&device, text, n);
        sent += n;
        ++line;
    }
    (void)dl_device_flush(&device, 10000);
    dl_device_printf(&device, "flood done: %lu bytes in %lu polls\n", sent,
                  (unsigned long)(device.polls - start));
}

void dl_ps1_main(unsigned argc, const char *const *argv)
{
    (void)argc;
    (void)argv;
    IRQ_MASK = 0; /* nothing else may use SIO0 */
    dl_ps1_init(&device, dl_ps1_sio0_exchange, NULL,
                ((uint32_t)TIMER0_COUNT << 16) | TIMER1_COUNT);
    device.identity = "PS1 DevLink TTY test";
    dl_log_copy = log_line;
    dl_text_init();
    dl_text_status(0xa04514, "DEVLINK TTY TEST");
    dl_log("TYPE: FLOOD [KIB], STATS");

    char input[96];
    size_t used = 0;
    unsigned ticks = 0;
    bool linked = false;
    for (;;) {
        (void)dl_device_poll(&device);
        if (dl_device_linked(&device) != linked) {
            linked = !linked;
            dl_log(linked ? "LINK UP SLOT %u RELOAD %02X" : "LINK LOST SLOT %u RELOAD %02X",
                   device.slot + 1, (unsigned)device.rate);
        }
        if (linked && device.polls % 1000 == 0)
            dl_device_printf(&device, "tick %u polls %lu dropped %lu\n", ++ticks,
                          (unsigned long)device.polls, (unsigned long)device.tty_dropped);
        char c;
        while (dl_device_tty_read(&device, &c, 1)) {
            if (c != '\n' && c != '\r' && used + 1 < sizeof(input)) {
                input[used++] = c;
                continue;
            }
            if (c != '\n' && c != '\r')
                continue;
            input[used] = 0;
            used = 0;
            if (starts_with(input, "flood")) {
                flood(parse_number(input + 5, 64));
            } else if (starts_with(input, "stats")) {
                dl_device_printf(&device, "polls %lu reload %02x dropped %lu session %08lx\n",
                              (unsigned long)device.polls, device.rate,
                              (unsigned long)device.tty_dropped,
                              (unsigned long)device.link.session);
            } else if (input[0]) {
                dl_device_printf(&device, "echo: %s\n", input);
            }
        }
    }
}
