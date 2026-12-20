// components/services/include/services/intercom_session.h
// Peer discovery + session bookkeeping for the walkie-talkie.
// Platform-agnostic: addresses are opaque 6-byte MACs, transport via callbacks.
// Kept separate from intercom_proto so it can be host-tested end to end.
#pragma once
#include "services/intercom_proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IC_SESSION_PORT        8766u   /* legacy: kept for wire compat, unused by ESP-NOW */
#define IC_PEER_TIMEOUT_MS     6000u   /* consider peer gone after this */
#define IC_HELLO_INTERVAL_MS   2000u
#define IC_PTT_GRANT_TIMEOUT   3000u
#define IC_PEER_ID_LEN         6u
typedef uint8_t ic_addr_t[IC_PEER_ID_LEN]; /* WiFi MAC, e.g. 20:25:65:03:13:f0 */

typedef struct {
    uint32_t device_id;
    ic_addr_t addr;
    uint16_t last_seq;
    uint32_t last_seen_ms;
    char nickname[IC_NICK_MAX];
    bool seen;
} ic_peer_t;

typedef struct {
    uint32_t self_id;
    char nickname[IC_NICK_MAX];
    ic_peer_t peer;                 /* fixed 1:1 pairing: most recent live peer */
    ic_turn_t turn;
    uint32_t last_hello_ms;
    uint16_t tx_seq;
    /* diagnostics */
    uint32_t frames_tx, frames_rx, frames_dropped;
} ic_session_t;

void ic_session_init(ic_session_t *s, uint32_t self_id, const char *nickname);

/* Process a decoded, CRC-valid frame from addr. Returns the logical message
 * type that the caller should react to (e.g. play PCM, show text), or
 * IC_T_PING for a pure keepalive. A peer unknown so far is only created by
 * HELLO / HELLO_ACK / PING (control frames); replay and payload frames from
 * strangers are filtered here. */
uint8_t ic_session_on_frame(ic_session_t *s, const ic_decoded_t *f,
                            const ic_addr_t addr, uint32_t now_ms);

/* True when the peer is currently considered online. */
bool ic_session_peer_online(const ic_session_t *s, uint32_t now_ms);

/* Periodic maintenance: sends HELLO when due, times out the peer and the
 * pending grant. Fills up to 2 outgoing frames via the provided emitter.
 * Returns number of frames emitted. `emit` serializes+transmits a frame. */
typedef void (*ic_emit_fn)(void *ctx, uint8_t type, const uint8_t *payload,
                           size_t len, const ic_addr_t *dst_or_null);
size_t ic_session_tick(ic_session_t *s, uint32_t now_ms,
                       ic_emit_fn emit, void *ctx);

/* Helpers to build outgoing frames with the next sequence number. */
size_t ic_session_build(ic_session_t *s, uint8_t type, const uint8_t *payload,
                        size_t len, uint8_t *buf, size_t cap);

#ifdef __cplusplus
}
#endif
