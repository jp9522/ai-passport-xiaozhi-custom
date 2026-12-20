#include "services/intercom_proto.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_crc(void) {
    /* Known vector for CRC-16/CCITT-FALSE of "123456789" is 0x29B1. */
    assert(ic_crc16((const uint8_t *)"123456789", 9) == 0x29B1u);
    assert(ic_crc16(NULL, 0) == 0xFFFFu);
    uint16_t a = ic_crc16((const uint8_t *)"abc", 3);
    assert(a != ic_crc16((const uint8_t *)"abd", 3));
}

static void test_frame_roundtrip(void) {
    uint8_t buf[IC_FRAME_MAX];
    const char *msg = "在的，你说";
    size_t n = ic_frame_encode(buf, sizeof buf, 42, 0x11223344u,
                               IC_T_TEXT, (const uint8_t *)msg, strlen(msg));
    assert(n == IC_HEADER_LEN + strlen(msg) + IC_CRC_LEN);
    ic_decoded_t d;
    assert(ic_frame_decode(buf, n, &d));
    assert(d.type == IC_T_TEXT && d.seq == 42 && d.device_id == 0x11223344u);
    assert(d.payload_len == strlen(msg));
    assert(memcmp(d.payload, msg, strlen(msg)) == 0);
    d.payload[d.payload_len] = '\0';
    assert(!strcmp((char *)d.payload, msg));

    /* Empty payload (HELLO/PING) must also round-trip. */
    n = ic_frame_encode(buf, sizeof buf, 7, 0x1u, IC_T_HELLO, NULL, 0);
    assert(n == IC_HEADER_LEN + IC_CRC_LEN);
    assert(ic_frame_decode(buf, n, &d) && d.payload_len == 0);
}

static void test_frame_rejects_bad_input(void) {
    uint8_t buf[IC_FRAME_MAX];
    size_t n = ic_frame_encode(buf, sizeof buf, 1, 0x1u, IC_T_PING, NULL, 0);
    ic_decoded_t d;

    /* Truncated, magic/version corrupted, trailing junk, and CRC bit flip
     * must all be rejected. This is the negative half of the guard test. */
    assert(!ic_frame_decode(buf, n - 1, &d));
    buf[0] ^= 0xFFu;
    assert(!ic_frame_decode(buf, n, &d));
    buf[0] ^= 0xFFu;
    buf[2] = IC_VERSION + 1;
    assert(!ic_frame_decode(buf, n, &d));
    buf[2] = IC_VERSION;
    assert(!ic_frame_decode(buf, n + 1, &d));
    buf[n - 1] ^= 0x01u; /* flip a CRC byte */
    assert(!ic_frame_decode(buf, n, &d));

    /* Null args and over-capacity payloads. */
    assert(ic_frame_encode(NULL, sizeof buf, 1, 1, IC_T_PING, NULL, 0) == 0);
    uint8_t big[IC_PAYLOAD_MAX + 1] = {0};
    assert(ic_frame_encode(buf, sizeof buf, 1, 1, IC_T_TEXT, big, sizeof big) == 0);
    assert(ic_frame_encode(buf, IC_HEADER_LEN, 1, 1, IC_T_PING, NULL, 0) == 0); /* cap too small */
    assert(!ic_frame_decode(NULL, n, &d));
    assert(!ic_frame_decode(buf, n, NULL));
}

static void test_seq_fresh(void) {
    assert(ic_seq_fresh(0, 1));
    assert(!ic_seq_fresh(0, 0));            /* replay */
    assert(!ic_seq_fresh(5, 3));            /* old */
    assert(!ic_seq_fresh(0xFFFEu, 0xFFFEu));
    assert(ic_seq_fresh(0xFFFEu, 0xFFFFu));
    assert(ic_seq_fresh(0xFFFFu, 0));       /* wrap */
    assert(!ic_seq_fresh(0x0000u, 0xFFFFu));/* wrap backwards */
    assert(ic_seq_fresh(0x8000u, 0x8001u));
    assert(!ic_seq_fresh(0x8000u, 0x0000u));/* half-window is not fresh */
}

static void test_turn_normal(void) {
    ic_turn_t t;
    ic_turn_init(&t);
    assert(t.state == IC_TURN_IDLE);
    /* We press: request -> grant -> talking -> release -> idle. */
    assert(ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 100));
    assert(t.state == IC_TURN_REQUESTING && !ic_turn_is_talking(&t));
    assert(ic_turn_on_event(&t, IC_TURN_EV_GRANT, 120));
    assert(ic_turn_is_talking(&t) && t.talk_ms == 120);
    assert(!ic_turn_on_event(&t, IC_TURN_EV_GRANT, 130)); /* no-op, no change */
    assert(ic_turn_on_event(&t, IC_TURN_EV_PTT_UP, 500));
    assert(t.state == IC_TURN_IDLE);
}

