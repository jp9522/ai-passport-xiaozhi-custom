// components/app/src/intercom_net.c
// ESP-NOW transport for the walkie-talkie: device-to-device over 2.4 GHz,
// no router, no AP, no Internet. Wi-Fi is owned exclusively while the
// intercom page is active and released on exit.
#include "app/intercom_net.h"
#include "services/intercom_session.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "ic_net";

/* Single fixed channel for the whole fleet: both units must sit on the same
 * 2.4 GHz channel even if one of them was provisioned onto a different AP. */
#define IC_WIFI_CHANNEL 1

static const uint8_t IC_BCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

/* Inbound frames are copied in the ESP-NOW RX callback (which must stay
 * short) into a small ring, then drained by the intercom task. */
#define RX_RING_LEN 16
typedef struct {
    uint8_t  data[IC_FRAME_MAX];
    uint16_t len;
    uint8_t  src[6];
} rx_item_t;

typedef struct {
    intercom_net_config_t cfg;
    ic_session_t session;
    TaskHandle_t task;
    volatile bool run;
    volatile bool ptt_down;
    ic_net_state_t state;
    volatile bool now_ready;      /* ESP-NOW initialized + Wi-Fi started */
    volatile bool wifi_inited;    /* we called esp_wifi_init */
    volatile bool wifi_started;   /* we called esp_wifi_start */
    char   cur_text[IC_TEXT_MAX];
    uint16_t cur_frames;
    uint32_t cur_start_ms;
    uint8_t  tx_buf[IC_FRAME_MAX];
    int16_t  pcm[IC_PCM_FRAME_SAMPLES];
    /* RX ring (single producer = RX callback, single consumer = task) */
    rx_item_t rx[RX_RING_LEN];
    volatile unsigned rx_head;
    volatile unsigned rx_tail;
    uint32_t rx_overflow;
    uint32_t tx_errors;          /* esp_now_send / add_peer failures */
    uint32_t last_chan_chk_ms;   /* channel watchdog pacing */
    uint32_t last_stat_ms;       /* periodic status log pacing */
    bool     peer_online;        /* for online/offline transition logs */
} ic_net_t;

static ic_net_t S;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void set_state(ic_net_t *n, ic_net_state_t st) {
    if (n->state == st) return;
    n->state = st;
    if (n->cfg.on_state) n->cfg.on_state(n->cfg.ctx, st);
}

/* ---- Wi-Fi / ESP-NOW lifecycle ---------------------------------------
 * The intercom owns Wi-Fi while active. We bring up ONLY the driver in STA
 * mode (no AP association, no IP needed) because ESP-NOW rides on the
 * Wi-Fi radio. This must happen after XiaoZhi has fully released Wi-Fi.
 *
 * Important: the driver's NVS may still hold the station profile that the
 * XiaoZhi portal / a legacy firmware wrote. esp_wifi_init() loads it and
 * esp_wifi_start() would auto-join that AP, dragging the radio onto the
 * AP's channel. ESP-NOW peers pinned to channel 1 then fail to send
 * (ESP_ERR_ESPNOW_CHAN) and the two units go silent. So we switch the API
 * storage to RAM (never touch the user's saved profile), clear the in-RAM
 * STA config before starting, and keep the channel pinned. */
