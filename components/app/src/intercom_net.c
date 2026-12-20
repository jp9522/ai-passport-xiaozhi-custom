// components/app/src/intercom_net.c
#include "app/intercom_net.h"
#include "services/intercom_session.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include <errno.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "ic_net";

typedef struct {
    intercom_net_config_t cfg;
    ic_session_t session;
    int sock;
    TaskHandle_t task;
    volatile bool run;
    volatile bool ptt_down;
    ic_net_state_t state;
    /* current utterance assembly */
    char   cur_text[IC_TEXT_MAX];
    uint16_t cur_frames;
    uint32_t cur_start_ms;
    uint8_t  tx_buf[IC_FRAME_MAX];
    int16_t  pcm[IC_PCM_FRAME_SAMPLES];
} ic_net_t;

static ic_net_t S;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void set_state(ic_net_t *n, ic_net_state_t st) {
    if (n->state == st) return;
    n->state = st;
    if (n->cfg.on_state) n->cfg.on_state(n->cfg.ctx, st);
}

static void fill_addr(ic_addr_t out, const struct sockaddr_in *in) {
    const uint8_t *b = (const uint8_t *)&in->sin_addr.s_addr;
    out[0] = b[0]; out[1] = b[1]; out[2] = b[2]; out[3] = b[3];
}

/* Emit callback: serialize and send. dst=NULL means subnet broadcast. */
static void emit(void *ctx, uint8_t type, const uint8_t *payload,
                 size_t len, const ic_addr_t *dst) {
    ic_net_t *n = (ic_net_t *)ctx;
    size_t frame_len = ic_session_build(&n->session, type, payload, len,
                                        n->tx_buf, sizeof n->tx_buf);
    if (!frame_len) return;
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(IC_SESSION_PORT);
    if (dst) {
        to.sin_addr.s_addr = (uint32_t)dst[0] | ((uint32_t)dst[1] << 8) |
                             ((uint32_t)dst[2] << 16) | ((uint32_t)dst[3] << 24);
    } else {
        to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    }
    (void)sendto(n->sock, n->tx_buf, frame_len, 0,
                 (struct sockaddr *)&to, sizeof to);
    ++n->session.frames_tx;
}

/* Send a turn-control frame to the current peer (no-op if none). */
static void send_turn(ic_net_t *n, uint8_t type) {
    if (!ic_session_peer_online(&n->session, now_ms())) return;
    emit(n, type, NULL, 0, &n->session.peer.addr);
}

static void finish_utterance(ic_net_t *n, ic_direction_t dir) {
    if (!n->cfg.on_message) return;
    uint16_t dur = (uint16_t)((now_ms() - n->cur_start_ms) & 0xFFFFu);
    n->cfg.on_message(n->cfg.ctx, dir, n->cur_text, dur,
                      ic_session_peer_online(&n->session, now_ms()));
    n->cur_text[0] = '\0';
    n->cur_frames = 0;
}

