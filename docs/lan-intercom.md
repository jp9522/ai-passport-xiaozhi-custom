# Walkie-Talkie Play — ESP-NOW peer-to-peer

An independent walkie-talkie page added to the `arraylee/ai-passport-xiaozhi-custom` fork (`jp9522/ai-passport-xiaozhi-custom`). Branch: `feature/lan-intercom`.

## What it is

Two AI Passport devices talk to each other in **half-duplex** mode over **ESP-NOW** (Espressif's 2.4 GHz private protocol) — **no router, no provisioning, no cloud, no PC, no server**. Like a real walkie-talkie: open the intercom page and the devices discover each other automatically. Only one side speaks at a time. Hold OK to talk, release to send and start receiving.

- **Entry (XiaoZhi chat page)**: the middle bottom button "Intercom" (previously "Style") — select it with Up/Down and press OK to open the 1:1 intercom directly. The avatar picker moved to the XiaoZhi settings menu -> "Style".
- **Entry (networked)**: XiaoZhi settings menu -> "Walkie-Talkie". Also long-press UP on the welcome/setup/error pages (network-free entry, see below).
- **Exit**: long-press UP on the intercom page to return to the XiaoZhi conversation.
- **Fully off-network**: voice PCM and synchronized text travel directly between the two devices, through no network equipment and never to the Internet.

> Note: since v2 the transport changed from LAN UDP broadcast to ESP-NOW. The old "network error" root cause was that entering the intercom page triggered XiaoZhi's exit flow, which deinitialized Wi-Fi; the new version lets the intercom own Wi-Fi exclusively after XiaoZhi fully releases it (STA mode, no AP association), removing that conflict entirely.

## Controls

| Key | Action |
| --- | --- |
| OK hold | Request the talk token, then capture and stream the microphone (shows "Talking") |
| OK release | End the turn, send the release token, switch to "Listening" |
| UP long | Leave the intercom and return to XiaoZhi |

OK is PTT-only: long-pressing OK no longer leaves the page, so holding it while talking cannot trigger an accidental exit. Quick phrases have been removed; the page shows a persistent "Hold OK to talk  ·  Long-press UP to exit" hint at the bottom.

While the peer speaks, its audio plays on the local speaker and its text appears in the history. The two devices discover each other via broadcast HELLO when the intercom page opens and pair 1:1 by MAC; a peer silent for more than 6 seconds is considered offline and the page returns to searching. Pairing is automatic — no configuration and no shared router required.

## Recent 4 voice items

The page keeps a 4-entry ring buffer (`ic_history_t`). Each record holds direction (me/peer), peer ID, timestamp, duration and synchronized text. Capacity matches the four on-screen rows, so the whole list fits on one screen with no scrolling.

**Trade-off**: the device has no PSRAM, so buffered 16 kHz PCM cannot stay in RAM. "Recent voice" therefore keeps **text plus metadata** for browsing, not raw audio clips. This fork has no speech recognition (ASR), so entries from pure voice turns have **empty text** and show only direction and duration (`Me › (3s)`); only text messages received from the network carry real text. Adding speech-to-text would require an ASR engine (cloud or lightweight local model); audio playback would require ADPCM clips in the `audio` partition (512 KB). Neither is implemented here.

History lives in RAM only: it is cleared on each entry into the intercom and is not preserved across reboots.

## Implementation

### Layers

- **Protocol** `components/core/services/{include/services,src}/intercom_proto.*`
  Pure logic: frame encode/decode (magic/version/type/seq/device_id/payload/CRC16), anti-replay, half-duplex token state machine, 4-entry history ring, UTF-8-safe truncation. No ESP-IDF dependency.
- **Session** `components/core/services/{include/services,src}/intercom_session.*`
  Pure logic: discovery (broadcast HELLO), 1:1 pairing, heartbeat timeout, grant timeout, frame dispatch. Addresses are opaque 6-byte MACs; transport is injected via callbacks.
- **Net adapter** `components/app/src/intercom_net.c`
  ESP32 platform layer: **ESP-NOW** transport (broadcast-MAC discovery, unicast-MAC data), exclusive Wi-Fi lifecycle (STA mode, no AP association), a FreeRTOS task, mic capture and speaker playback, and an RX ring so the callback never blocks.
- **Page** `components/ui/presentation/src/ui_intercom.c`
  An LVGL page reusing the shared theme fonts and colors.
- **Assembly** `components/app/src/app.c`
  Intercom overlay: on entry it stops XiaoZhi, waits for `xiaozhi_stopped()` (Wi-Fi released), then takes exclusive audio and starts ESP-NOW; on exit it releases network/Wi-Fi and restarts XiaoZhi. Keys are intercepted at the top of `on_btn_raw` because PTT needs raw PRESS/RELEASE/LONG events.

### Half-duplex token

Exactly one sender at a time, avoiding echo and collisions:

```
IDLE --local press--> REQUESTING --grant--> TALKING --release--> IDLE
IDLE --peer REQ--> LISTENING --peer RELEASE--> IDLE
REQUESTING + peer REQ -> both back off to IDLE (simultaneous-press resolution)
LISTENING + local press -> BUSY; re-request after peer releases
```

### Frame format (carried over ESP-NOW)

Little-endian, `magic=0x4943 'IC'`, `version=1`:

```
[0..1] magic  [2] version  [3] type  [4..5] seq  [6..9] device_id
[10..11] payload_len  [12 .. 12+N) payload  [12+N .. 13+N) CRC16
```

Types: HELLO / HELLO_ACK / PTT_REQ / PTT_GRANT / PTT_RELEASE / PCM / TEXT / PING / PONG / BYE. Voice is 16 kHz / 16-bit / mono, **110 samples = 220 bytes per frame** — plus a 12-byte header and 2-byte CRC = 234 bytes, under the **250-byte ESP-NOW single-packet limit**, so no fragmentation/reassembly is done on the C3. CRC16/CCITT-FALSE; seq increments per device for anti-replay.

**Addresses are 6-byte MACs**: broadcast HELLO goes to `FF:FF:FF:FF:FF:FF`, then unicast to the peer MAC after discovery (lazy peer add). `device_id` derives from the last three STA MAC bytes plus `0x5A`; two devices differ naturally, and our own broadcast echo is ignored.

**Channel**: ESP-NOW rides the Wi-Fi radio but does not associate an AP, acquire an IP, or use the TCP/IP stack. While active, the intercom owns Wi-Fi exclusively (STA mode, driver only); on exit it deinitializes and hands it back to XiaoZhi. The intercom **pins 2.4 GHz channel 1** at startup (peers use `channel=0`, i.e. "follow the current channel"), so the two devices converge on channel 1 even if they were previously provisioned onto different AP channels.
Why auto-connect must be blocked: `esp_wifi_init()` restores whatever STA profile still sits in the driver's NVS, and `esp_wifi_start()` would auto-join that AP and drag the radio onto the AP's channel (e.g. 11); ESP-NOW peers pinned to channel 1 then fail with `ESP_ERR_ESPNOW_CHAN` and frames are dropped silently. The intercom therefore switches API storage to RAM after init (never touching NVS or XiaoZhi's saved profile), clears the in-RAM STA config before start, and runs a 500 ms watchdog that disconnects any unexpected AP association and pulls the channel back to 1.
**One-sided-visibility self-heal**: if A hears B's broadcast HELLO and shows "online", while B never received A's HELLO (B stays on "searching"), A stops broadcasting HELLO once online and only unicasts PING — so B could never discover A. Fix: the online PING carries the sender's nickname, and a receiver accepts a PING from an unknown device as discovery (PCM/TEXT/turn frames still cannot open a pairing slot), so an asymmetric pair heals within ~4 s. Failed `esp_now_send` calls (e.g. `ESP_ERR_ESPNOW_CHAN`) are logged at a throttled rate instead of being dropped silently.
**BLE parking (`ESP_ERR_NO_MEM` 257)**: when XiaoZhi stops it calls `resume_radio` and re-initializes NimBLE plus the BT controller, which takes the DMA-capable RAM that `esp_wifi_init()` needs right afterwards (`wifi:malloc buffer fail` → `ESP_ERR_NO_MEM`, measured with heap 27696 / largest block 19456). `app_plays_radio_hold(true)` makes `resume_radio` skip BLE restore while the intercom owns the radio, `platform_ble_voice_pause()` is called explicitly before entering, and the hold is released on exit so the normal XiaoZhi lifecycle restores BLE. `ic_net` also prints a 5 s heartbeat (`状态: 信道=… 连AP=… 在线=… tx=… rx=… drop=… err=…`) so a stuck "searching" screen can be diagnosed from serial.
**Network-free entry**: besides XiaoZhi's settings menu, the intercom opens by long-pressing UP on the unprovisioned welcome page, the Wi-Fi setup portal page, or network error/reconnect pages — no router, no provisioning, no cloud session required.

### Audio ownership

On entry the intercom takes the `s_audio_owner` mutex (mutually exclusive with XiaoZhi voice) and configures 16 kHz/16-bit/mono. On exit it restores output mute state, releases the mutex, and `app_plays_reopen_xiaozhi()` re-publishes the XiaoZhi page and restarts its worker. Deep sleep is suppressed while the intercom owns the screen.

## Verification status

```text
Build:        PASS — merged image build/trae_card-full.bin (8 MB, flash from 0x0)
Host tests:   PASS — intercom_proto / intercom_session tests (4-entry ring bounds, 6-byte MAC)
Font check:   PASS — all new Chinese characters are in the GB2312 font
Device tests: pending — flash both devices, then accept ESP-NOW discovery / PTT / audio
```

Host tests cover both positive and negative paths: rejection of corrupt CRC/length/version/magic, replay and sequence wrap, token conflict/cancel/timeout/peer-loss, pairing that accepts only discovery frames, ring-buffer wrap and out-of-range guards, and UTF-8 truncation that never splits a multi-byte character. (A real UTF-8 truncation bug was found and fixed by these tests.)

### Unverified / risks

- **No two-device acceptance**: ESP-NOW discovery latency, audio quality, echo, speaker volume and key feel all need two physical devices.
- **Channel**: the intercom pins 2.4 GHz channel 1, so both devices align automatically; if channel 1 is congested, this can be made configurable later.
- **No authentication**: any device in ESP-NOW range can send frames. Fine for home/lab, not for untrusted environments.
- **Range**: roughly tens of meters line-of-sight; walls attenuate significantly.
- **OTA**: this is a custom fork build; restoring the official firmware later requires the upstream installer flow.

## Build

```bash
source ~/esp/esp-idf-v5.5.3/export.sh
export IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn
idf.py build
python -m esptool --chip esp32c3 merge_bin -o build/trae_card-full.bin \
  --flash_mode dio --flash_freq 80m --flash_size 8MB \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0x10000 build/trae_card.bin \
  0x3fa000 build/imgava.bin 0x500000 build/petart.bin \
  0x600000 build/companion/companion.bin
```

Confirm the target device, port and data impact before flashing; project convention requires explicit user confirmation first.