static bool wifi_now_up(ic_net_t *n) {
    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t e = esp_wifi_init(&icfg);
    if (e != ESP_OK && e != ESP_ERR_WIFI_INIT_STATE) {
        ESP_LOGE(TAG, "esp_wifi_init 失败: %d", e);
        return false;
    }
    n->wifi_inited = true;
    e = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (e != ESP_OK) ESP_LOGW(TAG, "set_storage(RAM) 失败: %d", e);
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e != ESP_OK) { ESP_LOGE(TAG, "set_mode 失败: %d", e); return false; }
    /* Drop whatever STA profile init() restored from NVS: no auto-connect. */
    wifi_config_t empty_sta;
    memset(&empty_sta, 0, sizeof empty_sta);
    e = esp_wifi_set_config(WIFI_IF_STA, &empty_sta);
    if (e != ESP_OK) ESP_LOGW(TAG, "清空 STA 配置失败: %d", e);
    e = esp_wifi_start();
    if (e != ESP_OK && e != ESP_ERR_WIFI_STATE) {
        ESP_LOGE(TAG, "esp_wifi_start 失败: %d", e);
        return false;
    }
    n->wifi_started = true;
    (void)esp_wifi_set_ps(WIFI_PS_NONE);   /* no modem sleep: steady RX */

    /* Pin a fixed channel so both devices converge even if they were
     * previously provisioned onto different AP channels. */
    e = esp_wifi_set_channel(IC_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
    if (e != ESP_OK) ESP_LOGW(TAG, "set_channel 失败: %d（尝试继续）", e);
    uint8_t prim = 0;
    wifi_second_chan_t sec = WIFI_SECOND_CHAN_NONE;
    if (esp_wifi_get_channel(&prim, &sec) == ESP_OK && prim != IC_WIFI_CHANNEL) {
        ESP_LOGW(TAG, "信道回读=%u（期望 %d）", prim, IC_WIFI_CHANNEL);
    }

    e = esp_now_init();
    if (e != ESP_OK && e != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGE(TAG, "esp_now_init 失败: %d", e);
        return false;
    }
    /* ESP-NOW requires the broadcast MAC in the peer table before we can
     * send discovery HELLO frames. channel=0 means "current channel", which
     * we have pinned to IC_WIFI_CHANNEL. */
    esp_now_peer_info_t bpeer;
    memset(&bpeer, 0, sizeof bpeer);
    memcpy(bpeer.peer_addr, IC_BCAST_MAC, 6);
    bpeer.channel = 0;
    bpeer.ifidx = ESP_IF_WIFI_STA;
    bpeer.encrypt = false;
    if (!esp_now_is_peer_exist(IC_BCAST_MAC)) {
        e = esp_now_add_peer(&bpeer);
        if (e != ESP_OK && e != ESP_ERR_ESPNOW_EXIST) {
            ESP_LOGE(TAG, "添加广播 peer 失败: %d", e);
            return false;
        }
    }
    n->now_ready = true;
    ESP_LOGI(TAG, "Wi-Fi/ESP-NOW 就绪（STA 未连 AP，信道 %u）", (unsigned)IC_WIFI_CHANNEL);
    return true;
}

static void wifi_now_down(ic_net_t *n) {
    if (n->now_ready) {
        esp_now_deinit();
        n->now_ready = false;
    }
    if (n->wifi_started) {
        esp_wifi_stop();
        n->wifi_started = false;
    }
    if (n->wifi_inited) {
        esp_wifi_deinit();
        n->wifi_inited = false;
    }
    ESP_LOGI(TAG, "Wi-Fi/ESP-NOW 已释放");
}

/* ---- ESP-NOW RX ------------------------------------------------------ */
static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    ic_net_t *n = &S;
    if (!n->run || !info || !data || len <= 0) return;
    unsigned next = (n->rx_head + 1u) % RX_RING_LEN;
    if (next == n->rx_tail) { n->rx_overflow++; return; }  /* full: drop */
    rx_item_t *it = &n->rx[n->rx_head];
    size_t copy = (size_t)len < sizeof it->data ? (size_t)len : sizeof it->data;
    memcpy(it->data, data, copy);
    it->len = (uint16_t)copy;
    memcpy(it->src, info->src_addr, 6);
    n->rx_head = next;
}

