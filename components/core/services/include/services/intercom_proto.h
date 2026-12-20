// components/services/include/services/intercom_proto.h
// LAN walkie-talkie wire protocol + half-duplex turn arbitration + history.
// Pure logic: no ESP-IDF / lwIP / LVGL dependency, so it runs in host tests.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Wire format -------------------------------------------------------
 * All multi-byte fields are little-endian on the wire.
 *   offset  size  field
 *   0       2     magic  0x4943 ("IC", intercom)
 *   2       1     version (IC_VERSION)
 *   3       1     type    (ic_msg_type_t)
 *   4       2     seq     wrapping sequence number
 *   6       4     device_id 32-bit short id derived from MAC
 *   10      2     payload_len (<= IC_PAYLOAD_MAX)
 *   12      N     payload
 *   12+N    2     crc16 over bytes [0 .. 12+N)
 */
#define IC_MAGIC        0x4943u
#define IC_VERSION      1u
#define IC_HEADER_LEN   12u
#define IC_CRC_LEN      2u
#define IC_PAYLOAD_MAX  1024u
#define IC_FRAME_MAX    (IC_HEADER_LEN + IC_PAYLOAD_MAX + IC_CRC_LEN)

/* Voice frame: raw 16-bit little-endian mono PCM, 16 kHz.
 * Sized to fit an ESP-NOW packet in one shot: 110 samples = 220 bytes payload,
 * plus 12-byte header + 2-byte CRC = 234 bytes, under the 250-byte ESP-NOW
 * limit. No fragmentation on the ESP32-C3 (no PSRAM for reassembly). */
#define IC_PCM_RATE     16000u
#define IC_PCM_FRAME_SAMPLES 110u
#define IC_PCM_FRAME_BYTES   (IC_PCM_FRAME_SAMPLES * 2u)
#define IC_PCM_PACKETS_PER_SEC (IC_PCM_RATE / IC_PCM_FRAME_SAMPLES) /* ~145 */

typedef enum {
    IC_T_HELLO  = 1,  /* discovery broadcast; payload = nickname (utf-8) */
    IC_T_HELLO_ACK = 2,/* direct reply to a HELLO */
    IC_T_PTT_REQ = 3,  /* request the talk token */
    IC_T_PTT_GRANT = 4,/* peer grants the token (we may talk) */
    IC_T_PTT_RELEASE = 5,/* talker releases the token */
    IC_T_PCM     = 6,  /* voice payload */
    IC_T_TEXT    = 7,  /* synchronized transcript / quick phrase (utf-8) */
    IC_T_PING    = 8,
    IC_T_PONG    = 9,
    IC_T_BYE     = 10,
} ic_msg_type_t;

typedef struct {
    uint8_t  type;
    uint16_t seq;
    uint32_t device_id;
    const uint8_t *payload;
    size_t   payload_len;
} ic_frame_t;

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflect/xorout). */
uint16_t ic_crc16(const uint8_t *data, size_t len);

/* Encode a frame into buf (cap bytes). Returns bytes written, or 0 on error
 * (null args, payload too large, cap too small). */
size_t ic_frame_encode(uint8_t *buf, size_t cap, uint16_t seq,
                       uint32_t device_id, uint8_t type,
                       const uint8_t *payload, size_t payload_len);

/* Decode + validate a datagram. Copies payload into out_payload.
 * Returns true only when magic/version/length/crc all check out. */
typedef struct {
    uint8_t  type;
    uint16_t seq;
    uint32_t device_id;
    uint8_t  payload[IC_PAYLOAD_MAX];
    size_t   payload_len;
} ic_decoded_t;
bool ic_frame_decode(const uint8_t *buf, size_t len, ic_decoded_t *out);

/* ---- Sequence anti-replay ---------------------------------------------
 * A packet is fresh if seq is strictly greater than last, modulo 16-bit
 * wrap, and not identical. Used with a per-peer last-seq slot. */
bool ic_seq_fresh(uint16_t last, uint16_t seq);

