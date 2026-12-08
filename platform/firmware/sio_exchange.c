#include "sio_exchange.h"

enum dl_sio_result dl_sio_respond(
    dl_link *link,
    struct dl_sio_access access,
    uint8_t identifier,
    const uint8_t reply[DL_FRAME_MAX],
    size_t reply_length,
    dl_sio_exchange_byte exchange_byte,
    void *context)
{
    bool eligible_bus = access.bus == DL_SIO_BUS_PS1 ||
        (access.bus == DL_SIO_BUS_PS2_RETAIL && access.ps2_host_confirmed);
    if (identifier != DL_SIO_ID || !access.opt_in || !access.serial_profile ||
        !eligible_bus || reply_length < DL_FRAME_OVERHEAD || reply_length > DL_FRAME_MAX) {
        return DL_SIO_IGNORED;
    }

    const bool ps1 = access.bus == DL_SIO_BUS_PS1;
    uint8_t request[DL_FRAME_MAX];
    request[0] = identifier;
    size_t length = ps1 ? reply_length : DL_FRAME_MAX;
    for (size_t offset = 1; offset < length; ++offset) {
        /* PS1: extend to the console's frame once its length is known. */
        if (ps1 && offset == DL_LENGTH_KNOWN) {
            length = dl_exchange_length(reply_length, request, offset);
        }
        if (offset >= length) {
            break;
        }
        uint8_t tx = offset < reply_length ? reply[offset] : 0;
        /* The ACK decision needs the final length; it is known after byte 14. */
        bool last = offset + 1 == length && (!ps1 || offset >= DL_LENGTH_KNOWN);
        if (!exchange_byte(context, tx, last, &request[offset])) {
            return DL_SIO_ABORTED;
        }
    }

    return dl_link_complete(link, reply, request, length) ? DL_SIO_COMPLETE : DL_SIO_REJECTED;
}
