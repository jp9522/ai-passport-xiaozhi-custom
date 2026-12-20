// components/services/src/intercom_proto.c
#include "services/intercom_proto.h"
#include <string.h>

uint16_t ic_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFu;
    if (!data) return crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                  : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void put_u16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}
static uint16_t get_u16le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static void put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static uint32_t get_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

size_t ic_frame_encode(uint8_t *buf, size_t cap, uint16_t seq,
                       uint32_t device_id, uint8_t type,
                       const uint8_t *payload, size_t payload_len) {
    if (!buf) return 0;
    if (payload_len > IC_PAYLOAD_MAX) return 0;
    if (payload_len && !payload) return 0;
    size_t total = IC_HEADER_LEN + payload_len + IC_CRC_LEN;
    if (cap < total) return 0;

    put_u16le(buf + 0, IC_MAGIC);
    buf[2] = (uint8_t)IC_VERSION;
    buf[3] = type;
    put_u16le(buf + 4, seq);
    put_u32le(buf + 6, device_id);
    put_u16le(buf + 10, (uint16_t)payload_len);
    if (payload_len) memcpy(buf + IC_HEADER_LEN, payload, payload_len);
    put_u16le(buf + IC_HEADER_LEN + payload_len,
              ic_crc16(buf, IC_HEADER_LEN + payload_len));
    return total;
}

bool ic_frame_decode(const uint8_t *buf, size_t len, ic_decoded_t *out) {
    if (!buf || !out) return false;
    if (len < IC_HEADER_LEN + IC_CRC_LEN) return false;
    if (get_u16le(buf + 0) != IC_MAGIC) return false;
    if (buf[2] != IC_VERSION) return false;
    size_t payload_len = get_u16le(buf + 10);
    if (payload_len > IC_PAYLOAD_MAX) return false;
    size_t total = IC_HEADER_LEN + payload_len + IC_CRC_LEN;
    if (len != total) return false;
    uint16_t want = get_u16le(buf + IC_HEADER_LEN + payload_len);
    if (ic_crc16(buf, IC_HEADER_LEN + payload_len) != want) return false;

    out->type = buf[3];
    out->seq = get_u16le(buf + 4);
    out->device_id = get_u32le(buf + 6);
    out->payload_len = payload_len;
    if (payload_len) memcpy(out->payload, buf + IC_HEADER_LEN, payload_len);
    return true;
}

bool ic_seq_fresh(uint16_t last, uint16_t seq) {
    if (seq == last) return false;
    return (uint16_t)(seq - last) < 0x8000u;
}

void ic_turn_init(ic_turn_t *t) {
    if (!t) return;
    t->state = IC_TURN_IDLE;
    t->request_ms = 0;
    t->talk_ms = 0;
}

bool ic_turn_on_event(ic_turn_t *t, ic_turn_event_t ev, uint32_t now_ms) {
    if (!t) return false;
    ic_turn_state_t before = t->state;
    switch (t->state) {
        case IC_TURN_IDLE:
            if (ev == IC_TURN_EV_PTT_DOWN) {
                t->state = IC_TURN_REQUESTING;
                t->request_ms = now_ms;
            } else if (ev == IC_TURN_EV_REQ) {
                /* Peer asked to talk; grant it and start listening. */
                t->state = IC_TURN_LISTENING;
            }
            break;

        case IC_TURN_REQUESTING:
            if (ev == IC_TURN_EV_PTT_UP) {
                t->state = IC_TURN_IDLE;                 /* local cancel */
            } else if (ev == IC_TURN_EV_GRANT) {
                t->state = IC_TURN_TALKING;
                t->talk_ms = now_ms;                     /* talk start stamp */
            } else if (ev == IC_TURN_EV_REQ) {
                /* Both sides pressed at once: both back off to avoid deadlock. */
                t->state = IC_TURN_IDLE;
            } else if (ev == IC_TURN_EV_TIMEOUT || ev == IC_TURN_EV_PEER_GONE) {
                t->state = IC_TURN_IDLE;
            }
            break;

        case IC_TURN_TALKING:
            if (ev == IC_TURN_EV_PTT_UP || ev == IC_TURN_EV_PEER_GONE) {
                t->state = IC_TURN_IDLE;
            }
            /* Remote REQ/RELEASE while we hold the token are ignored. */
            break;

        case IC_TURN_LISTENING:
            if (ev == IC_TURN_EV_RELEASE || ev == IC_TURN_EV_PEER_GONE) {
                t->state = IC_TURN_IDLE;
            } else if (ev == IC_TURN_EV_PTT_DOWN) {
                /* We want to talk but peer still holds the token. */
                t->state = IC_TURN_BUSY;
                t->request_ms = now_ms;
            }
            break;

        case IC_TURN_BUSY:
            if (ev == IC_TURN_EV_RELEASE) {
                /* Peer finished; re-request now that our key is still down. */
                t->state = IC_TURN_REQUESTING;
                t->request_ms = now_ms;
            } else if (ev == IC_TURN_EV_PTT_UP) {
                t->state = IC_TURN_LISTENING;            /* changed our mind */
            } else if (ev == IC_TURN_EV_PEER_GONE) {
                t->state = IC_TURN_IDLE;
            }
            break;

        default:
            t->state = IC_TURN_IDLE;
            break;
    }
    return t->state != before;
}

const char *ic_turn_state_name(ic_turn_state_t s) {
    switch (s) {
        case IC_TURN_IDLE:       return "idle";
        case IC_TURN_REQUESTING: return "requesting";
        case IC_TURN_TALKING:    return "talking";
        case IC_TURN_LISTENING:  return "listening";
        case IC_TURN_BUSY:       return "busy";
        default:                 return "?";
    }
}

void ic_history_init(ic_history_t *h) {
    if (!h) return;
    memset(h, 0, sizeof(*h));
}

size_t ic_history_push(ic_history_t *h, const ic_history_item_t *item) {
    if (!h || !item) return h ? h->head : 0;
    h->head = (h->head + 1) % IC_HISTORY_MAX;
    h->items[h->head] = *item;
    h->items[h->head].text[IC_TEXT_MAX - 1] = '\0';
    if (h->count < IC_HISTORY_MAX) ++h->count;
    return h->head;
}

const ic_history_item_t *ic_history_get(const ic_history_t *h, size_t i) {
    if (!h || i >= h->count) return NULL;
    size_t idx = (h->head + IC_HISTORY_MAX - i) % IC_HISTORY_MAX;
    return &h->items[idx];
}

void ic_history_clear(ic_history_t *h) {
    if (!h) return;
    memset(h, 0, sizeof(*h));
}

/* UTF-8 safe copy: never leave a partial multi-byte sequence at the end. */
void ic_text_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    if (n > 0) {
        /* Walk back to the lead byte of the last (possibly truncated) char. */
        size_t start = n - 1;
        while (start > 0 && ((unsigned char)src[start] & 0xC0u) == 0x80u) --start;
        unsigned char lead = (unsigned char)src[start];
        size_t need = 1;
        if      ((lead & 0x80u) == 0x00u) need = 1; /* ASCII */
        else if ((lead & 0xE0u) == 0xC0u) need = 2;
        else if ((lead & 0xF0u) == 0xE0u) need = 3;
        else if ((lead & 0xF8u) == 0xF0u) need = 4;
        /* If that character does not fit wholly in [0,n), drop it entirely. */
        if (start + need > n) n = start;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}
