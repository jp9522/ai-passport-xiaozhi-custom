#pragma once
#include "hal/hal_audio.h"
#include "hal/hal_button.h"
#include "hal/hal_identity.h"
#include "xz_installer_status.h"
#include <stdbool.h>

typedef struct {
    hal_audio_t *audio;
    hal_identity_t *identity;
    // Called only by the play worker, outside the LVGL lock.
    bool (*acquire_audio)(void *user);
    void (*release_audio)(void *user);
    unsigned (*get_volume)(void *user);
    bool (*set_volume)(void *user, unsigned volume);
    unsigned (*get_brightness)(void *user);
    bool (*set_brightness)(void *user, unsigned brightness);
    bool (*preview_brightness)(void *user, unsigned brightness);
    unsigned (*get_sleep_minutes)(void *user);
    bool (*set_sleep_minutes)(void *user, unsigned minutes);
    void (*game_result)(uint32_t total, uint32_t best, uint32_t rounds, void *user);
    // Called under the LVGL lock when returning to the profile.
    void (*exit)(void *user);
    // Called under LVGL after the voice screen exists, before networking starts.
    void (*voice_opened)(void *user);
    // Dedicated XiaoZhi firmware keeps completed diagnostics on its own page.
    bool voice_home;
    // Explicit user recovery from a non-recoverable device error, outside LVGL.
    void (*restart_device)(void *user);
    // Read-only probe performed when opening the mobile installer guide.
    xz_installer_status_t (*installer_status)(void *user);
    void *user;
    // The Wi-Fi form calls this on a scan or submission before starting I/O.
    bool (*portal_activity)(void);
    // User selected "Intercom" from the home page or the XiaoZhi settings
    // menu. Called from the plays worker (outside the LVGL lock); the app layer
    // switches the home page in place to intercom mode and starts ESP-NOW.
    void (*open_intercom)(void *user);
    // True while the home page is in 1:1 intercom mode (owned by the app layer).
    bool (*intercom_active)(void *user);
    // Push-to-talk while intercom mode is active; called from the plays worker.
    void (*intercom_ptt)(void *user, bool down);
    // Progress intercom startup (XiaoZhi released Wi-Fi/audio) and timeouts.
    // Called on every plays-worker iteration.
    void (*intercom_tick)(void *user);
    // Leave intercom mode and restore XiaoZhi chat (stops ESP-NOW, releases
    // audio, resumes BLE and restarts the voice worker).
    void (*close_intercom)(void *user);
} app_plays_config_t;

bool app_plays_init(const app_plays_config_t *config);
bool app_plays_open(int best); // LVGL context/lock required; does no IO.
bool app_plays_open_xiaozhi(int best); // Same lock contract; queues normal startup.
bool app_plays_reopen_xiaozhi(void);   // Re-publish XiaoZhi page after an overlay returns.
/* Independent overlays (intercom) that own the radio (Wi-Fi/ESP-NOW) hold
 * BLE parked: XiaoZhi's exit path would otherwise resume NimBLE, whose
 * controller/DMA pools leave esp_wifi_init short of DMA-capable memory.
 * hold=false hands BLE back to the normal XiaoZhi lifecycle (the next
 * XiaoZhi stop restores it, or the overlay resumes it explicitly). */
void app_plays_radio_hold(bool hold);
bool app_plays_active(void);
bool app_plays_clicker_active(void);
bool app_plays_voice_busy(void);
// Local serial fixture: normal UI/worker startup, bounded to45seconds, then
// stop and return to the edition's home. Reject other plays, active voice,
// sleep and duplicates. voice_home keeps the XiaoZhi page without auto-listening.
bool app_plays_voice_check(void);
// Forward the complete raw gesture (including PRESS). Follow-up events from a
// press that started outside the current play page are deliberately consumed.
void app_plays_button(int index, hal_btn_event_t event);
// BLE callback only records an event; the worker owns QR navigation.
void app_plays_config_connected(void);
// Nonblocking flush handshake used before deep sleep; repeated calls are safe.
bool app_plays_prepare_sleep(void);
bool app_plays_commit_sleep(void);
void app_plays_cancel_sleep(void);
