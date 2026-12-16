/* Minimal full-screen colour display, used by the smoke test application. */
#include "display.h"
#include "regs.h"


void dl_display_init(void)
{
    unsigned pal = BIOS_REGION == 'E';
    unsigned top = pal ? 34 : 16;
    GPU_GP1 = UINT32_C(0x00000000);                  /* Reset GPU and DMA direction. */
    GPU_GP1 = UINT32_C(0x05000000);                  /* Display VRAM origin (0,0). */
    GPU_GP1 = UINT32_C(0x06c60260);                  /* Horizontal range for 320 pixels. */
    GPU_GP1 = UINT32_C(0x07000000) | ((top + 240) << 10) | top;
    GPU_GP1 = UINT32_C(0x08000001) | (pal << 3);      /* 320 × 240, 15-bit color. */
}

void dl_display_color(uint32_t rgb)
{
    /* Waiting for a stuck GPU must never prevent DevLink from polling. */
    unsigned attempts = 16384;
    while (!(GPU_GP1 & (UINT32_C(1) << 26))) {
        if (--attempts == 0) {
            return;
        }
    }
    GPU_GP0 = UINT32_C(0x02000000) | (rgb & UINT32_C(0x00ffffff));
    GPU_GP0 = 0;
    GPU_GP0 = (240u << 16) | 320u;
    GPU_GP1 = UINT32_C(0x03000000);                  /* Enable display. */
}
