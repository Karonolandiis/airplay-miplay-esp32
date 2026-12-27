# KABU CAST 双协议固件架构设计（阶段 0）

本文档记录阶段 0 接手核查、公开参考项目源码与许可证审计、统一音频输出架构、协议互斥生命周期、原厂数据隔离与资源预算。硬件安全红线与恢复顺序以 [recovery.md](recovery.md) 为准。

## 1. 目标与边界

- **仅支持两种业务场景**：
  1. 苹果设备（iPhone / iPad / Mac）使用 Apple Music 通过 **AirPlay 2** 播放。
  2. 小米手机（HyperOS）使用安卓版 Apple Music 通过 **小米妙播（MiPlay）** 播放。
- **明确不做**：DLNA、QPlay、Spotify Connect、蓝牙音频、网络电台、USB 声卡、外接屏幕、MQTT 联动。
- **互斥运行**：同一时刻仅运行 AirPlay 2 或小米妙播之一；切换模式时先完整停止旧协议（注销 mDNS、关 socket、删任务、释放 PSRAM/DRAM），再启动新协议。
- **保留能力**：双击实体按键（GPIO6）切换模式、网页界面切换与配置（延续原厂 API 与交互习惯）、RGB 双灯状态指示（GPIO16）、Wi-Fi 配网与断线重连、音量控制/设备名/模式记忆、软件 EQ、以及始终保留原厂 `ota_0` 的 `ota_1` 安全更新机制。

## 2. 现有基线与开发环境核查

- **Git 状态**：`main`（`1156ca1`，标签 `factory-v2.1.0`）固定原厂校验与恢复基线；`develop`（`80d1783`）已完成 ESP-IDF 5.5.0 离线工具链搭建与默认写入拦截。
- **工具链与原厂一致性**：
  - 本地隔离环境位于 `.tools/`：ESP-IDF `5.5.0`、Xtensa GCC `14.2.0`、Python 3.13、CMake/Ninja。
  - 核查 KABU AirPlay 2 原厂固件（v2.1.0）的 `esp_app_desc_t`：项目名 `airplay2-receiver`、版本 `2.1.0`、编译框架恰好为 **ESP-IDF 5.5.0**，与本地构建链完全对齐。
  - `make check`（原厂快照/分区/离线保护回归测试）与 `make build`（最小探针 `kabu_dual.bin`，188,304 / 6,160,384 字节，分区表 SHA-256 与原厂逐字节一致）均已通过。
- **离线组件管理约束**：
  - `Makefile` 显式设置 `IDF_COMPONENT_MANAGER=0` 以确保构建离线可复现。
  - 本地 ESP-IDF 5.5.0 核心未内置 `mdns`、`esp_audio_codec`、`libsodium`、`led_strip`。后续引入外部组件时，须在 `components/` 或独立锁定清单中固定版本号、上游提交与 SHA-256 校验，禁止构建期无约束联网拉取。
  - 仅驱动 2 颗 WS2812 RGB 灯珠时，可直接使用 ESP-IDF 5.5 内置 `esp_driver_rmt` 编写轻量驱动，无需额外引入 `led_strip`。

## 3. 公开参考项目源码、许可证与 IDF 5.5 兼容性审计