/* ---- Emit ------------------------------------------------------------ */
/* dst=NULL -> broadcast; otherwise unicast to the 6-byte MAC. */
static void emit(void *ctx, uint8_t type, const uint8_t *payload,
                 size_t len, const ic_addr_t *dst) {
    ic_net_t *n = (ic_net_t *)ctx;
    size_t frame_len = ic_session_build(&n->session, type, payload, len,
                                        n->tx_buf, sizeof n->tx_buf);
    if (!frame_len || !n->now_ready) return;
    const uint8_t *mac = dst ? (const uint8_t *)dst : IC_BCAST_MAC;

    /* Lazy peer registration: ESP-NOW requires the destination in its peer
     * table before unicast. Broadcast needs no peer entry. channel=0 tracks
     * the current (pinned) home channel. */
    if (dst) {
        esp_now_peer_info_t peer;
        memset(&peer, 0, sizeof peer);
        memcpy(peer.peer_addr, mac, 6);
        peer.channel = 0;
        peer.ifidx = ESP_IF_WIFI_STA;
        peer.encrypt = false;
        if (!esp_now_is_peer_exist(mac)) {
            esp_err_t pe = esp_now_add_peer(&peer);
            if (pe != ESP_OK && pe != ESP_ERR_ESPNOW_EXIST) {
                if (n->tx_errors++ == 0 || (n->tx_errors % 100u) == 0)
                    ESP_LOGW(TAG, "添加对端 peer 失败: 0x%x（累计 %u）", pe,
                             (unsigned)n->tx_errors);
                return;
            }
        }
    }
    esp_err_t e = esp_now_send(mac, n->tx_buf, frame_len);
    if (e == ESP_OK) { ++n->session.frames_tx; return; }
    /* Never fail silently: ESP_ERR_ESPNOW_CHAN here means the radio left the
     * pinned channel, which is exactly the "sees the peer, peer never sees
     * us" failure mode. */
    if (n->tx_errors++ == 0 || (n->tx_errors % 100u) == 0)
        ESP_LOGW(TAG, "esp_now_send 失败: 0x%x type=%u（累计 %u）", e,
                 (unsigned)type, (unsigned)n->tx_errors);
}

/* Keep the radio on IC_WIFI_CHANNEL for the lifetime of the session. If the
 * station unexpectedly latched onto an AP (or the channel drifted), drop the
 * association and pull the channel back. */