static void intercom_task(void *arg) {
    ic_net_t *n = (ic_net_t *)arg;
    ESP_LOGI(TAG, "对讲任务启动 id=%08x", n->session.self_id);

    while (n->run) {
        uint32_t t = now_ms();
        /* 1) Drain inbound datagrams. */
        bool got_any = false;
        for (int i = 0; i < 16; ++i) {
            uint8_t pkt[IC_FRAME_MAX];
            struct sockaddr_in from;
            socklen_t flen = sizeof from;
            int r = recvfrom(n->sock, pkt, sizeof pkt, MSG_DONTWAIT,
                             (struct sockaddr *)&from, &flen);
            if (r <= 0) break;
            got_any = true;
            ic_decoded_t f;
            if (!ic_frame_decode(pkt, (size_t)r, &f)) { ++n->session.frames_dropped; continue; }
            ic_addr_t addr;
            fill_addr(addr, &from);
            uint8_t type = ic_session_on_frame(&n->session, &f, addr, t);

            if (type == IC_T_PCM && ic_turn_is_listening(&n->session.turn)) {
                size_t usable = f.payload_len - (f.payload_len % 2u);
                if (usable && n->cfg.audio) {
                    size_t written = 0;
                    (void)hal_audio_write(n->cfg.audio, f.payload, usable, &written);
                    ++n->cur_frames;
                    if (n->cur_text[0] == '\0') n->cur_start_ms = t;
                }
            } else if (type == IC_T_TEXT) {
                char tmp[IC_TEXT_MAX];
                size_t len = f.payload_len < sizeof tmp - 1 ? f.payload_len : sizeof tmp - 1;
                memcpy(tmp, f.payload, len); tmp[len] = '\0';
                ic_text_copy(n->cur_text, sizeof n->cur_text, tmp);
                n->cur_start_ms = t;
                if (!n->cur_frames) n->cur_frames = 1; /* text-only message */
            } else if (type == IC_T_PTT_RELEASE) {
                if (n->cur_frames) { finish_utterance(n, IC_DIR_IN); }
            }
        }

        /* 2) Apply local PTT gesture to the turn state machine. */
        if (n->ptt_down) {
            ic_turn_state_t before = n->session.turn.state;
            if (before == IC_TURN_IDLE) {
                ic_turn_on_event(&n->session.turn, IC_TURN_EV_PTT_DOWN, t);
                send_turn(n, IC_T_PTT_REQ);
            } else if (before == IC_TURN_LISTENING) {
                ic_turn_on_event(&n->session.turn, IC_TURN_EV_PTT_DOWN, t);
                send_turn(n, IC_T_PTT_REQ); /* BUSY: wait for peer release */
            }
        } else {
            if (n->session.turn.state == IC_TURN_TALKING ||
                n->session.turn.state == IC_TURN_REQUESTING) {
                bool talking = ic_turn_is_talking(&n->session.turn);
                ic_turn_on_event(&n->session.turn, IC_TURN_EV_PTT_UP, t);
                if (talking) finish_utterance(n, IC_DIR_OUT);
                send_turn(n, IC_T_PTT_RELEASE);
            } else if (n->session.turn.state == IC_TURN_BUSY) {
                ic_turn_on_event(&n->session.turn, IC_TURN_EV_PTT_UP, t);
            }
        }

        /* 3) Capture + send PCM while we own the token. */
        if (ic_turn_is_talking(&n->session.turn) && n->cfg.audio) {
            size_t got = 0;
            int e = hal_audio_read(n->cfg.audio, n->pcm, sizeof n->pcm, &got);
            if (e == 0 && got == sizeof n->pcm) {
                emit(n, IC_T_PCM, (const uint8_t *)n->pcm, got,
                     &n->session.peer.addr);
                if (n->cur_text[0] == '\0') n->cur_start_ms = t;
                ++n->cur_frames;
            } else if (e != 0) {
                ESP_LOGW(TAG, "麦克风读取失败 e=%d", e);
            }
            vTaskDelay(pdMS_TO_TICKS(1)); /* ~frame-paced, yield to network */
        } else {
            /* 4) Periodic maintenance: HELLO / keepalive / timers. */
            ic_session_tick(&n->session, t, emit, n);
            vTaskDelay(pdMS_TO_TICKS(got_any ? 5 : 20));
        }

        /* 5) Reflect state to UI. Wi-Fi down overrides everything. */
        ic_net_state_t st;
        if (esp_wifi_sta_get_ap_info(NULL) != ESP_OK) {
            st = IC_NET_ERROR;
        } else if (ic_turn_is_talking(&n->session.turn))        st = IC_NET_TALKING;
        else if (ic_turn_is_listening(&n->session.turn)) st = IC_NET_LISTENING;
        else if (ic_session_peer_online(&n->session, now_ms())) st = IC_NET_CONNECTED;
        else st = IC_NET_SEARCHING;
        set_state(n, st);
    }

    close(n->sock);
    n->sock = -1;
    n->task = NULL;
    ESP_LOGI(TAG, "对讲任务退出 tx=%u rx=%u drop=%u",
             n->session.frames_tx, n->session.frames_rx, n->session.frames_dropped);
    vTaskDelete(NULL);
}

bool intercom_net_start(const intercom_net_config_t *config) {
    if (!config || !config->audio || intercom_net_running()) return false;
    memset(&S, 0, sizeof S);
    S.cfg = *config;
    S.sock = -1;
    S.state = IC_NET_IDLE;
    ic_session_init(&S.session, config->self_id, config->nickname);

    S.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (S.sock < 0) { ESP_LOGE(TAG, "socket 失败"); return false; }
    int broadcast = 1;
    (void)setsockopt(S.sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof broadcast);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(IC_SESSION_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(S.sock, (struct sockaddr *)&addr, sizeof addr) != 0) {
        ESP_LOGE(TAG, "bind 失败 errno=%d", errno);
        close(S.sock); S.sock = -1; return false;
    }
    struct timeval tv = { .tv_sec = 0, .tv_usec = 0 };
    (void)setsockopt(S.sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    S.run = true;
    if (xTaskCreate(intercom_task, "intercom", 6144, &S, 5, &S.task) != pdPASS) {
        ESP_LOGE(TAG, "任务创建失败");
        S.run = false;
        close(S.sock); S.sock = -1;
        return false;
    }
    return true;
}

void intercom_net_stop(void) {
    if (!S.run) return;
    S.run = false;
    S.ptt_down = false;
    /* Wait (bounded) for the task to close the socket and clear S.task, so the
     * caller can safely release the audio mutex right after this returns. */
    for (int i = 0; i < 100 && S.task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

bool intercom_net_running(void) { return S.run && S.task != NULL; }
ic_net_state_t intercom_net_state(void) { return S.state; }
bool intercom_net_peer_nickname(char *buf, size_t cap) {
    if (!buf || cap == 0) return false;
    if (!S.session.peer.seen) { buf[0] = '\0'; return false; }
    ic_text_copy(buf, cap, S.session.peer.nickname);
    return true;
}

void intercom_net_ptt(bool down) {
    S.ptt_down = down;
}
void intercom_net_send_text(const char *text) {
    if (!text || !intercom_net_running()) return;
    size_t len = strlen(text);
    if (!len || len > IC_TEXT_MAX) return;
    emit(&S, IC_T_TEXT, (const uint8_t *)text, len,
         ic_session_peer_online(&S.session, now_ms()) ? &S.session.peer.addr : NULL);
}
