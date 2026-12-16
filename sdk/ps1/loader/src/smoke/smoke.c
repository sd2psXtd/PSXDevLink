/* Smoke test application: purple screen when argv is exactly {"smoke"},
   orange otherwise. devlink_smoke_seen is checked by the emulator harness. */
#include "display.h"

#include <stdbool.h>
#include <string.h>

volatile uint32_t devlink_smoke_seen;

void dl_ps1_main(unsigned argc, const char *const *argv)
{
    static const char expected[] = "smoke";
    bool expected_argument = argc == 1 && argv && argv[0] && !argv[1] &&
        memcmp(argv[0], expected, sizeof(expected)) == 0;
    devlink_smoke_seen = expected_argument ? UINT32_C(0xd11ecafe) : UINT32_C(0xd11e0001);
    dl_display_init();
    /* Purple verifies the argument. Orange still indicates that code ran. */
    dl_display_color(expected_argument ? UINT32_C(0x982080) : UINT32_C(0x0052d0));
    for (;;) {
        __asm__ volatile("nop");
    }
}
