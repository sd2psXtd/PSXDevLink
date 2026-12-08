/* A C responder controlled by the Python interop test over raw stdio:
 * each exchange is a u16 length followed by that many console bytes; the
 * reply is a u16 length and the responder's frame. The responder echoes
 * every payload it receives. */
#include <stdio.h>

#include "devlink/link.h"

static dl_link link;

int main(void)
{
    dl_link_init(&link, DL_RESPONDER);
    uint8_t header[2];
    while (fread(header, 1, 2, stdin) == 2) {
        size_t length = header[0] | (size_t)header[1] << 8;
        uint8_t received[DL_FRAME_MAX], reply[DL_FRAME_MAX];
        if (length > sizeof(received) || fread(received, 1, length, stdin) != length) {
            return 1;
        }
        size_t reply_length = dl_link_prepare(&link, reply);
        uint8_t out[2] = {(uint8_t)reply_length, (uint8_t)(reply_length >> 8)};
        if (!reply_length || fwrite(out, 1, 2, stdout) != 2 ||
            fwrite(reply, 1, reply_length, stdout) != reply_length || fflush(stdout)) {
            return 1;
        }
        size_t exchanged = reply_length > length ? reply_length : length;
        for (size_t i = length; i < exchanged; ++i) {
            received[i] = 0;
        }
        dl_link_complete(&link, reply, received, exchanged);
        uint8_t payload[DL_PAYLOAD_MAX];
        while (dl_link_tx_free(&link)) {
            size_t taken = dl_link_take(&link, payload, sizeof(payload));
            if (!taken) {
                break;
            }
            if (!dl_link_queue(&link, payload, taken)) {
                return 1;
            }
        }
    }
    return ferror(stdin) ? 1 : 0;
}