| 项目 | 固定参考提交 | 许可证 | 上游目标 IDF | 关键技术价值 | 兼容性与复用策略 |
| --- | --- | --- | --- | --- | --- |
| [rbouteiller/airplay-esp32](https://github.com/rbouteiller/airplay-esp32) | `35be6fcb` (2026-11-12) | **GPL-3.0-or-later + LICENSE-EXCEPTION**（允许链接 Espressif 预编译二进制组件） | IDF >= 6.1（4 个文件切到 `psa/crypto.h`；`cJSON` 外置） | AirPlay 2 全栈（HAP/SRP/FairPlay/RTSP/ALAC+AAC/PTP+NTP）、`audio_engine_v2`（RTP 时间线 + 漂移伺服 + 延迟 `FLUSHBUFFERED`）、梯形 SVF 软件 EQ（`audio_eq.c`，无锁三缓冲 + 32-bit float 通路）、`audio_output_set_source()` 输出解耦 | **AirPlay 2 与核心音频管线主参考**。回迁到 IDF 5.5.0 仅需将 4 处 `psa/crypto.h`（`rtsp_rsa.c`、`hap_pair_verify.c`、`audio_crypto.c`、`ota.c`）改为 IDF 5.5 原生 `mbedtls/*`，并使用 IDF 5.5 内置 `json`（cJSON）。裁剪掉 BT/UAC/S/PDIF/Ethernet/Display/Sendspin/TAS58xx 等无关模块。 |
| [MYHealer/miplay-mini-amp](https://github.com/MYHealer/miplay-mini-amp) | `094ad2f9` (2026-10-14) | **AGPL-3.0**（无 Espressif 二进制例外条款） | **IDF 5.5.4**（原生兼容 5.5.0） | 硬件同为 ESP32-S3 + PCM5102A；独立 `miplay_remote` 组件具备完整 HyperOS 链路：三层发现（mDNS `_mi-connect`/`_lyra-mdns` + **UDP 5355 DNS-SD** + 主动宣告）、TCP 8899 控制与安全认证、空 `mediaInfoEx` NOTIFY 触发元数据和反控、**`wfd_content_SP_protection` + `SetMirrorKey` PES AES-128-CBC 解密**、ADTS AAC-LC 解码、音量双向同步及 PSRAM 任务槽泄漏修复 | **小米妙播协议主参考**（尤其 PES 流解密与 UDP 5355 发现是 HyperOS 兼容关键）。因 AGPL-3.0 与 `esp_audio_codec`（Espressif Modified MIT）及 GPL-3.0 的公开再分发许可存在冲突，须严格区分「个人自用」与「对外发布」（见 §3.1）。 |
| [qianxiao1234/esp32-s3_soundbridge](https://github.com/qianxiao1234/esp32-s3_soundbridge) | `2d8484ba` (2026-12-12) | **MIT**（说明其协议研究参考了 AGPL-3.0 的 `fusionplay-miplay-sdk`） | IDF 6.x（`miplay_crypto.c` 用 `psa/crypto.h`） | 纯 C 精简 `miplay_sdk`、`audio_pipe.c` 双任务环形缓冲与动态位深/采样率重配、以及宝贵的实机排坑结论（手机会后台空连 8899 探测不能算占用；8899 不可设 `SO_RCVTIMEO` 否则半帧错位；严格 ADTS 帧头校验防杂音） | **辅助参考**：吸收其纯 C 架构风格、ADTS 校验与 8899 排坑经验；不直接照搬其 `miplay_sdk`（缺少 UDP 5355 发现与 `SetMirrorKey` PES 解密，难以应对受保护音频流）。 |
| [dora310/airplay-DLNA-esp32](https://github.com/dora310/airplay-DLNA-esp32) | `c9f17e58` (2026-09-21) | **Non-Commercial License**（旧版 `airplay-esp32` 派生） | **IDF 5.5.2**（原生 `mbedtls/*`） | 展示了 `airplay-esp32` 在 IDF 5.5 下的 `mbedtls/*` 调用方式；`software_dsp.c` 自动预衰减（headroom）+ 限幅防削波；`source_manager.c` 锁外执行后端 `stop()` 防死锁；`web_api_v3.c` 健康监测与参数校验 | **仅作设计与 IDF 5.5 移植参考，不直接复制源码**（避免 Non-Commercial 许可污染），不引入 DLNA/MQTT/GitHub OTA。 |

### 3.1 许可证合规说明

- `espressif/esp_audio_codec`（提供预编译 ALAC 与 AAC 解码库）采用 **Espressif Modified MIT**（限定仅用于乐鑫芯片），不满足纯 GPL-3.0/AGPL-3.0 再分发条件。
- `rbouteiller/airplay-esp32` 已通过 `LICENSE-EXCEPTION` 显式豁免链接乐鑫二进制组件；`MYHealer/miplay-mini-amp`（AGPL-3.0）未附带该豁免。
- **决策**：
  1. 个人自用固件（不对外分发二进制）不受公开再分发许可冲突限制；但仓库内禁止混入 `Non-Commercial` 源码。
  2. 为保持后续开源或分发弹性，妙播协议层优先以**干净的纯 C 模块**（`components/kabu_miplay/`）按公开协议规范重新组织实现，并在 `THIRD-PARTY-NOTICES` 中逐项登记所有外部依赖的来源、提交哈希与许可证。若在阶段 4 初期先以 `miplay_remote` 做快速实机验证（验证小米手机 Apple Music 可行性），须在独立实验分支隔离，验证通过后再决定长期维护形态。

## 4. 总体软件架构

采用「**统一音频输出内核 + 互斥协议插件 + 隔离存储与轻量内嵌网页**」分层架构，避免拼接两套完整工程。

```mermaid
flowchart TD
    subgraph UI["交互与控制层 (Core 0)"]
        BTN["实体按键 GPIO6<br/>(双击切模式 / 单击或长按扩展)"]
        LED["RGB 状态灯 GPIO16 x2<br/>(RMT 驱动)"]
        WEB["HTTP 管理页 + REST API<br/>(内嵌 Gzip，兼容原厂路径习惯)"]
        WIFI["Wi-Fi 管理<br/>(STA + Captive Portal AP<br/>WIFI_STORAGE_RAM)"]
    end

    subgraph CORE["系统核心与互斥调度 (Core 0)"]
        MODE["模式管理器 kabu_mode<br/>(严格互斥: AIRPLAY2 ⇄ MIPLAY)"]
        CFG["配置存储 kabu_cfg<br/>(独立 NVS 命名空间 kabu_dual)"]
        MDNS["唯一 mDNS 托管 kabu_mdns<br/>(单实例 init，按模式增删记录)"]
        SAFE["启动自检与安全门禁<br/>(确认 ota_1 / PSRAM / USB / I2S)"]
    end

    subgraph PROTO["互斥协议层 (同一时刻仅其一存活)"]
        AP2["AirPlay 2 引擎<br/>mDNS(_airplay/_raop) + HAP/FairPlay<br/>RTSP + PTP/NTP + ALAC/AAC<br/>RTP Timeline + Drift Servo"]
        MP["小米妙播引擎<br/>mDNS(_mi-connect/_lyra) + UDP 5355<br/>TCP 8899 控制/鉴权/心跳/元数据<br/>RTSP WFD + SetMirrorKey PES 解密<br/>TS→PES→ADTS→AAC + 抖动环"]
    end

    subgraph AUDIO["统一音频输出管线 (Core 1 独占 I2S)"]
        SRC["统一拉流接口 kabu_audio_source_t<br/>(read_pcm / rate / format)"]
        DSP["音频处理链 (32-bit float 内部精度)<br/>声道模式 → 软斜坡静音/切换淡入淡出<br/>→ 梯形 SVF EQ + 自动 Headroom + 限幅<br/>→ 对数平滑软件音量"]
        I2S["I2S STD TX (32-bit 立体声 DMA)<br/>BCLK=8 / LRCK=17 / DOUT=18 / 无 MCLK"]
        DAC["TI PCM5102A DAC"]
    end

    BTN --> MODE
    WEB --> MODE
    WEB --> CFG
    WEB --> DSP
    MODE --> LED
    MODE --> MDNS
    MODE -->|"start / stop (锁外完整释放)"| AP2
    MODE -->|"start / stop (锁外完整释放)"| MP
    AP2 --> SRC
    MP --> SRC
    SRC --> DSP --> I2S --> DAC
```

### 4.1 统一音频输出管线（Core 1 独占）

所有音频来源（测试音、AirPlay 2、小米妙播）全部经由单一输出管线到达 PCM5102A：

1. **统一输入契约（`kabu_audio_source_t`）**：
   - AirPlay 2 通过其 `audio_engine_v2` 的 PTP/NTP 时间线和漂移伺服，按节拍提供解码后的 PCM 帧。
   - 小米妙播通过独立解码任务把 `TS → PES 解密 → ADTS → esp_aac_dec` 解出的 PCM 写入 128–256 KiB PSRAM 环形缓冲，由输出任务平滑拉取（含预缓冲水位与温和欠载淡出，避免直接阻塞 RTSP 收包线程）。
2. **32-bit I²S 输出与高动态范围软件音量**：
   - PCM5102A 原生支持 32-bit 标准 I²S（无 I²C 控制口，无法硬控音量）。
   - 采用 **32-bit I²S 字宽** + 内部 `float32` 处理链，使软件 EQ 与低音量衰减（-60 dB ～ 0 dB 对数曲线）保持 >24-bit 有效分辨率，避免 16-bit 软件衰减带来的底噪和量化粗糙感。
3. **软件 EQ（梯形 SVF + 自动防削波）**：
   - 参考 `airplay-esp32/main/audio/audio_eq.c` 的梯形状态变量滤波器（SVF，低频段舍入噪声远低于 Direct-Form biquad）与无锁三缓冲（Web 线程设计系数，Core 1 实时音频线程零阻塞热切换）。
   - 结合 `software_dsp.c` 的正向增益自动预衰减（headroom）与软限幅器，防止多频段提升在满幅音源下削波。
   - 预先缓存 44.1 kHz 与 48 kHz 两套系数，采样率切换时即时切换并复位滤波器状态。
4. **无爆音采样率切换与启停保护（针对无 MCLK 的 PCM5102A）**：
   - 硬件分析表明 `MCLK = -1`，PCM5102A 依赖 BCLK 内部 PLL 锁相。采样率在 44.1 kHz（AirPlay 常见）与 48 kHz（妙播常见）间切换时，PLL 重锁极易产生爆音。
   - 规定严格切频序列：**音频淡出到零（~10 ms）→ 写入至少 1 组静音 DMA 缓冲 → `i2s_channel_disable()` → `i2s_channel_reconfig_std_clock()` → `i2s_channel_enable()` → 静音稳定窗口 → 音频淡入（~10 ms）**。
   - 开机阶段默认保持静音输出，直至 I²S 初始化稳定且收到有效播放流。

### 4.2 双协议互斥生命周期管理

- **状态机**：`IDLE` / `AIRPLAY2_STARTING` / `AIRPLAY2_ACTIVE` / `AIRPLAY2_STOPPING` / `MIPLAY_STARTING` / `MIPLAY_ACTIVE` / `MIPLAY_STOPPING`。
- **防死锁原则**：模式管理器仅在持锁期间更新目标状态与读取句柄，**所有协议 `stop()` / `start()` 阻塞清理必须在锁外串行执行**（单工作线程顺序处理切换事件，双击防抖 + 切换冷却时间，避免连击导致重入）。
- **完整资源回收校验**：每次 `stop()` 必须确认：
  1. 停止音频源拉流，淡出静音并清空 PCM 环；
  2. 注销该协议专属的 mDNS 服务（`mdns_service_remove`），妙播同时关闭 UDP 5355 与 TCP 8899/RTSP socket；
  3. 等待所有协议子任务退出（PSRAM 栈任务必须走匹配的释放包装，避免任务槽和 PSRAM 栈泄漏）；
  4. 释放协议私有堆内存并打印切换前后内部 SRAM / PSRAM 剩余量，确保反复切换 20+ 次无内存泄漏。
- **mDNS 单实例托管**：由 `kabu_mdns` 在 Wi-Fi 获取 IP 后统一 `mdns_init()` 一次并维护主机名，各协议只通过托管接口增删各自服务记录，避免互相 `mdns_free()`。

### 4.3 原厂存储与网页交互隔离设计

1. **绝不触碰原厂 `storage`（SPIFFS）分区**：
   - 原厂 v2.1.0 在 `/spiffs/` 存放了网页与语音提示，两槽共享该分区。
   - 自研固件的网页前端（HTML/CSS/JS）采用 Gzip 压缩后通过 CMake `EMBED_TXTFILES` 直接内嵌进 `ota_1` 应用镜像（约 40–60 KiB），**全程不挂载、不写入、不格式化 `storage` 分区**。
2. **绝不污染原厂 NVS 配置**：
   - 启用 `esp_wifi_set_storage(WIFI_STORAGE_RAM)`，禁止 `esp_wifi` 改写两槽共享的 `nvs.net80211` 命名空间。
   - 自研固件所有持久化配置（Wi-Fi 凭据、设备名、默认模式、音量、EQ、LED 亮度）统一存入独立 NVS 命名空间 **`kabu_dual`**（初期硬件验证阶段甚至保持纯内存配置，完全不写 NVS）。
3. **延续原厂网页操作习惯**：
   - 参考原厂 v2.1.0 暴露的 REST 路径命名，对齐核心接口：
     - 模式与状态：`/api/device/mode`、`/api/device/name`、`/api/nowplaying`、`/api/stream/status`
     - 音频与 EQ：`/api/audio/volume`、`/api/audio/channel`、`/api/eq`
     - 灯光与网络：`/api/led/brightness`、`/api/wifi/status`、`/api/wifi/scan`、`/api/wifi/config`、`/api/wifi/reconnect`
     - 系统与安全维护：`/api/system/info`（含当前运行槽、芯片内存、PSRAM、复位原因）、`/api/system/memory`、`/api/system/restart`、`/api/ota/status`
   - 阶段 7 才引入网页 OTA，且后端硬编码安全守卫：**绝不允许写 `ota_0`**；仅在确认当前运行槽与原厂槽完好后按安全策略处理（详见开发计划阶段 7）。

## 5. 资源与内存预算（ESP32-S3-WROOM-1-N16R8）

硬件资源上限：Flash `ota_1` = **6,016 KiB**（`0x5E0000` = 6,160,384 B）；内部 SRAM 可用 DRAM ≈ **340 KiB**；Octal PSRAM = **8,192 KiB**。

### 5.1 关键 `sdkconfig.defaults` 策略（后续阶段逐步启用）

- `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`：必须开启，将 Wi-Fi/lwIP 及协议大静态缓冲（如妙播 `256 KiB` 加解密缓冲）放入 Octal PSRAM，防止内部 DRAM `.bss` 溢出。
- `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024` + `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=49152`：小对象与 DMA/同步原语留内部 SRAM，>1 KiB 分配自动落 PSRAM。
- **任务栈铁律**：会触发 NVS/Flash 读写的任务（`main`、`httpd`、`sys_evt`、配置保存）及实时 I²S 输出任务栈**必须留在内部 SRAM**；纯网络/解码任务可使用 PSRAM 栈（开启 `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`），且必须成对释放。
- 网络调优（吸收 `airplay-esp32` 与 `miplay-mini-amp` 实测经验）：`CONFIG_LWIP_MAX_SOCKETS=16`、`CONFIG_LWIP_SO_RCVBUF=y`、`CONFIG_LWIP_UDP_RECVMBOX_SIZE=64`、`CONFIG_LWIP_TCP_WND_DEFAULT=32768`、`CONFIG_LWIP_TCP_RECVMBOX_SIZE=32`。

### 5.2 Flash 占用预算（目标 ≤ 45% `ota_1`）

| 模块 | 估算大小 | 备注 |
| --- | --- | --- |
| ESP-IDF 5.5 基础（Wi-Fi / lwIP / mbedTLS / HTTPD / NVS / I²S / RMT / OTA） | ~950 KiB | 已含 USB Serial/JTAG 控制台 |
| 编解码与加密组件（`esp_audio_codec` ALAC+AAC、`libsodium`、`mdns`） | ~550 KiB | 预编译解码库约占大头 |
| AirPlay 2 协议栈 + `audio_engine_v2` + SVF EQ + 重采样 | ~320 KiB | 裁剪蓝牙/显示/多 DAC |
| 小米妙播协议栈（发现 + 控制 + RTSP + PES 解密） | ~120 KiB | 纯 C/精简实现 |
| 统一 HAL、模式管理与内嵌 Gzip 网页 | ~80 KiB | 不占 SPIFFS |
| **合计估算** | **~2.02 MiB** | 占 `ota_1`（5.875 MiB）约 **34%**，剩余 >3.8 MiB |

### 5.3 内部 SRAM 与 PSRAM 峰值预算（互斥模式）

| 内存区域 | 常驻开销 | AirPlay 2 模式增量 | 小米妙播模式增量 | 峰值占用 / 余量 |
| --- | --- | --- | --- | --- |
| **内部 SRAM** (~340 KiB 可用) | Wi-Fi/lwIP DMA ~95 KiB + I²S 32-bit DMA ~20 KiB + 关键任务栈/EQ 状态 ~65 KiB（合计 ~180 KiB） | RTSP/PTP 控制栈与 socket ~45 KiB | 控制/发现 socket 与栈 ~35 KiB | **~225 KiB / 340 KiB**（目标余量 ≥ 100 KiB，最大连续块 ≥ 48 KiB） |
| **Octal PSRAM** (8,192 KiB) | Wi-Fi/lwIP `.bss` ~120 KiB + EQ 模型与 Web 缓冲 ~48 KiB（合计 ~168 KiB） | RTP Timeline ~768 KiB + 解码与重采样 ~192 KiB + RTSP/HAP ~128 KiB（合计 ~1.09 MiB） | 控制加解密/接收缓冲 ~512 KiB + 3 会话栈 192 KiB + RTSP 栈 48 KiB + TS/PCM 抖动环 256 KiB + AAC 解码 ~64 KiB（合计 ~1.07 MiB） | **~1.26 MiB / 8 MiB**（占用 <16%，余量 >6.7 MiB） |

## 6. 关键技术风险与缓解策略

| 编号 | 风险描述 | 严重度 | 缓解与验证手段 |
| --- | --- | --- | --- |
| **R1** | **安卓版 Apple Music 通过小米妙播投送的兼容性** | **已排雷（实机联调通过）** | 已通过独立局域网妙播探针与小米手机（HyperOS）实测安卓版 Apple Music 订阅曲目：发现、TCP 8899 双向安全认证、RTSP MultiPort、`PLAY`、**75/75 秒真实音乐音频解码（48 kHz / 2ch / AAC-LC ~258.6 kbps，RMS -18.9 ～ -16.2 dBFS，PID `0x1100`）**、双向音量调节、切歌、`SET_MEDIA_INFO` UTF-8 JSON 元数据、每秒 `SET_POSITION` 及锁屏续播全部正常。本次未触发 `SetMirrorKey` 加密（明文 ADTS），固件仍保留 PES 解密兼容路径，并对切歌瞬间的连续 `PAUSE`/`RESUME` 突发帧做软斜坡防抖处理。 |
| **R2** | **静态分析 GPIO 实机验证** | **已排雷（实机通过）** | `ota_1` 实机全面核实：PCM5102A I²S（BCLK=8、WS=17、DOUT=18、无 MCLK）左右声道正常；RGB（GPIO16、2 颗灯、GRB 色序）红绿蓝与双灯独立显示正常；实体键（GPIO6，空闲高电平 `1`、按下低电平 `0`）4 次单击 + 4 次双击全部精准识别；8 MiB Octal PSRAM 80 MHz 与原生 USB Serial/JTAG 正常。 |
| **R3** | **无 MCLK 下 PCM5102A 切采样率爆音** | **已排雷（实机通过）** | 实机耳机验收 `-30 dBFS` 48 kHz ⇄ 44.1 kHz 切换与静音启停（10 ms 软斜坡 + 静音 DMA 帧 + disable/reconfig/enable），声音清晰正常、无爆音。 |
| **R4** | **原厂 Bootloader 自动回滚行为** | **已排雷（实机通过）** | 实机验证：将 `otadata` 扇区 1 设为 `seq=2, ESP_OTA_IMG_NEW` 后，原厂 Bootloader（ESP-IDF 5.5.0）首次启动自动将其翻转为 `PENDING_VERIFY`；未调用 `confirm` 直接软重启后，原厂 Bootloader **自动回滚至 `ota_0`（`0x20000`，v2.1.0）**，原厂 SPIFFS 与 Wi-Fi 配置完好无损。 |
| **R5** | **许可证混用风险**（AGPL-3.0 / GPL-3.0+Exception / Espressif Modified MIT / Non-Commercial） | **已锁定策略** | 绝不引入 Non-Commercial 代码；AirPlay 2 沿用 GPL-3.0+Exception；妙播采用按实测协议自行编写的干净纯 C 模块；所有外部依赖通过 `tools/fetch_deps.py` 固定版本、许可与 SHA-256，不把第三方预编译库提交进 Git。 |
| **R6** | **ESP-IDF 5.5 离线构建依赖缺口**（`esp_audio_codec`、`mdns`、`libsodium`） | **已排雷（离线编译链接通过）** | 已由 `tools/fetch_deps.py` 锁定并校验 `mdns@1.13.1`、`esp_audio_codec@2.6.2`（仅启用 AAC/ALAC/PCM）、`libsodium@1.0.22~1`（`CONFIG_LIBSODIUM_USE_MBEDTLS_SHA=n`）到 `.tools/components/`；保持 `IDF_COMPONENT_MANAGER=0`，`make build` 全量链接通过（371,296 / 6,160,384 B，余量 94%）。 |
| **R7** | **单槽更新与回切 `ota_0` 闭环** | **已排雷（实机闭环验证）** | 实机完整走通「只读核验 → 写入 `ota_1` 全量回读比对 → 仅写 `otadata` 扇区 1（保留扇区 0 原厂 VALID）→ 启动 `ota_1` → 自动回滚恢复原厂 `ota_0` v2.1.0」全流程。阶段 7 仍严守绝不写 `ota_0` 红线。 |
