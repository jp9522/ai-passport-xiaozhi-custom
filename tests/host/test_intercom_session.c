#include "services/intercom_session.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static ic_addr_t A = {0x20,0x25,0x65,0x03,0x13,0xf0};
static ic_addr_t B = {0x4c,0x11,0xae,0x2f,0x54,0x88};

typedef struct { uint8_t types[16]; size_t n; const ic_addr_t *last_dst; } sink_t;
static void emit(void *ctx, uint8_t type, const uint8_t *payload,
                 size_t len, const ic_addr_t *dst) {
    (void)payload; (void)len;
    sink_t *s = (sink_t *)ctx;
    if (s->n < 16) s->types[s->n++] = type;
    s->last_dst = dst;
}

static ic_decoded_t make_frame(uint8_t type, uint16_t seq, uint32_t dev,
                               const char *payload) {
    ic_decoded_t f;
    memset(&f, 0, sizeof f);
    f.type = type; f.seq = seq; f.device_id = dev;
    if (payload) {
        f.payload_len = strlen(payload);
        memcpy(f.payload, payload, f.payload_len);
    }
    return f;
}

static void test_discovery_and_pairing(void) {
    ic_session_t s;
    ic_session_init(&s, 0xAAAAu, "客厅");
    assert(!ic_session_peer_online(&s, 0));

    /* A stray PCM frame cannot create a peer (only HELLO can). */
    ic_decoded_t f = make_frame(IC_T_PCM, 1, 0xBBBBu, NULL);
    assert(ic_session_on_frame(&s, &f, A, 100) == 0);
    assert(!s.peer.seen);

    /* HELLO establishes the peer and nickname. */
    f = make_frame(IC_T_HELLO, 2, 0xBBBBu, "卧室");
    assert(ic_session_on_frame(&s, &f, A, 200) == IC_T_HELLO);
    assert(s.peer.seen && s.peer.device_id == 0xBBBBu);
    assert(!memcmp(s.peer.addr, A, IC_PEER_ID_LEN));
    assert(!strcmp(s.peer.nickname, "卧室"));
    assert(ic_session_peer_online(&s, 200));
    assert(ic_session_peer_online(&s, 200 + IC_PEER_TIMEOUT_MS - 1));
    assert(!ic_session_peer_online(&s, 200 + IC_PEER_TIMEOUT_MS));

    /* Our own broadcast echo is ignored even though id matches self. */
    f = make_frame(IC_T_HELLO, 3, 0xAAAAu, "me");
    assert(ic_session_on_frame(&s, &f, A, 210) == 0);
}

static void test_replay_and_address_tracking(void) {
    ic_session_t s;
    ic_session_init(&s, 0xAAAAu, "A");
    ic_decoded_t hello = make_frame(IC_T_HELLO, 10, 0xBBBBu, "B");
    ic_session_on_frame(&s, &hello, A, 100);

    /* Fresh text is accepted. */
    ic_decoded_t txt = make_frame(IC_T_TEXT, 11, 0xBBBBu, "出发吧");
    assert(ic_session_on_frame(&s, &txt, A, 110) == IC_T_TEXT);

    /* Same/old seq is dropped as replay. */
    size_t before = s.frames_dropped;
    assert(ic_session_on_frame(&s, &txt, A, 120) == 0);
    assert(s.frames_dropped == before + 1);
    ic_decoded_t old = make_frame(IC_T_TEXT, 9, 0xBBBBu, "old");
    assert(ic_session_on_frame(&s, &old, A, 130) == 0);

    /* A different device's non-discovery frame is ignored. */
    ic_decoded_t other = make_frame(IC_T_TEXT, 99, 0xCCCCu, "intruder");
    assert(ic_session_on_frame(&s, &other, B, 140) == 0);

    /* Peer address can move (re-association) via a fresh frame. */
    ic_decoded_t move = make_frame(IC_T_PING, 12, 0xBBBBu, NULL);
    assert(ic_session_on_frame(&s, &move, B, 150) == IC_T_PING);
    assert(!memcmp(s.peer.addr, B, IC_PEER_ID_LEN));
}

static void test_turn_driven_by_frames(void) {
    ic_session_t s;
    ic_session_init(&s, 0xAAAAu, "A");
    ic_decoded_t hello = make_frame(IC_T_HELLO, 1, 0xBBBBu, "B");
    ic_session_on_frame(&s, &hello, A, 100);

    /* Peer requests -> we listen. */
    ic_decoded_t req = make_frame(IC_T_PTT_REQ, 2, 0xBBBBu, NULL);
    ic_session_on_frame(&s, &req, A, 110);
    assert(ic_turn_is_listening(&s.turn));

    /* Peer releases -> idle. */
    ic_decoded_t rel = make_frame(IC_T_PTT_RELEASE, 3, 0xBBBBu, NULL);
    ic_session_on_frame(&s, &rel, A, 200);
    assert(s.turn.state == IC_TURN_IDLE);
}

