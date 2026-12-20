# 对讲（Walkie-Talkie）玩法 — ESP-NOW 点对点

基于 `arraylee/ai-passport-xiaozhi-custom` fork（`jp9522/ai-passport-xiaozhi-custom`）新增的**首页原地对讲模式**（不跳转页面）。分支：`feature/lan-intercom`。

## 它是什么

两台 AI Passport 设备之间，用 **ESP-NOW**（乐鑫 2.4 GHz 私有协议）做**半双工点对点对讲**——**不需要路由器、不需要配网、不经过云端、不需要电脑或服务器**。像真对讲机：在首页点击「对讲」进入对讲模式即可自动发现对方，同一时刻只有一方说话，按住 OK 说话，松开即发送并开始接收。

- **首页三个入口**：对话 / 对讲 / 菜单（上下键切换焦点，按 OK 激活）。首页选中「对讲」按 OK 即进入 1:1 对讲模式，**不跳转页面**——直接在同一首页切换为对讲布局（标题、状态行、形象与 4 行历史文字面板）。原「形象」入口在设置菜单 →「形象」。
- **入口（联网后）**：小智设置菜单 →「局域网对讲」。
- **入口（无需联网）**：未配网欢迎页（"hi，我是FoloToy的小智"）、配网门户页、网络错误/重连页上**长按 ↑（上键）**直接进入对讲；不需要路由器、不需要先配 Wi-Fi、不需要小智云端在线。
- **退出**：对讲模式下**长按 ↑（上键）**；或在三个入口中短按 OK 选「对话」（退出回对话）/「菜单」（退出并打开设置）。
- **完全离网**：语音 PCM 与同步文字都在两台设备间直传，不经过任何网络设备，也不上传公网。
- **固定 1:1**：配对锁定为单个对端；对端在线期间其它设备的 HELLO/PING 不会抢占配对槽，仅在对端超时（6 秒）后才允许重新配对。

> 注：v2 起传输层从 UDP 局域网广播改为 ESP-NOW。旧版的「网络异常」根因是进入对讲页时小智退出流程把 Wi-Fi 一起 deinit 了；新版由对讲层在小智完全释放后独占 Wi-Fi（仅 STA 模式、不连 AP），彻底消除该冲突。

## 交互

| 按键 | 行为 |
| --- | --- |
| OK 按住 ≥250 ms | 申请发言令牌 → 获得后采集麦克风并实时发送（状态行显示"正在讲话 · 松开OK发送"） |
| OK 松开（发言中） | 结束发言、发出释放令牌，状态行转"正在播放对方语音…" |
| OK 短按 | 激活当前焦点入口：对话（退出）/ 对讲（保持）/ 菜单（退出并打开设置） |
| ↑ / ↓ | 在 对话 / 对讲 / 菜单 三个入口间移动焦点 |
| ↑ 长按 | 退出对讲，恢复小智对话 |

说明：对讲模式下 OK 按住由播放 worker 以 250 ms 阈值判定为 PTT，**长按 OK 不再退出**（避免按住说话久了被误判为退出）。快捷短语功能已移除；状态提示常驻在形象上方（如"在线待机 · 按住OK说话""寻找对端…"）。

对方说话时，语音从本机扬声器实时播放，文字同步显示在历史列表。两台设备**进入对讲模式后通过广播 HELLO 自动互相发现**并记住对方（固定 1:1 配对）；对端掉线超过 6 秒视为离线，重新回到搜索态。配对按 MAC 自动完成，无需配置、无需同一路由器。

## 最近 4 条语音

首页对讲模式维护一个 4 项的环形缓冲（`ic_history_t`），每条记录：方向（我/对方）、对端 ID、时间戳、时长、同步文字。容量与屏幕 4 行一一对应，**一屏全部显示，无需滚动**。

**重要取舍**：设备无 PSRAM，无法缓存多段 16 kHz PCM，因此"最近语音"保存的是**文字 + 元数据**用于回看，不保存原始音频片段。当前 fork 未接入语音识别（ASR），所以**纯语音说话的条目文字为空**，只显示方向、时间与时长（`我 03:12 · 语音 3秒`）；只有网络层收到的文字消息才显示真实文字（`对方 03:12 · 你好`）。如需"语音转文字"，需另接 ASR（云端或轻量本地模型）；如需音频回放，可接入 `audio` 分区（512 KB）用 ADPCM 压缩落盘——两者本次均未实现。

