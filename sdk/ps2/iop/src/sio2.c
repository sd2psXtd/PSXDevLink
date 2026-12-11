/* SIO2 transport for the DevLink device, through sio2man's own transfer
 * API (as mcman does), so pad and card drivers keep working around it.
 *
 * One exchange holds the sio2man lock for two transfers on the card port:
 * the standard 0x81 0x11 probe (4 bytes, PIO), which opens the adapter's
 * 25 ms window, then the 256-byte DevLink frame in both directions by DMA.
 * Requires a sio2man with sio2_transfer_reset (rom0:XSIO2MAN or ps2sdk's
 * sio2man.irx).
 *
 * Uses the "2" exports (47, 49, 50) of the version 1 interface. ps2sdk's
 * sio2man maps the plain sio2_mc_transfer_init (24) of that interface to its
 * SDK 1.3x mode, where sio2_transfer releases the lock after each transfer:
 * the frame would then run unlocked, the lock would be released twice per
 * exchange, and mcman's transfers would interleave with ours (mcman sees
 * no card, and a transfer eventually waits forever for its interrupt). */
#include "irx_imports.h"
#include "devlink_iop.h"

/* mcman's settings for PS2 memory cards on ports 2 and 3. */
#define PORT_CTRL1 0xff020405u
#define PORT_CTRL2 (0x0005ffffu & ~0x03000000u)

/* regdata: port, TX/RX DMA (bits 4, 5), normal transfer (bit 6), sizes. */
#define REG_PORT(slot) ((((slot) & 1u) + 2u) & 3u)
#define REG_PIO 0x40u
#define REG_DMA 0x70u
#define REG_SIZES(tx, rx) (((uint32_t)(tx) << 8) | ((uint32_t)(rx) << 18))

static sio2_transfer_data_t probe_td, frame_td;
static uint8_t probe_out[4] = {0x81, 0x11, 0, 0}, probe_in[4];
static uint8_t frame_out[DL_FRAME_MAX] __attribute__((aligned(16)));
static uint8_t frame_in[DL_FRAME_MAX] __attribute__((aligned(16)));


dl_sio2_stats dl_sio2;

static uint32_t bytes4(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static bool completed(const sio2_transfer_data_t *td)
{
    return (td->stat6c & 0xf000u) == 0x1000u;
}

static void setup(sio2_transfer_data_t *td, unsigned slot)
{
    memset(td, 0, sizeof(*td));
    for (unsigned i = 2; i < 4; ++i) {
        td->port_ctrl1[i] = PORT_CTRL1;
        td->port_ctrl2[i] = PORT_CTRL2;
    }
    (void)slot;
}

size_t dl_sio2_exchange(void *context, unsigned slot, uint16_t rate, const uint8_t *tx,
                        size_t tx_length, uint8_t rx[DL_FRAME_MAX])
{
    (void)context;
    (void)rate;
    if (slot > 1 || tx_length > DL_FRAME_MAX) {
        return 0;
    }

    setup(&probe_td, slot);
    probe_td.regdata[0] = REG_PORT(slot) | REG_PIO | REG_SIZES(4, 4);
    probe_td.in_size = sizeof(probe_out);
    probe_td.out_size = sizeof(probe_in);
    probe_td.in = probe_out;
    probe_td.out = probe_in;

    memcpy(frame_out, tx, tx_length);
    memset(frame_out + tx_length, 0, DL_FRAME_MAX - tx_length);
    setup(&frame_td, slot);
    frame_td.regdata[0] = REG_PORT(slot) | REG_DMA | REG_SIZES(DL_FRAME_MAX, DL_FRAME_MAX);
    frame_td.in_dma.addr = frame_out;
    frame_td.in_dma.size = DL_FRAME_MAX / 4;
    frame_td.in_dma.count = 1;
    frame_td.out_dma.addr = frame_in;
    frame_td.out_dma.size = DL_FRAME_MAX / 4;
    frame_td.out_dma.count = 1;

    bool ok;
    sio2_mc_transfer_init2();
    memset(probe_in, 0xee, sizeof(probe_in));
    (void)sio2_transfer2(&probe_td);
    ok = completed(&probe_td) && probe_in[2] == 0x2b && probe_in[3] == 0x55;
    ++dl_sio2.tries;
    dl_sio2.probe_stat = probe_td.stat6c;
    dl_sio2.probe_bytes = bytes4(probe_in);
    if (ok) {
        ++dl_sio2.probe_ok;
        (void)sio2_transfer2(&frame_td);
        ok = completed(&frame_td);
        dl_sio2.frame_stat = frame_td.stat6c;
        dl_sio2.frame_bytes = bytes4(frame_in);
        dl_sio2.frame_ok += ok;
    }
    sio2_transfer_reset2();

    if (!ok) {
        return 0;
    }
    memcpy(rx, frame_in, DL_FRAME_MAX);
    return DL_FRAME_MAX;
}