static void test_tick_emits_hello_then_peer_lost(void) {
    ic_session_t s;
    ic_session_init(&s, 0xAAAAu, "A");
    sink_t sink = {0};

    /* No peer: broadcast HELLO on due, not before. */
    assert(ic_session_tick(&s, 100, emit, &sink) == 0);
    assert(sink.n == 0);
    assert(ic_session_tick(&s, 100 + IC_HELLO_INTERVAL_MS, emit, &sink) == 1);
    assert(sink.types[0] == IC_T_HELLO && sink.last_dst == NULL);

    /* Pair, then keepalive unicast uses peer address. */
    ic_decoded_t hello = make_frame(IC_T_HELLO, 1, 0xBBBBu, "B");
    ic_session_on_frame(&s, &hello, A, 100 + IC_HELLO_INTERVAL_MS);
    sink.n = 0;
    size_t e = ic_session_tick(&s, 100 + IC_HELLO_INTERVAL_MS + IC_HELLO_INTERVAL_MS*2, emit, &sink);
    assert(e == 1 && sink.types[0] == IC_T_PING);
    assert(sink.last_dst != NULL && !memcmp(*sink.last_dst, A, 4));

    /* Once the peer times out, a pending turn is cleared. */
    ic_decoded_t req = make_frame(IC_T_PTT_REQ, 2, 0xBBBBu, NULL);
    ic_session_on_frame(&s, &req, A, 100 + IC_HELLO_INTERVAL_MS + IC_HELLO_INTERVAL_MS*2);
    assert(ic_turn_is_listening(&s.turn));
    ic_session_tick(&s, 100 + IC_HELLO_INTERVAL_MS + IC_HELLO_INTERVAL_MS*2 + IC_PEER_TIMEOUT_MS + 10, emit, &sink);
    assert(s.turn.state == IC_TURN_IDLE);
}

static void test_ping_from_unknown_pairs(void) {
    /* One-sided reception: A heard B and went online; its HELLO never
     * reached B, so A only unicasts keepalive PING to B. B must accept that
     * PING as discovery, otherwise the pair is stuck (A online, B searching). */
    ic_session_t a, b;
    ic_session_init(&a, 0xAAAAu, "A");
    ic_session_init(&b, 0xBBBBu, "B");

    /* B broadcasts HELLO, A hears it and becomes online. */
    ic_decoded_t hello_b = make_frame(IC_T_HELLO, 1, 0xBBBBu, "B");
    assert(ic_session_on_frame(&a, &hello_b, B, 100) == IC_T_HELLO);
    assert(ic_session_peer_online(&a, 100));

    /* B never saw any HELLO from A: it is still searching. */
    assert(!ic_session_peer_online(&b, 100));

    /* A's keepalive PING (unicast, carries nickname) reaches B. */
    ic_decoded_t ping_a = make_frame(IC_T_PING, 7, 0xAAAAu, "A");
    assert(ic_session_on_frame(&b, &ping_a, A, 200) == IC_T_PING);
    assert(b.peer.seen && b.peer.device_id == 0xAAAAu);
    assert(!memcmp(b.peer.addr, A, IC_PEER_ID_LEN));
    assert(!strcmp(b.peer.nickname, "A"));
    assert(ic_session_peer_online(&b, 200));

    /* Payload frames from a stranger still cannot open a pairing slot. */
    ic_session_t c;
    ic_session_init(&c, 0xCCCCu, "C");
    ic_decoded_t txt = make_frame(IC_T_TEXT, 1, 0xDDDDu, "hi");
    assert(ic_session_on_frame(&c, &txt, A, 100) == 0);
    assert(!c.peer.seen);
    ic_decoded_t pcm = make_frame(IC_T_PCM, 2, 0xDDDDu, NULL);
    assert(ic_session_on_frame(&c, &pcm, A, 100) == 0);
    assert(!c.peer.seen);
}

static void test_pairing_is_locked_while_peer_online(void) {
    ic_session_t s;
    ic_addr_t C = {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF};
    ic_session_init(&s, 0xAAAAu, "A");
    ic_decoded_t hello = make_frame(IC_T_HELLO, 5, 0xBBBBu, "B");
    assert(ic_session_on_frame(&s, &hello, A, 100) == IC_T_HELLO);

    /* A third device's HELLO / PING cannot hijack a live pairing. */
    ic_decoded_t intruder = make_frame(IC_T_HELLO, 1, 0xCCCCu, "C");
    assert(ic_session_on_frame(&s, &intruder, C, 200) == 0);
    assert(s.peer.device_id == 0xBBBBu);
    assert(!memcmp(s.peer.addr, A, IC_PEER_ID_LEN));
    assert(!strcmp(s.peer.nickname, "B"));
    ic_decoded_t ping_c = make_frame(IC_T_PING, 2, 0xCCCCu, "C");
    assert(ic_session_on_frame(&s, &ping_c, C, 300) == 0);
    assert(s.peer.device_id == 0xBBBBu);

    /* After the paired peer times out, another device may pair. */
    uint32_t late = 100 + IC_PEER_TIMEOUT_MS + 50;
    assert(ic_session_on_frame(&s, &intruder, C, late) == IC_T_HELLO);
    assert(s.peer.device_id == 0xCCCCu);
    assert(!memcmp(s.peer.addr, C, IC_PEER_ID_LEN));
}

static void test_build_sequence(void) {
    ic_session_t s;
    ic_session_init(&s, 0xAAAAu, "A");
    uint8_t buf[IC_FRAME_MAX];
    size_t n1 = ic_session_build(&s, IC_T_PING, NULL, 0, buf, sizeof buf);
    ic_decoded_t d;
    assert(n1 > 0 && ic_frame_decode(buf, n1, &d) && d.seq == 0);
    size_t n2 = ic_session_build(&s, IC_T_PING, NULL, 0, buf, sizeof buf);
    assert(ic_frame_decode(buf, n2, &d) && d.seq == 1);
}

int main(void) {
    test_discovery_and_pairing();
    test_replay_and_address_tracking();
    test_turn_driven_by_frames();
    test_tick_emits_hello_then_peer_lost();
    test_ping_from_unknown_pairs();
    test_pairing_is_locked_while_peer_online();
    test_build_sequence();
    puts("Intercom session: pairing/replay/turn/timers/build/ping-heal passed");
    return 0;
}
