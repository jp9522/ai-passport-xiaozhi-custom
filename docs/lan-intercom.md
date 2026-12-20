# LAN Walkie-Talkie Play

An independent walkie-talkie page added to the `arraylee/ai-passport-xiaozhi-custom` fork (`jp9522/ai-passport-xiaozhi-custom`). Branch: `feature/lan-intercom`.

## What it is

Two AI Passport devices on the same LAN talk to each other in **half-duplex** mode — no cloud, no PC, no extra server. Like a walkie-talkie: only one side speaks at a time. Hold OK to talk, release to send and start receiving.

- **Entry**: XiaoZhi settings menu -> "Walkie-Talkie".
- **Exit**: long-press UP on the intercom page to return to the XiaoZhi conversation.
- **All data stays on the LAN**; voice PCM and synchronized text are never uploaded.

## Controls

| Key | Action |
| --- | --- |
| OK hold | Request the talk token, then capture and stream the microphone (shows "Talking") |
| OK release | End the turn, send the release token, switch to "Listening" |
| UP long | Leave the intercom and return to XiaoZhi |

OK is PTT-only: long-pressing OK no longer leaves the page, so holding it while talking cannot trigger an accidental exit. Quick phrases have been removed; the page shows a persistent "Hold OK to talk  ·  Long-press UP to exit" hint at the bottom.

While the peer speaks, its audio plays on the local speaker and its text appears in the history. The two devices discover each other on first use and pair 1:1; a peer silent for more than 6 seconds is considered offline and the page returns to searching.

## Recent 4 voice items

The page keeps a 4-entry ring buffer (`ic_history_t`). Each record holds direction (me/peer), peer ID, timestamp, duration and synchronized text. Capacity matches the four on-screen rows, so the whole list fits on one screen with no scrolling.

**Trade-off**: the device has no PSRAM, so buffered 16 kHz PCM cannot stay in RAM. "Recent voice" therefore keeps **text plus metadata** for browsing, not raw audio clips. This fork has no speech recognition (ASR), so entries from pure voice turns have **empty text** and show only direction and duration (`Me › (3s)`); only text messages received from the network carry real text. Adding speech-to-text would require an ASR engine (cloud or lightweight local model); audio playback would require ADPCM clips in the `audio` partition (512 KB). Neither is implemented here.

History lives in RAM only: it is cleared on each entry into the intercom and is not preserved across reboots.

## Implementation

### Layers

- **Protocol** `components/core/services/{include/services,src}/intercom_proto.*`
  Pure logic: UDP frame encode/decode (magic/version/type/seq/device_id/payload/CRC16), anti-replay, half-duplex token state machine, 4-entry history ring, UTF-8-safe truncation. No ESP-IDF dependency.
- **Session** `components/core/services/{include/services,src}/intercom_session.*`
  Pure logic: discovery (broadcast HELLO), 1:1 pairing, heartbeat timeout, grant timeout, frame dispatch. Addresses are opaque 4-byte IPv4; transport is injected via callbacks.
- **Net adapter** `components/app/src/intercom_net.c`
  ESP32 platform layer: lwIP UDP socket (port 8766), broadcast/unicast, a FreeRTOS task, mic capture and speaker playback.
- **Page** `components/ui/presentation/src/ui_intercom.c`
  An LVGL page reusing the shared theme fonts and colors.
- **Assembly** `components/app/src/app.c`
  Intercom overlay: on entry it stops XiaoZhi, takes exclusive audio and starts the net task; on exit it releases everything and restarts XiaoZhi. Keys are intercepted at the top of `on_btn_raw` because PTT needs raw PRESS/RELEASE/LONG events.

### Half-duplex token

Exactly one sender at a time, avoiding echo and collisions:

```
IDLE --local press--> REQUESTING --grant--> TALKING --release--> IDLE
IDLE --peer REQ--> LISTENING --peer RELEASE--> IDLE
REQUESTING + peer REQ -> both back off to IDLE (simultaneous-press resolution)
LISTENING + local press -> BUSY; re-request after peer releases
```

### UDP frame

Little-endian, `magic=0x4943 'IC'`, `version=1`:

```
[0..1] magic  [2] version  [3] type  [4..5] seq  [6..9] device_id
[10..11] payload_len  [12 .. 12+N) payload  [12+N .. 13+N) CRC16
```

Types: HELLO / HELLO_ACK / PTT_REQ / PTT_GRANT / PTT_RELEASE / PCM / TEXT / PING / PONG / BYE. Voice is 16 kHz / 16-bit / mono, 20 ms per frame (320 samples = 640 bytes). CRC16/CCITT-FALSE; seq increments per device for anti-replay.

`device_id` derives from the last three STA MAC bytes plus `0x5A`; two devices differ naturally, and our own broadcast echo is ignored.

### Audio ownership

On entry the intercom takes the `s_audio_owner` mutex (mutually exclusive with XiaoZhi voice) and configures 16 kHz/16-bit/mono. On exit it restores output mute state, releases the mutex, and `app_plays_reopen_xiaozhi()` re-publishes the XiaoZhi page and restarts its worker. Deep sleep is suppressed while the intercom owns the screen.

## Verification status

```text
Build:        PASS — merged image build/trae_card-full.bin (8 MB, flash from 0x0)
Host tests:   PASS — new intercom_proto / intercom_session tests (4-entry ring bounds)
Font check:   PASS — all new Chinese characters are in the GB2312 font
Device tests: PARTIAL — 1 device flashed, startup log clean; two-device acceptance pending
```

Host tests cover both positive and negative paths: rejection of corrupt CRC/length/version/magic, replay and sequence wrap, token conflict/cancel/timeout/peer-loss, pairing that accepts only discovery frames, ring-buffer wrap and out-of-range guards, and UTF-8 truncation that never splits a multi-byte character. (A real UTF-8 truncation bug was found and fixed by these tests.)

### Unverified / risks

- **No two-device acceptance**: discovery latency, audio quality, echo, speaker volume and key feel all need two physical devices.
- **Broadcast reachability**: some routers enable AP isolation, which blocks inter-device UDP; disable isolation or switch to multicast (not handled here).
- **Wi-Fi required**: entering the intercom requires an STA connection; otherwise the net task shows an error state that can be dismissed.
- **No authentication**: any LAN device that knows port 8766 can send frames. Fine for home/lab, not for untrusted networks.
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
