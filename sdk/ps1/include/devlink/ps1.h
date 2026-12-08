#ifndef DEVLINK_PS1_H
#define DEVLINK_PS1_H
/*
 * PS1 layer of the DevLink device (include/devlink/device.h): SIO0
 * transport and rate calibration settings.
 *
 *   static dl_device dev;
 *   dl_ps1_init(&dev, dl_ps1_sio0_exchange, NULL, seed);
 *   dev.identity = "My game";
 *   for (;;) {
 *       dl_device_poll(&dev);   // one SIO0 exchange (about 1-2 ms)
 *       ...
 *   }
 *
 * The device owns SIO0 only during a poll; the caller makes sure nothing
 * else (BIOS pad/card driver, IRQ handlers) uses SIO0 at the same time,
 * e.g. by polling with SIO0 interrupts masked.
 */
#include "devlink/device.h"

enum {
    DL_PS1_RELOAD_STANDARD = 0x88, /* 250 kHz, the memory card rate */
    DL_PS1_RELOAD_MIN = 2,
};

/* dl_device_init plus the PS1 settings: calibration on, rates are SIO0
 * reloads from DL_PS1_RELOAD_STANDARD down to DL_PS1_RELOAD_MIN. */
void dl_ps1_init(dl_device *device, dl_exchange_fn exchange, void *context, uint32_t seed);

/* SIO0 register implementation of dl_exchange_fn (PS1 target only).
 * `rate` is the BAUD reload. PS1 exchanges are max(own, peer) bytes long
 * (dl_exchange_length after DL_LENGTH_KNOWN bytes). Saves and restores
 * SIO0 MODE and BAUD, leaves SIO0 deselected and clears the SIO0 bit in
 * I_STAT. `context` is unused. */
size_t dl_ps1_sio0_exchange(void *context, unsigned slot, uint16_t rate, const uint8_t *tx,
                            size_t tx_length, uint8_t rx[DL_FRAME_MAX]);

#endif
