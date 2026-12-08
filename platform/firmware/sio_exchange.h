#ifndef DEVLINK_FIRMWARE_SIO_EXCHANGE_H
#define DEVLINK_FIRMWARE_SIO_EXCHANGE_H

#include "devlink/link.h"

enum dl_sio_bus {
    DL_SIO_BUS_DISABLED = 0,
    DL_SIO_BUS_PS1,
    DL_SIO_BUS_PS2_RETAIL,
};

struct dl_sio_access {
    enum dl_sio_bus bus;
    bool opt_in;
    bool serial_profile;
    bool ps2_host_confirmed;
};

enum dl_sio_result {
    DL_SIO_IGNORED,
    DL_SIO_ABORTED,
    DL_SIO_REJECTED,
    DL_SIO_COMPLETE,
};

/* Queue TX, then capture the corresponding full RX byte. `last` withholds the
   ACK: the console clocks no further byte. Return false on timeout, early
   deselect or any other incomplete transfer. This callback is owned by the
   physical bus and must have a bounded wait. */
typedef bool (*dl_sio_exchange_byte)(void *context, uint8_t tx, bool last, uint8_t *rx);

/* Call after capturing the assertion's first byte. Prepare the reply with
   dl_link_prepare (reply_length is its result) before accepting this
   transaction, keeping the responder link and reply unchanged until this call
   returns. On PS1 the exchange ends after max(console frame, reply) bytes, on
   PS2 after DL_FRAME_MAX bytes; reply bytes past the frame are zero. */
enum dl_sio_result dl_sio_respond(
    dl_link *link,
    struct dl_sio_access access,
    uint8_t identifier,
    const uint8_t reply[DL_FRAME_MAX],
    size_t reply_length,
    dl_sio_exchange_byte exchange_byte,
    void *context);

#endif
