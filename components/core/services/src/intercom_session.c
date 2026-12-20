// components/services/src/intercom_session.c
#include "services/intercom_session.h"
#include <string.h>

void ic_session_init(ic_session_t *s, uint32_t self_id, const char *nickname) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->self_id = self_id;
    ic_text_copy(s->nickname, sizeof s->nickname, nickname ? nickname : "Passport");
    ic_turn_init(&s->turn);
}

size_t ic_session_build(ic_session_t *s, uint8_t type, const uint8_t *payload,
                        size_t len, uint8_t *buf, size_t cap) {
    if (!s || !buf) return 0;
    return ic_frame_encode(buf, cap, s->tx_seq++, s->self_id, type, payload, len);
}

bool ic_session_peer_online(const ic_session_t *s, uint32_t now_ms) {
    if (!s || !s->peer.seen) return false;
    return (uint32_t)(now_ms - s->peer.last_seen_ms) < IC_PEER_TIMEOUT_MS;
}

uint8_t ic_session_on_frame(ic_session_t *s, const ic_decoded_t *f,
                            const ic_addr_t addr, uint32_t now_ms) {
    if (!s || !f) return 0;
    /* Ignore our own loopback (broadcasts echo back to sender). */
    if (f->device_id == s->self_id) return 0;

    bool is_peer = s->peer.seen && f->device_id == s->peer.device_id;
    if (!is_peer) {
        /* Accept a new peer from discovery (HELLO) or from a keepalive PING.
         * A PING is only sent to peers that already consider us online, so it
         * proves the sender exists even when its own HELLO never reached us
         * (one-sided reception would otherwise stay asymmetric forever: the
         * online side stops broadcasting HELLO and only unicasts PING).
         * Payload-bearing frames (PCM/TEXT/turn) still cannot open a slot. */
        if (f->type != IC_T_HELLO && f->type != IC_T_HELLO_ACK &&
            f->type != IC_T_PING) return 0;
        /* Fixed 1:1 pairing: while the paired peer is live, discovery frames
         * from any other device are ignored so a third unit cannot take the
         * slot. Re-pairing is only allowed after the peer times out. */
        if (s->peer.seen && ic_session_peer_online(s, now_ms)) return 0;
        s->peer.seen = true;
        s->peer.device_id = f->device_id;
        memcpy(s->peer.addr, addr, IC_PEER_ID_LEN);
        s->peer.last_seq = f->seq;
        s->peer.nickname[0] = '\0';
        if (f->payload_len) {
            char tmp[IC_NICK_MAX];
            size_t n = f->payload_len < sizeof tmp - 1 ? f->payload_len : sizeof tmp - 1;
            memcpy(tmp, f->payload, n);
            tmp[n] = '\0';
            ic_text_copy(s->peer.nickname, sizeof s->peer.nickname, tmp);
        }
    } else {
        /* Address may change if the peer re-associated; track it. */
        memcpy(s->peer.addr, addr, IC_PEER_ID_LEN);
        /* Anti-replay: drop stale/duplicate sequences. */
        if (f->type != IC_T_HELLO && f->type != IC_T_HELLO_ACK &&
            !ic_seq_fresh(s->peer.last_seq, f->seq)) {
            ++s->frames_dropped;
            return 0;
        }
        s->peer.last_seq = f->seq;
    }
    s->peer.last_seen_ms = now_ms;
    ++s->frames_rx;

    /* Drive the half-duplex turn state machine from turn-control frames. */
    switch (f->type) {
        case IC_T_PTT_REQ:     ic_turn_on_event(&s->turn, IC_TURN_EV_REQ, now_ms); break;
        case IC_T_PTT_GRANT:   ic_turn_on_event(&s->turn, IC_TURN_EV_GRANT, now_ms); break;
        case IC_T_PTT_RELEASE: ic_turn_on_event(&s->turn, IC_TURN_EV_RELEASE, now_ms); break;
        default: break;
    }
    return f->type; /* caller reacts: PCM->play, TEXT->display, etc. */
}

size_t ic_session_tick(ic_session_t *s, uint32_t now_ms,
                       ic_emit_fn emit, void *ctx) {
    if (!s) return 0;
    size_t emitted = 0;
    bool online = ic_session_peer_online(s, now_ms);

    if (emit) {
        if (!online && (uint32_t)(now_ms - s->last_hello_ms) >= IC_HELLO_INTERVAL_MS) {
            /* Discover by broadcast (dst=NULL). */
            emit(ctx, IC_T_HELLO, (const uint8_t *)s->nickname,
                 strlen(s->nickname), NULL);
            s->last_hello_ms = now_ms;
            ++emitted;
        }
        if (online && (uint32_t)(now_ms - s->last_hello_ms) >= IC_HELLO_INTERVAL_MS * 2u) {
            /* Keepalive unicast to known peer. Carries our nickname so a peer
             * that only ever hears this PING still learns who we are. */
            emit(ctx, IC_T_PING, (const uint8_t *)s->nickname,
                 strlen(s->nickname), &s->peer.addr);
            s->last_hello_ms = now_ms;
            ++emitted;
        }
    }

    /* Turn timers. */
    if (s->turn.state == IC_TURN_REQUESTING &&
        (uint32_t)(now_ms - s->turn.request_ms) >= IC_PTT_GRANT_TIMEOUT) {
        ic_turn_on_event(&s->turn, IC_TURN_EV_TIMEOUT, now_ms);
    }
    if (!online && s->turn.state != IC_TURN_IDLE) {
        ic_turn_on_event(&s->turn, IC_TURN_EV_PEER_GONE, now_ms);
    }
    return emitted;
}
