/* Status bar: one line that tracks the link state; redrawn only on change. */
#include "loader.h"
#include "text.h"

static void append_number(char *text, unsigned *n, unsigned value)
{
    char digits[10];
    unsigned count = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));
    while (count)
        text[(*n)++] = digits[--count];
}

static void append(char *text, unsigned *n, const char *s)
{
    while (*s)
        text[(*n)++] = *s++;
}

void dl_status_update(const dl_device *device, const dl_ps1_launcher *launcher)
{
    static uint32_t shown_color = UINT32_MAX;
    static unsigned shown_kib = UINT32_MAX, shown_slot = UINT32_MAX;
    static bool shown_seen;
    unsigned slot = device->slot + 1, kib = 0;
    bool seen = device->adapter[0] || device->adapter[1];
    uint32_t color = DL_COLOR_SEARCH;
    if (dl_device_linked(device))
        color = launcher->state == DL_PS1_RECEIVING ? DL_COLOR_RECEIVE : DL_COLOR_READY;
    if (color == DL_COLOR_RECEIVE)
        /* 64 KiB steps: a status redraw costs tens of ms with paced GPU writes. */
        kib = (unsigned)(launcher->loader.file_offset >> 16) << 6;
    if (color == shown_color && kib == shown_kib && seen == shown_seen &&
        (color != DL_COLOR_READY || slot == shown_slot))
        return;
    shown_color = color;
    shown_kib = kib;
    shown_seen = seen;
    shown_slot = slot;

    char text[48];
    unsigned n = 0;
    if (color == DL_COLOR_RECEIVE) {
        append(text, &n, "DEVLINK: RECEIVING ");
        append_number(text, &n, kib);
        append(text, &n, "/");
        append_number(text, &n, (unsigned)(launcher->loader.file_size >> 10));
        append(text, &n, " KIB");
    } else if (color == DL_COLOR_READY) {
        append(text, &n, "DEVLINK: LINK UP ON SLOT ");
        append_number(text, &n, slot);
    } else {
        append(text, &n, seen ? "DEVLINK: ADAPTER FOUND - WAITING FOR HOST"
                              : "DEVLINK: SEARCHING SLOT 2 AND SLOT 1");
    }
    text[n] = 0;
    dl_text_status(color, text);
}