历史为纯内存结构，每次进入对讲清零，重启设备不保留。

## 技术实现

### 分层

- **协议层** `components/core/services/{include/services,src}/intercom_proto.*`
  纯逻辑：帧编解码（magic/version/type/seq/device_id/payload/CRC16）、防重放、半双工令牌状态机、4 项历史环形缓冲、UTF-8 安全截断。无 ESP-IDF 依赖。
- **会话层** `components/core/services/{include/services,src}/intercom_session.*`
  纯逻辑：设备发现（广播 HELLO）、1:1 配对、心跳超时、令牌超时、帧调度。地址用 6 字节 MAC 表示，收发通过回调注入。
- **网络适配** `components/app/src/intercom_net.c`
  ESP32 平台层：**ESP-NOW** 收发（广播 MAC 发现、单播 MAC 通信）、Wi-Fi 独占生命周期（STA 模式不连 AP）、FreeRTOS 任务、麦克风采集与扬声器播放、RX 环形缓冲（回调不阻塞）。
- **界面状态** `components/ui/presentation/src/ui_intercom.c`
  纯对讲显示状态（连接态、对端昵称、4 行历史、临时提示），不创建独立页面；控件由 `ui_xiaozhi.c` 的 `render_intercom()` 画在首页同一 `X.root` 上。
- **总装** `components/app/src/app.c`
  **非阻塞启动**：`intercom_open()` 立即切到首页对讲布局并停小智；播放 worker 每轮调用 `intercom_tick()`，待 `xiaozhi_stopped()`（音频/Wi-Fi 释放）后独占音频并启动 ESP-NOW（4 秒超时显示错误并在 3 秒后自动退出）。按键走正常 `app_plays_button` 路径：`app_plays.c` 在对讲模式下把 OK 按住 ≥250 ms 映射为 PTT，短按仍激活三入口焦点（对话/对讲/菜单），长按 ↑ 退出。退出时释放网络/音频/Wi-Fi 并重启小智。

### 半双工令牌

任何时刻只有一个发送方，避免回声与冲突：

```
IDLE --本地按下--> REQUESTING --收到 GRANT--> TALKING --松开--> IDLE
IDLE --对端 REQ--> LISTENING --对端 RELEASE--> IDLE
REQUESTING 收到对端 REQ -> 双方各退让到 IDLE（同时按下的冲突消解）
LISTENING 时本地按下 -> BUSY；对端释放后重新进入 REQUESTING
```

### 帧格式（承载于 ESP-NOW）

小端序，`magic=0x4943 'IC'`，`version=1`：

```
[0..1] magic  [2] version  [3] type  [4..5] seq  [6..9] device_id
[10..11] payload_len  [12 .. 12+N) payload  [12+N .. 13+N) CRC16
```

类型：HELLO / HELLO_ACK / PTT_REQ / PTT_GRANT / PTT_RELEASE / PCM / TEXT / PING / PONG / BYE。语音为 16 kHz / 16 bit / 单声道，**每帧 110 采样 = 220 字节**——加 12 字节头 + 2 字节 CRC = 234 字节，控制在 **ESP-NOW 单包 250 字节上限**内，C3 上不做分片重组。CRC16/CCITT-FALSE，seq 每设备自增、防重放。

**地址用 6 字节 MAC**：广播 HELLO 发往 `FF:FF:FF:FF:FF:FF`，发现后改为按对端 MAC 单播（lazy add peer）。`device_id` 由 STA MAC 后三字节派生（`mac[3..5] + 0x5A`），两台不同设备天然不同；自己的广播回环会被忽略。

