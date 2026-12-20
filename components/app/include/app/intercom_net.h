// components/app/include/app/intercom_net.h
// ESP32 platform adapter for the walkie-talkie. Owns ESP-NOW and a single
// task that drives discovery, half-duplex PTT, PCM streaming and synchronized
// text, entirely device-to-device over 2.4 GHz (no router / AP / Internet).
// Wi-Fi is initialized in STA mode (no association) and released on exit.
#pragma once
#include "hal/hal_audio.h"
#include "services/intercom_proto.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IC_NET_IDLE = 0,
    IC_NET_SEARCHING,   /* no peer yet, broadcasting HELLO */
    IC_NET_CONNECTED,   /* peer online, idle */
    IC_NET_TALKING,     /* we hold the token, capturing mic */
    IC_NET_LISTENING,   /* peer holds token, playing PCM */
    IC_NET_ERROR,       /* ESP-NOW not ready / audio unavailable */
} ic_net_state_t;

typedef struct {
    hal_audio_t *audio;
    uint32_t self_id;
    const char *nickname;
    /* Called on the intercom task when a voice message completes, with its
     * transcript and duration, so the UI can append to the 15-item history. */
    void (*on_message)(void *ctx, ic_direction_t dir, const char *text,
                       uint16_t duration_ms, bool peer_online);
    /* Called on state transitions (any thread; UI must defer to LVGL). */
    void (*on_state)(void *ctx, ic_net_state_t state);
    void *ctx;
} intercom_net_config_t;

/* Bring up ESP-NOW (Wi-Fi STA, no association) and start the task. Caller
 * must ensure XiaoZhi has fully released Wi-Fi first. Returns true if the
 * task was created. Idempotent while running. */
bool intercom_net_start(const intercom_net_config_t *config);
/* Stop the task, deinit ESP-NOW and release Wi-Fi. Nonblocking; the task
 * finishes within one loop iteration (<=50 ms). */
void intercom_net_stop(void);
bool intercom_net_running(void);
ic_net_state_t intercom_net_state(void);
/* Copy the current peer nickname into buf (NUL-terminated). True if a peer
 * has been discovered. Safe to call from the on_state callback. */
bool intercom_net_peer_nickname(char *buf, size_t cap);
/* Local PTT gesture from the UI. down=true begins a request, false releases. */
void intercom_net_ptt(bool down);
/* Send a synchronized quick phrase while connected. UTF-8, <=IC_TEXT_MAX. */
void intercom_net_send_text(const char *text);

#ifdef __cplusplus
}
#endif