static void test_turn_listen_path(void) {
    ic_turn_t t;
    ic_turn_init(&t);
    /* Peer requests -> we listen -> peer releases -> idle. */
    assert(ic_turn_on_event(&t, IC_TURN_EV_REQ, 10));
    assert(ic_turn_is_listening(&t) && !ic_turn_is_talking(&t));
    assert(!ic_turn_on_event(&t, IC_TURN_EV_REQ, 20)); /* ignore duplicate */
    assert(ic_turn_on_event(&t, IC_TURN_EV_RELEASE, 30));
    assert(t.state == IC_TURN_IDLE);
}

static void test_turn_conflict_and_cancel(void) {
    ic_turn_t t;

    /* Both press at once while requesting: both back off. */
    ic_turn_init(&t);
    ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 0);
    assert(ic_turn_on_event(&t, IC_TURN_EV_REQ, 0));
    assert(t.state == IC_TURN_IDLE);

    /* While requesting, local cancel returns to idle. */
    ic_turn_init(&t);
    ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 0);
    assert(ic_turn_on_event(&t, IC_TURN_EV_PTT_UP, 0));
    assert(t.state == IC_TURN_IDLE);

    /* Grant timeout and peer-gone both return to idle. */
    ic_turn_init(&t);
    ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 0);
    assert(ic_turn_on_event(&t, IC_TURN_EV_TIMEOUT, 900));
    assert(t.state == IC_TURN_IDLE);
    ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 0);
    assert(ic_turn_on_event(&t, IC_TURN_EV_PEER_GONE, 0));
    assert(t.state == IC_TURN_IDLE);

    /* Listening + local press -> BUSY; peer release -> re-request; release
     * while busy with local up -> listening. */
    ic_turn_init(&t);
    ic_turn_on_event(&t, IC_TURN_EV_REQ, 0);
    assert(ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 0));
    assert(t.state == IC_TURN_BUSY && !ic_turn_is_talking(&t));
    assert(ic_turn_on_event(&t, IC_TURN_EV_RELEASE, 10));
    assert(t.state == IC_TURN_REQUESTING);
    ic_turn_init(&t);
    ic_turn_on_event(&t, IC_TURN_EV_REQ, 0);
    ic_turn_on_event(&t, IC_TURN_EV_PTT_DOWN, 0);
    assert(ic_turn_on_event(&t, IC_TURN_EV_PTT_UP, 0));
    assert(t.state == IC_TURN_LISTENING);

    assert(!strcmp(ic_turn_state_name(IC_TURN_TALKING), "talking"));
}

static void test_history(void) {
    ic_history_t h;
    ic_history_init(&h);
    assert(h.count == 0);
    assert(ic_history_get(&h, 0) == NULL);

    /* Push fewer than capacity; newest-first ordering. */
    unsigned partial = IC_HISTORY_MAX - 1;
    for (unsigned i = 0; i < partial; ++i) {
        ic_history_item_t it;
        memset(&it, 0, sizeof it);
        it.seq = (uint16_t)(i + 1);
        ic_history_push(&h, &it);
    }
    assert(h.count == partial);
    assert(ic_history_get(&h, 0)->seq == partial);
    assert(ic_history_get(&h, partial - 1)->seq == 1);
    assert(ic_history_get(&h, partial) == NULL); /* out of range guard */

    /* Wrap past capacity: exactly the most recent IC_HISTORY_MAX survive. */
    for (unsigned i = partial; i < 25; ++i) {
        ic_history_item_t it;
        memset(&it, 0, sizeof it);
        it.seq = (uint16_t)(i + 1);
        ic_history_push(&h, &it);
    }
    assert(h.count == IC_HISTORY_MAX);
    assert(ic_history_get(&h, 0)->seq == 25);
    assert(ic_history_get(&h, IC_HISTORY_MAX - 1)->seq == 25 - (IC_HISTORY_MAX - 1));
    assert(ic_history_get(&h, IC_HISTORY_MAX) == NULL);

    ic_history_clear(&h);
    assert(h.count == 0 && ic_history_get(&h, 0) == NULL);
}

static void test_text_copy(void) {
    char dst[IC_TEXT_MAX];
    /* ASCII truncation. */
    ic_text_copy(dst, sizeof dst, "hello world");
    assert(!strcmp(dst, "hello world"));
    ic_text_copy(dst, 4, "hello");
    assert(!strcmp(dst, "hel"));

    /* UTF-8: cutting a 3-byte char must not leave a partial sequence.
     * "你好呀" is 9 bytes; a cap of 5 allows only 4 bytes = "你" (3) + 1
     * continuation of "好", which must be dropped, leaving just "你". */
    ic_text_copy(dst, 5, "你好呀");
    assert(!strcmp(dst, "\xe4\xbd\xa0")); /* just "你" */
    ic_text_copy(dst, sizeof dst, "你好呀");
    assert(!strcmp(dst, "你好呀"));
    ic_text_copy(dst, sizeof dst, NULL);
    assert(dst[0] == '\0');
    ic_text_copy(NULL, 4, "x");
}

int main(void) {
    test_crc();
    test_frame_roundtrip();
    test_frame_rejects_bad_input();
    test_seq_fresh();
    test_turn_normal();
    test_turn_listen_path();
    test_turn_conflict_and_cancel();
    test_history();
    test_text_copy();
    puts("Intercom protocol: frames/CRC/replay, half-duplex turns, history, UTF-8 passed");
    return 0;
}