static void pin_wifi_channel(ic_net_t *n, uint32_t t) {
    if ((uint32_t)(t - n->last_chan_chk_ms) < 500u) return;
    n->last_chan_chk_ms = t;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        ESP_LOGW(TAG, "对讲期间意外连入 AP %s，主动断开", (const char *)ap.ssid);
        esp_wifi_disconnect();
    }
    uint8_t prim = 0;
    wifi_second_chan_t sec = WIFI_SECOND_CHAN_NONE;
    if (esp_wifi_get_channel(&prim, &sec) == ESP_OK && prim != IC_WIFI_CHANNEL) {
        ESP_LOGW(TAG, "信道漂移到 %u，拉回 %d", prim, IC_WIFI_CHANNEL);
        esp_wifi_set_channel(IC_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
    }
}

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
        pin_wifi_channel(n, t);
        /* 1) Drain inbound frames from the RX ring. */
        bool got_any = false;
        while (n->rx_tail != n->rx_head) {
            rx_item_t *it = &n->rx[n->rx_tail];
            uint8_t pkt[IC_FRAME_MAX];
            uint16_t plen = it->len;
            uint8_t src[6];
            memcpy(pkt, it->data, plen);
            memcpy(src, it->src, 6);
            n->rx_tail = (n->rx_tail + 1u) % RX_RING_LEN;
            got_any = true;

            ic_decoded_t f;
            if (!ic_frame_decode(pkt, plen, &f)) { ++n->session.frames_dropped; continue; }
            ic_addr_t addr;
            memcpy(addr, src, IC_PEER_ID_LEN);
            uint8_t type = ic_session_on_frame(&n->session, &f, addr, t);

            /* Token handshake: a talk request only grants us the listening
             * side; the requester cannot start capturing until it receives
             * PTT_GRANT. Reply immediately (idempotent: re-sent REQ while
             * listening re-acks, so a lost GRANT just recovers). */
            if (type == IC_T_PTT_REQ && ic_turn_is_listening(&n->session.turn)) {
                send_turn(n, IC_T_PTT_GRANT);
                ESP_LOGI(TAG, "收到对端通话请求，回复 GRANT");
            } else if (type == IC_T_PTT_GRANT || type == IC_T_PTT_RELEASE) {
                ESP_LOGI(TAG, "收到 %s", type == IC_T_PTT_GRANT ? "GRANT" : "RELEASE");
            }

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
            vTaskDelay(pdMS_TO_TICKS(got_any ? 2 : 15));
        }

        /* 5) Reflect state to UI. ESP-NOW readiness gates everything. */
        bool online = ic_session_peer_online(&n->session, now_ms());
        if (online != n->peer_online) {
            n->peer_online = online;
            if (online)
                ESP_LOGI(TAG, "对端上线 id=%08x rx=%u tx=%u",
                         (unsigned)n->session.peer.device_id,
                         (unsigned)n->session.frames_rx,
                         (unsigned)n->session.frames_tx);
            else
                ESP_LOGI(TAG, "对端离线 tx=%u rx=%u drop=%u",
                         (unsigned)n->session.frames_tx,
                         (unsigned)n->session.frames_rx,
                         (unsigned)n->session.frames_dropped);
        }
        /* Low-rate heartbeat so a silent "searching" screen can still be
         * diagnosed from serial: channel, radio state and frame counters. */
        if ((uint32_t)(t - n->last_stat_ms) >= 5000u) {
            n->last_stat_ms = t;
            uint8_t prim = 0;
            wifi_second_chan_t sec = WIFI_SECOND_CHAN_NONE;
            (void)esp_wifi_get_channel(&prim, &sec);
            wifi_ap_record_t ap;
            bool ap_joined = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
            ESP_LOGI(TAG, "状态: 信道=%u 连AP=%d 在线=%d tx=%u rx=%u drop=%u err=%u",
                     (unsigned)prim, ap_joined ? 1 : 0, online ? 1 : 0,
                     (unsigned)n->session.frames_tx, (unsigned)n->session.frames_rx,
                     (unsigned)n->session.frames_dropped, (unsigned)n->tx_errors);
        }
        ic_net_state_t st;
        if (!n->now_ready)                                   st = IC_NET_ERROR;
        else if (ic_turn_is_talking(&n->session.turn))       st = IC_NET_TALKING;
        else if (ic_turn_is_listening(&n->session.turn))     st = IC_NET_LISTENING;
        else if (online)                                     st = IC_NET_CONNECTED;
        else st = IC_NET_SEARCHING;
        set_state(n, st);
    }

    wifi_now_down(n);
    n->task = NULL;
    ESP_LOGI(TAG, "对讲任务退出 tx=%u rx=%u drop=%u ovf=%u",
             n->session.frames_tx, n->session.frames_rx,
             n->session.frames_dropped, n->rx_overflow);
    vTaskDelete(NULL);
}

/* Bring up Wi-Fi/ESP-NOW, then start the worker. Called from the plays
 * worker AFTER XiaoZhi is confirmed stopped (Wi-Fi fully released). */
bool intercom_net_start(const intercom_net_config_t *config) {
    if (!config || !config->audio || intercom_net_running()) return false;
    memset(&S, 0, sizeof S);
    S.cfg = *config;
    S.state = IC_NET_IDLE;
    ic_session_init(&S.session, config->self_id, config->nickname);

    if (!wifi_now_up(&S)) { wifi_now_down(&S); return false; }
    if (esp_now_register_recv_cb(on_recv) != ESP_OK) {
        ESP_LOGE(TAG, "注册接收回调失败");
        wifi_now_down(&S);
        return false;
    }

    S.run = true;
    if (xTaskCreate(intercom_task, "intercom", 6144, &S, 5, &S.task) != pdPASS) {
        ESP_LOGE(TAG, "任务创建失败");
        S.run = false;
        wifi_now_down(&S);
        return false;
    }
    return true;
}

void intercom_net_stop(void) {
    if (!S.run) return;
    S.run = false;
    S.ptt_down = false;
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

void intercom_net_ptt(bool down) { S.ptt_down = down; }
void intercom_net_send_text(const char *text) {
    if (!text || !intercom_net_running()) return;
    size_t len = strlen(text);
    if (!len || len > IC_TEXT_MAX) return;
    emit(&S, IC_T_TEXT, (const uint8_t *)text, len,
         ic_session_peer_online(&S.session, now_ms()) ? &S.session.peer.addr : NULL);
}