**通道**：ESP-NOW 依附 Wi-Fi 射频但不关联 AP、不获取 IP、不走 TCP/IP 栈。对讲期间 Wi-Fi 由对讲层独占（STA 模式仅启动驱动），退出时 deinit 交还小智。对讲启动时**显式固定 2.4 GHz 信道 1**（peer 用 `channel=0` 即"跟随当前信道"），所以两台设备即使此前配网锁到不同信道，进对讲也会自动对齐到信道 1。
为什么必须防自动重连：Wi-Fi 驱动初始化时会把 NVS 里残留的 STA 配网档案读回内存，`esp_wifi_start()` 就会自动去连那个路由器（比如配网时的 K_K），把射频拉到 AP 所在的信道（如 11），此时 ESP-NOW peer（信道 1/当前信道）发送会报 `ESP_ERR_ESPNOW_CHAN` 而静默丢帧。对讲层因此在 init 后把 API 存储切到 RAM（不写 NVS、不破坏小智保存的配网）、启动前清空内存中的 STA 配置，并在任务里每 500 ms 巡检一次：若意外关联了 AP 就主动断开、若信道漂移就拉回信道 1。
**单向可见的自愈**：若 A 听到了 B 的广播 HELLO 显示"在线待机"，而 B 从未收到 A 的 HELLO（B 一直"寻找对端"），A 进入在线态后就不再广播 HELLO、只发单播 PING——A 不会再被 B 发现，形成永久不对称。修复：在线态的 PING 携带本机昵称，接收方允许**未知对端发来的 PING** 也建立配对（PCM/TEXT/令牌帧仍不能开槽），发现不对称后 ≤4 s 自动补齐；发送失败（`esp_now_send` 返回非 OK）会限频打日志以便定位。
**BLE 让位（ESP_ERR_NO_MEM 257）**：小智退出时会 `resume_radio` 重新初始化 NimBLE 与 BT 控制器，占走大量 DMA 能力内存；紧随其后的 `esp_wifi_init()` 因此 `wifi:malloc buffer fail` 返回 `ESP_ERR_NO_MEM`（实测 76.1 s：heap 27696 / largest 19456 时失败），对讲页直接报"启动失败/网络异常"。修复：`app_plays_radio_hold(true)` 让 `resume_radio` 在对讲期间跳过 BLE 恢复，并在进入对讲前显式 `platform_ble_voice_pause()`；对讲退出后再放开 hold，由小智生命周期恢复 BLE。`ic_net` 每 5 s 输出一行心跳 `状态: 信道=… 连AP=… 在线=… tx=… rx=… drop=… err=…`，用于从串口直接定位"停留在搜索中"的原因。

### 音频占用

进入对讲时通过 `s_audio_owner` 互斥量独占音频（与小智语音互斥），配置为 16 kHz/16 bit/单声道，并**解除小智清理时留下的输出静音**（否则对方语音自动播放无声）。退出时释放音频锁，随后 `app_plays_reopen_xiaozhi()` 刷新已打开的首页并重启小智 worker。对讲期间 `idle_check_cb` 抑制深睡。

## 验证状态

```text
Build:        PASS — build/trae_card.bin（2,953,072 字节，app 分区剩余 6%；仅写 0x10000 保留 NVS）
Host tests:   PASS — CTest UI 28/28、app_plays_input 1/1；新增“首页原地对讲”回归（原地布局/状态/4 行历史/三入口按键/退出恢复）
Font check:   PASS — 新增汉字（讲/占/寻/找）由 GB2312 fallback 字库覆盖（lv_font_cn_16）
Device tests: 待验收 — 构建时未检测到 USB 串口设备，尚未刷写双机实测
```

主机测试覆盖正反两面：帧的 CRC/长度/版本/魔数损坏拒绝、重放与回绕序号、半双工令牌的冲突/取消/超时/掉线、配对的"仅发现帧可建立对端"、4 项环形缓冲的包裹与越界、UTF-8 截断不切断多字节字符。（UTF-8 截断曾有一个真实 bug，正是被这组测试抓出并修正。）

### 未验证 / 风险

- **真机双机对讲未验收**：ESP-NOW 发现时延、音频质量、回声、扬声器音量、按键手感都需要两台设备实测（本轮构建时未连接设备）。
- **信道**：对讲固定 2.4 GHz 信道 1，两台自动对齐；若周边信道 1 干扰严重，后续可做成可配置。
- **无鉴权**：ESP-NOW 广播范围内任何设备都能发帧。适合家庭/实验室，不适合不可信环境。
- **距离**：ESP-NOW 视环境约数十米，墙体衰减明显。
- **OTA**：这是 fork 上的自定义固件，后续恢复官方版本需走原仓库 installer 的刷机流程。

## 构建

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

烧录前需确认目标设备、端口与数据影响；本项目约定未经用户确认不烧录。
