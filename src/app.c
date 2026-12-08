#include "devlink/app.h"

#include <string.h>

uint16_t dl_get16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | ((uint16_t)bytes[1] << 8));
}

uint32_t dl_get32(const uint8_t *bytes)
{
    return dl_get16(bytes) | ((uint32_t)dl_get16(bytes + 2) << 16);
}

void dl_put16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

void dl_put32(uint8_t *bytes, uint32_t value)
{
    dl_put16(bytes, (uint16_t)value);
    dl_put16(bytes + 2, (uint16_t)(value >> 16));
}

bool dl_packet_decode(dl_packet *packet, const uint8_t *raw, size_t length)
{
    if (length < DL_APP_HEADER || length > DL_PAYLOAD_MAX || raw[2] > DL_APP_EVENT) {
        return false;
    }
    packet->command = dl_get16(raw);
    packet->kind = raw[2];
    packet->status = raw[3];
    packet->request_id = dl_get32(raw + 4);
    packet->run_id = dl_get32(raw + 8);
    packet->body = raw + DL_APP_HEADER;
    packet->length = length - DL_APP_HEADER;
    return true;
}

size_t dl_packet_encode(const dl_packet *packet, uint8_t out[DL_PAYLOAD_MAX])
{
    if (packet->length > DL_APP_MAX_BODY || (packet->length && !packet->body)) {
        return 0;
    }
    /* The body may overlap `out` (a memmove; freestanding targets provide
     * only memcpy, memset and memcmp). */
    uint8_t *body = out + DL_APP_HEADER;
    if (packet->body > body) {
        for (size_t i = 0; i < packet->length; ++i) {
            body[i] = packet->body[i];
        }
    } else if (packet->body < body) {
        for (size_t i = packet->length; i--;) {
            body[i] = packet->body[i];
        }
    }
    dl_put16(out, packet->command);
    out[2] = packet->kind;
    out[3] = packet->status;
    dl_put32(out + 4, packet->request_id);
    dl_put32(out + 8, packet->run_id);
    return DL_APP_HEADER + packet->length;
}

dl_packet dl_packet_response(const dl_packet *request, enum dl_app_status status)
{
    dl_packet response = {request->command, DL_APP_RESPONSE, (uint8_t)status,
                          request->request_id, request->run_id, NULL, 0};
    return response;
}