/* ---- Half-duplex turn arbitration -------------------------------------
 * Walkie-talkie semantics: exactly one side owns the talk token.  The state
 * machine is symmetric; each device instantiates one and feeds it local key
 * events plus remote frames.  It never blocks or sleeps.
 *
 *   IDLE --local PTT_DOWN--> REQUESTING --grant--> TALKING --local UP--> IDLE
 *   IDLE --grant from peer--> LISTENING --peer release--> IDLE
 *   any  --peer REQ while we hold--> BUSY (we must not talk until released)
 */
typedef enum {
    IC_TURN_IDLE = 0,
    IC_TURN_REQUESTING,  /* we pressed PTT, waiting for grant */
    IC_TURN_TALKING,     /* we own the token, sending PCM */
    IC_TURN_LISTENING,   /* peer owns the token, playing PCM */
    IC_TURN_BUSY,        /* peer owns token and we also want to talk */
} ic_turn_state_t;

typedef enum {
    IC_TURN_EV_PTT_DOWN = 0, /* local user pressed talk key */
    IC_TURN_EV_PTT_UP,       /* local user released talk key */
    IC_TURN_EV_REQ,          /* remote PTT_REQ received */
    IC_TURN_EV_GRANT,        /* remote PTT_GRANT received */
    IC_TURN_EV_RELEASE,      /* remote PTT_RELEASE received */
    IC_TURN_EV_TIMEOUT,      /* grant request timed out */
    IC_TURN_EV_PEER_GONE,    /* peer heartbeat lost */
} ic_turn_event_t;

typedef struct {
    ic_turn_state_t state;
    uint32_t request_ms;     /* timestamp of last request, for timeout */
    uint32_t talk_ms;        /* accumulated talk duration of current turn */
} ic_turn_t;

void ic_turn_init(ic_turn_t *t);
/* Apply an event. Returns true if the state changed. */
bool ic_turn_on_event(ic_turn_t *t, ic_turn_event_t ev, uint32_t now_ms);
/* True when local mic capture should be active. */
static inline bool ic_turn_is_talking(const ic_turn_t *t) {
    return t->state == IC_TURN_TALKING;
}
/* True when incoming PCM should be played to the speaker. */
static inline bool ic_turn_is_listening(const ic_turn_t *t) {
    return t->state == IC_TURN_LISTENING;
}
const char *ic_turn_state_name(ic_turn_state_t s);

/* ---- Recent voice history (ring buffer) --------------------------------
 * Stores metadata + synchronized text for the last IC_HISTORY_MAX voice
 * messages. Raw PCM is intentionally NOT retained: on ESP32-C3 (no PSRAM)
 * buffered 16 kHz PCM cannot fit in RAM. The transcript + duration + peer +
 * timestamp give a browsable "recent voice" list, which is what the UI renders.
 * Capacity matches the four rows the page shows, so the whole list fits on
 * one screen and no scrolling is needed. */
#define IC_HISTORY_MAX 4
#define IC_TEXT_MAX    96
#define IC_NICK_MAX    24

typedef enum { IC_DIR_IN = 0, IC_DIR_OUT = 1 } ic_direction_t;

typedef struct {
    uint16_t       seq;
    uint32_t       device_id;
    uint32_t       ts_ms;
    uint16_t       duration_ms;
    ic_direction_t dir;
    char           text[IC_TEXT_MAX];
} ic_history_item_t;

typedef struct {
    ic_history_item_t items[IC_HISTORY_MAX];
    size_t  count;   /* number of valid entries, <= IC_HISTORY_MAX */
    size_t  head;    /* index of the newest entry */
} ic_history_t;

void ic_history_init(ic_history_t *h);
/* Append one entry; oldest is evicted when full. Returns the new head index. */
size_t ic_history_push(ic_history_t *h, const ic_history_item_t *item);
/* Get the i-th newest entry (i=0 newest). Returns NULL when out of range. */
const ic_history_item_t *ic_history_get(const ic_history_t *h, size_t i);
void ic_history_clear(ic_history_t *h);

/* UTF-8 safe truncation into a NUL-terminated buffer of cap bytes. */
void ic_text_copy(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif
