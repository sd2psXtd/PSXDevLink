/* PS2 DevLink TTY test (libdevlink example).
 *
 * printf goes to the host through devlink.irx's tty driver; typed lines come
 * back with dl_ee_tty_read. Prints a tick every second and echoes input.
 * Commands: "flood [KIB]" sends KIB KiB (default 64) of numbered lines as
 * fast as possible, "stats" prints the link status.
 *
 * Under the DevLink loader devlink.irx already runs; started any other way
 * (e.g. from a memory card) it loads sio2man and its own devlink.irx. */
#include <delaythread.h>
#include <kernel.h>
#include <loadfile.h>
#include <sifrpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "devlink/ee.h"

extern unsigned char sio2man_irx[], devlink_irx[];
extern unsigned int size_sio2man_irx, size_devlink_irx;

static void stats(void)
{
    dl_ps2_status status;
    if (dl_ee_status(&status) < 0) {
        printf("status failed\n");
        return;
    }
    printf("linked %u session %08x slot %u polls %u tty_dropped %u queued %u\n",
           (unsigned)status.linked, (unsigned)status.session, (unsigned)status.slot + 1,
           (unsigned)status.polls, (unsigned)status.tty_dropped, (unsigned)status.queued);
}

static void flood(unsigned kib)
{
    unsigned long total = (unsigned long)kib * 1024u, sent = 0;
    unsigned line = 0;
    char text[96];
    clock_t start = clock();
    while (sent < total) {
        int n = snprintf(text, sizeof(text),
                         "%06u 0123456789abcdefghijklmnopqrstuvwxyz0123456789ABCDEF\n", line++);
        int done = dl_ee_tty_write(text, (size_t)n);
        if (done < 0) {
            break;
        }
        sent += (unsigned long)done;
    }
    unsigned ms = (unsigned)((clock() - start) * 1000 / CLOCKS_PER_SEC);
    printf("flood done: %lu bytes in %u ms\n", sent, ms);
}

static void command(char *line)
{
    if (!strncmp(line, "flood", 5)) {
        unsigned kib = (unsigned)strtoul(line + 5, NULL, 10);
        flood(kib ? kib : 64);
    } else if (!strcmp(line, "stats")) {
        stats();
    } else if (*line) {
        printf("echo: %s\n", line);
    }
}

int main(void)
{
    SifInitRpc(0);
    if (!dl_ee_present()) {
        int result;
        SifExecModuleBuffer(sio2man_irx, size_sio2man_irx, 0, NULL, &result);
        if (dl_ee_load_irx(devlink_irx, size_devlink_irx, NULL) < 0) {
            return 1;
        }
    }
    dl_ee_init();
    printf("PS2 DevLink TTY test. Type: flood [KIB], stats\n");

    char line[128];
    size_t used = 0;
    unsigned tick = 0;
    clock_t next = clock() + CLOCKS_PER_SEC;
    for (;;) {
        char input[64];
        int n = dl_ee_tty_read(input, sizeof(input));
        for (int i = 0; i < n; ++i) {
            if (input[i] == '\n' || input[i] == '\r') {
                line[used] = 0;
                command(line);
                used = 0;
            } else if (used + 1 < sizeof(line)) {
                line[used++] = input[i];
            }
        }
        if (clock() >= next) {
            next += CLOCKS_PER_SEC;
            printf("tick %u\n", ++tick);
        }
        DelayThread(10000);
    }
}
