# 局域网对讲（Walkie-Talkie）玩法

基于 `arraylee/ai-passport-xiaozhi-custom` fork（`jp9522/ai-passport-xiaozhi-custom`）新增的**独立对讲页面**。分支：`feature/lan-intercom`。

## 它是什么

两台同局域网的 AI Passport 设备之间，做**半双工本地对讲**——不经过云端、不需要电脑、不需要额外服务器。像对讲机：同一时刻只有一方说话，按住 OK 说话，松开即发送并开始接收。

- **入口**：小智设置菜单 →「局域网对讲」。
- **退出**：对讲页**长按 ↑（上键）**返回小智对话。
- **数据全部在局域网内**，语音 PCM 与同步文字都不上传公网。

## 交互

| 按键 | 行为 |
| --- | --- |
| OK 按住 | 申请发言令牌 → 获得后采集麦克风并实时发送（屏幕显示"讲话中"） |
| OK 松开 | 结束发言、发出释放令牌，屏幕转"收听中" |
| ↑ 长按 | 退出对讲，恢复小智对话 |

说明：OK 键只对 PTT 生效，**长按 OK 不再退出**（避免按住说话久了被误判为退出）。快捷短语功能已移除，页面底部常驻"按住 OK 说话 · 长按 ↑ 退出"提示。

对方说话时，语音从本机扬声器实时播放，文字同步显示在历史列表。两台设备**第一次开机互相发现**后会记住对方（固定 1:1 配对）；对端掉线超过 6 秒视为离线，重新回到搜索态。

## 最近 4 条语音

对讲页维护一个 4 项的环形缓冲（`ic_history_t`），每条记录：方向（我/对方）、对端 ID、时间戳、时长、同步文字。容量与屏幕 4 行一一对应，**一屏全部显示，无需滚动**。

**重要取舍**：设备无 PSRAM，无法缓存多段 16 kHz PCM，因此"最近语音"保存的是**文字 + 元数据**用于回看，不保存原始音频片段。当前 fork 未接入语音识别（ASR），所以**纯语音说话的条目文字为空**，只显示方向与时长（`我 › （3s）`）；只有网络层收到的文字消息才有真实文字。如需"语音转文字"，需另接 ASR（云端或轻量本地模型）；如需音频回放，可接入 `audio` 分区（512 KB）用 ADPCM 压缩落盘——两者本次均未实现。

历史为纯内存结构，每次进入对讲清零，重启设备不保留。

## 技术实现

### 分层

- **协议层** `components/core/services/{include/services,src}/intercom_proto.*`
  纯逻辑：UDP 帧编解码（magic/version/type/seq/device_id/payload/CRC16）、防重放、半双工令牌状态机、4 项历史环形缓冲、UTF-8 安全截断。无 ESP-IDF 依赖。
- **会话层** `components/core/services/{include/services,src}/intercom_session.*`
  纯逻辑：设备发现（广播 HELLO）、1:1 配对、心跳超时、令牌超时、帧调度。地址用 4 字节 IPv4 表示，收发通过回调注入。
- **网络适配** `components/app/src/intercom_net.c`
  ESP32 平台层：lwIP UDP socket（端口 8766）、广播/单播、FreeRTOS 任务、麦克风采集与扬声器播放。
- **页面** `components/ui/presentation/src/ui_intercom.c`
  LVGL 独立页面，复用主题字体与配色。
- **总装** `components/app/src/app.c`
  对讲覆盖层：进入时停小智、独占音频、起网络任务；退出时释放资源并重启小智。按键在 `on_btn_raw` 最前面被对讲拦截（PTT 需要 PRESS/RELEASE/LONG 原始事件）。

### 半双工令牌

任何时刻只有一个发送方，避免回声与冲突：

```
IDLE --本地按下--> REQUESTING --收到 GRANT--> TALKING --松开--> IDLE
IDLE --对端 REQ--> LISTENING --对端 RELEASE--> IDLE
REQUESTING 收到对端 REQ -> 双方各退让到 IDLE（同时按下的冲突消解）
LISTENING 时本地按下 -> BUSY；对端释放后重新进入 REQUESTING
```

### UDP 帧

小端序，`magic=0x4943 'IC'`，`version=1`：

```
[0..1] magic  [2] version  [3] type  [4..5] seq  [6..9] device_id
[10..11] payload_len  [12 .. 12+N) payload  [12+N .. 13+N) CRC16
```

类型：HELLO / HELLO_ACK / PTT_REQ / PTT_GRANT / PTT_RELEASE / PCM / TEXT / PING / PONG / BYE。语音为 16 kHz / 16 bit / 单声道，20 ms 一帧（320 采样 = 640 字节）。CRC16/CCITT-FALSE，seq 每设备自增、防重放。

`device_id` 由 STA MAC 后三字节派生（`mac[3..5] + 0x5A`），两台不同设备天然不同；自己的广播回环会被忽略。

### 音频占用

进入对讲时通过 `s_audio_owner` 互斥量独占音频（与小智语音互斥），配置为 16 kHz/16 bit/单声道。退出时恢复输出 mute 状态并释放，随后 `app_plays_reopen_xiaozhi()` 重新发布小智页面并重启其 worker。对讲期间 `idle_check_cb` 抑制深睡。

## 验证状态

```text
Build:        PASS — 合并固件 build/trae_card-full.bin（8 MB，从 0x0 刷写）
Host tests:   PASS — 新增 intercom_proto / intercom_session 测试（含 4 项环形缓冲边界）
Font check:   PASS — 新增汉字全部在 GB2312 字库内
Device tests: PARTIAL — 1 台已刷写、开机日志正常；双机对讲未验收
```

主机测试覆盖正反两面：帧的 CRC/长度/版本/魔数损坏拒绝、重放与回绕序号、半双工令牌的冲突/取消/超时/掉线、配对的"仅发现帧可建立对端"、4 项环形缓冲的包裹与越界、UTF-8 截断不切断多字节字符。（UTF-8 截断曾有一个真实 bug，正是被这组测试抓出并修正。）

### 未验证 / 风险

- **真机双机对讲未验收**：发现时延、音频质量、回声、扬声器音量、按键手感都需要两台设备实测。
- **广播可达性**：部分路由器开启 AP 隔离会阻断设备间 UDP；此时需关闭隔离或改用组播，本次未处理。
- **Wi-Fi 依赖**：进入对讲要求 STA 已连接；未连接时网络任务显示"网络异常"，可返回。
- **无鉴权**：局域网内任何知道端口 8766 的设备都能发帧。适合家庭/实验室，不适合不可信网络。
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
