/* dl_exchange_fn on the SIO0 registers: one variable-length DevLink
 * exchange in a tight polling loop (no IRQs, no callbacks per byte). */
#include "devlink/ps1.h"

#define SIO0_DATA (*(volatile uint8_t *)(uintptr_t)0xbf801040u)
#define SIO0_STAT (*(volatile uint32_t *)(uintptr_t)0xbf801044u)
#define SIO0_MODE (*(volatile uint16_t *)(uintptr_t)0xbf801048u)
#define SIO0_CTRL (*(volatile uint16_t *)(uintptr_t)0xbf80104au)
#define SIO0_BAUD (*(volatile uint16_t *)(uintptr_t)0xbf80104eu)
#define I_STAT (*(volatile uint16_t *)(uintptr_t)0xbf801070u)

enum {
    STAT_TX_READY = 0x0001,
    STAT_RX_READY = 0x0002,
    STAT_TX_DONE = 0x0004,
    STAT_ACK_LOW = 0x0080,
    STAT_IRQ = 0x0200,
    CTRL_TX = 0x0001,
    CTRL_SELECT = 0x0002,
    CTRL_ACK = 0x0010,
    CTRL_DSR_IRQ = 0x1000,
    CTRL_PORT2 = 0x2000,
    MODE_8N1_X1 = 0x000d,
    IRQ_SIO0 = 0x0080,
};

#ifndef DL_PS1_SIO0_SPINS
#define DL_PS1_SIO0_SPINS 2048u /* status samples per wait, about 1 ms */
#endif
#ifndef DL_PS1_SIO0_SELECT_DELAY
#define DL_PS1_SIO0_SELECT_DELAY 96u
#endif

static inline __attribute__((always_inline)) bool wait(uint32_t mask, uint32_t wanted)
{
    for (unsigned i = 0; i < DL_PS1_SIO0_SPINS; ++i) {
        if ((SIO0_STAT & mask) == wanted) {
            return true;
        }
    }
    return false;
}

size_t dl_ps1_sio0_exchange(void *context, unsigned slot, uint16_t reload, const uint8_t *tx,
                            size_t tx_length, uint8_t rx[DL_FRAME_MAX])
{
    (void)context;
    if (slot > 1 || tx_length < DL_LENGTH_KNOWN || tx_length > DL_FRAME_MAX) {
        return 0;
    }
    /* Do not consume another owner's data. */
    if ((SIO0_STAT & (STAT_RX_READY | STAT_TX_DONE)) != STAT_TX_DONE) {
        return 0;
    }
    uint16_t mode = SIO0_MODE, baud = SIO0_BAUD;
    uint16_t control = (uint16_t)(CTRL_TX | CTRL_SELECT | CTRL_DSR_IRQ | (slot ? CTRL_PORT2 : 0));
    SIO0_MODE = MODE_8N1_X1;
    SIO0_BAUD = reload;
    SIO0_CTRL = (uint16_t)(control | CTRL_ACK);
    for (volatile unsigned i = 0; i < DL_PS1_SIO0_SELECT_DELAY; ++i) {
    }

    size_t length = tx_length, i;
    for (i = 0; i < length; ++i) {
        if (!wait(STAT_TX_READY, STAT_TX_READY)) {
            break;
        }
        SIO0_DATA = i < tx_length ? tx[i] : 0;
        if (!wait(STAT_RX_READY, STAT_RX_READY)) {
            break;
        }
        rx[i] = SIO0_DATA;
        if (i + 1 == DL_LENGTH_KNOWN) {
            length = dl_exchange_length(tx_length, rx, DL_LENGTH_KNOWN);
        }
        /* Every byte but the last is acknowledged. The ACK IRQ latch is
         * level sensitive, so clear it only after ACK has been released. */
        if (i + 1 < length) {
            if (!wait(STAT_IRQ, STAT_IRQ) || !wait(STAT_ACK_LOW, 0)) {
                break;
            }
            SIO0_CTRL = (uint16_t)(control | CTRL_ACK);
        }
    }
    SIO0_CTRL = 0;
    SIO0_MODE = mode;
    SIO0_BAUD = baud;
    I_STAT = (uint16_t)~IRQ_SIO0;
    return i == length ? length : 0;
}
