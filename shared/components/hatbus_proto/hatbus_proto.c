// HAT Bus framing — encoder, streaming decoder, CRC16. Pure C, no ESP-IDF
// dependencies, unit-testable on the host.

#include "hatbus_proto.h"

#include <string.h>

uint16_t hatbus_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                                 : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

size_t hatbus_encode(uint8_t *buf, size_t bufsz,
                     uint8_t type, uint8_t seq,
                     const void *payload, uint8_t len)
{
    if (len > HATBUS_MAX_PAYLOAD) return 0;
    const size_t total = (size_t)len + HATBUS_FRAME_OVERHEAD;
    if (bufsz < total) return 0;
    if (len > 0 && payload == NULL) return 0;

    buf[0] = HATBUS_SOF;
    buf[1] = len;
    buf[2] = type;
    buf[3] = seq;
    if (len > 0) memcpy(&buf[4], payload, len);

    const uint16_t crc = hatbus_crc16(&buf[1], 3u + len);
    buf[4 + len] = (uint8_t)(crc & 0xFF);
    buf[5 + len] = (uint8_t)(crc >> 8);
    return total;
}

enum {
    ST_SOF = 0,   // hunting for 0xAA
    ST_LEN,
    ST_BODY,      // TYPE, SEQ, payload, CRC — collected into raw[]
};

void hatbus_decoder_init(hatbus_decoder_t *d)
{
    memset(d, 0, sizeof(*d));
}

void hatbus_decoder_idle(hatbus_decoder_t *d)
{
    if (d->state != ST_SOF) {
        d->state = ST_SOF;
        d->resyncs++;
    }
}

bool hatbus_decoder_feed(hatbus_decoder_t *d, uint8_t byte, hatbus_frame_t *out)
{
    switch (d->state) {
    case ST_SOF:
        if (byte == HATBUS_SOF) d->state = ST_LEN;
        return false;

    case ST_LEN:
        if (byte > HATBUS_MAX_PAYLOAD) {
            // Bogus length — most likely we synced on a 0xAA that was
            // payload/CRC, not a real SOF. Drop and re-hunt.
            d->state = ST_SOF;
            return false;
        }
        d->len   = byte;
        d->idx   = 0;
        d->raw[0] = byte;                       // raw[] = LEN,TYPE,SEQ,payload,CRC
        d->state = ST_BODY;
        return false;

    case ST_BODY: {
        // Bytes still expected after LEN: TYPE+SEQ+payload+CRC16.
        const uint8_t body_total = (uint8_t)(2 + d->len + 2);
        d->raw[1 + d->idx] = byte;
        d->idx++;
        if (d->idx < body_total) return false;

        d->state = ST_SOF;
        const uint16_t rx_crc = (uint16_t)d->raw[1 + body_total - 2]
                              | (uint16_t)((uint16_t)d->raw[1 + body_total - 1] << 8);
        const uint16_t calc   = hatbus_crc16(d->raw, 3u + d->len);
        if (rx_crc != calc) {
            d->crc_errors++;
            return false;
        }
        out->len  = d->len;
        out->type = d->raw[1];
        out->seq  = d->raw[2];
        if (d->len > 0) memcpy(out->payload, &d->raw[3], d->len);
        d->frames_ok++;
        return true;
    }

    default:
        d->state = ST_SOF;
        return false;
    }
}
