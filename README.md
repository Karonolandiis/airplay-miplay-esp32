# airplay-miplay-esp32

> 基于 **ESP32-S3 + TI PCM5102A** 的双协议无线音频接收固件：**AirPlay 2 ⇄ 小米妙播（MiPlay）** 互斥双模式；所有硬件验证、实机测试与安全分区保护均基于 **KABU AirPlay 2 (KABU CAST)** 设备完成，永久保留原厂 `ota_0` 固件，支持随时无损一键切回原厂。
>
> *Dual-protocol wireless audio receiver firmware (AirPlay 2 ⇄ Xiaomi MiPlay, mutually exclusive) for ESP32-S3 + TI PCM5102A, tested and verified on **KABU AirPlay 2 (KABU CAST)** hardware while keeping the factory `ota_0` firmware intact.*

---

## 实机测试说明

- **本项目的所有硬件验证、实机测试与安全分区保护机制均基于「KABU AirPlay 2 (KABU CAST)」设备完成**（主控 `ESP32-S3-WROOM-1-N16R8`，16 MiB Quad SPI Flash + 8 MiB Octal PSRAM，DAC 为 `TI PCM5102A`，原生 USB Serial/JTAG）。
- 实机已验证的核心播放场景：
  1. **苹果设备（iPhone / iPad / Mac）** 使用 Apple Music，通过 **AirPlay 2** 播放。
  2. **小米手机（HyperOS）** 使用安卓版 Apple Music，通过 **小米妙播（MiPlay）** 播放。
- 本固件专注于上述两种高音质直投场景，刻意不引入 DLNA、QPlay、Spotify Connect、蓝牙音频、网络电台或 USB 声卡等协议，以降低内存与处理器开销。

---

## 主要特性

- **双协议严格互斥运行**：同一时间仅运行 AirPlay 2 或小米妙播之一，切换时完整释放任务、网络句柄、mDNS 服务与 PSRAM 缓冲，实测往返切换零内存泄漏。
- **统一 Core 1 32-bit 音频管线**：
  - 独立 PSRAM 环形缓冲 + 预缓冲水位控制
  - 10 段 ISO 梯形 SVF 均衡器（31 Hz ～ 16 kHz，支持 44.1 kHz / 48 kHz 无锁双缓冲系数切换、自动 Headroom 预衰减与 `tanh` 软限幅）
  - 软斜坡淡入淡出与声道模式（立体声 / 单声道 / 左声道 / 右声道）
  - 32-bit I²S 直出至 TI PCM5102A
- **原厂习惯交互体验**：
  - **实体按键（GPIO6）**：单击静音 / 取消静音；**双击切换 AirPlay 2 ⇄ 小米妙播**；长按（≥3s）进入配网热点。
  - **RGB 指示灯（GPIO16，2 颗 GRB）**：
    - 蓝色：AirPlay 2 模式（呼吸待机 / 常亮播放）
    - 青色：小米妙播模式（呼吸待机 / 常亮播放）
    - 橙色：Wi-Fi 配网热点模式
    - 紫色：协议切换中
  - **嵌入式中文网页控制台**（`http://<设备IP>/`）：模式切换、实时播放信息、音量/静音、声道、10 段 EQ 与预设、设备改名、LED 亮度、Wi-Fi 扫描与配网、系统状态监控以及「一键切回原厂固件」。
- **零侵入式安全分区策略**：
  - 所有配置保存在独立 NVS 命名空间 `"kabu_dual"`，绝不擦除 NVS、绝不挂载或修改原厂 SPIFFS（`storage`）、绝不触碰原厂 Bootloader、分区表、eFuse 与 `ota_0`。
  - 远端调节音量后 3 秒防抖持久化，兼顾断电记忆与 Flash 寿命。
  - 随时可通过网页「切回原厂固件」或串口 `factory` 命令将 `otadata` 安全切回原厂 `ota_0`（自动写入 `VALID` 状态，二次重启不会弹回）。

---

## 硬件参数（基于 KABU AirPlay 2 实机确认）

| 模块 | 参数 |
| --- | --- |
| 主控模组 | `ESP32-S3-WROOM-1-N16R8`（双核 240 MHz，16 MiB Flash，8 MiB Octal PSRAM） |
| 音频 DAC | `TI PCM5102A`（无 MCLK / 无 I²C） |
| I²S 引脚 | `BCLK = GPIO8`，`LRCK/WS = GPIO17`，`DOUT = GPIO18` |
| 实体按键 | `GPIO6`（低电平有效） |
| RGB LED | `GPIO16`（2 颗 WS2812/GRB 灯珠） |
| USB | 原生 USB Serial/JTAG（`GPIO19 / GPIO20`） |

分区布局严格遵循原厂 16 MiB 分区表（见 [partitions.csv](partitions.csv)）：
- `otadata`：`0x01D000`（8 KiB）—— 启动槽位选择区
- `ota_0`：`0x020000`（6016 KiB）—— **原厂固件（永久只读保留）**
- `ota_1`：`0x600000`（6016 KiB）—— **本自研固件专用槽位**
- `storage`：`0xBE0000`（4224 KiB）—— 原厂文件系统（本固件不挂载不改动）

---

## 安全刷入指南（强烈建议先备份）

> ⚠️ **风险提示**：任何刷机操作均有风险。开始前请先使用 `esptool` 将你自己的设备 **完整 16 MiB Flash 备份到本地安全目录**（切勿公开分享你的备份，其中含个人 Wi-Fi 凭据与设备私有数据），并确认目标设备为未开启 Secure Boot 与 Flash 加密的 KABU AirPlay 2。
>
> **禁止使用 `idf.py flash`、`esptool` 默认偏移或官方网页工具直接刷写**——它们会覆盖原厂 `ota_0@0x020000`。请始终使用仓库内置的受控工具 [tools/safe_ota1.py](tools/safe_ota1.py)。

### 1. 备份你自己的原厂 16 MiB 镜像（首次必做）
```bash
python3 -m esptool --chip esp32s3 --port <串口路径> --baud 460800 \
  read_flash 0x0 0x1000000 backup/full_16MiB_backup.bin
```

### 2. 下载 Release 固件并只读核验设备
从本仓库 [Releases](../../releases) 下载 `kabu_dual-v1.0.0.bin` 及 `kabu_dual-v1.0.0.bin.sha256` 并校验摘要，然后运行只读预检：
```bash
python3 tools/safe_ota1.py preflight --port <串口路径>
```

### 3. 仅向非运行的 `ota_1@0x600000` 写入固件并切槽
如果当前正在运行 `ota_1`，先切回原厂 `ota_0`：
```bash
python3 tools/safe_ota1.py switch-ota0 --port <串口路径> --i-have-explicit-user-authorization
```
写入 `ota_1`（脚本会自动校验镜像格式/SHA-256、全量回读 `ota_1`，并在写后二次核验原厂 `ota_0` 一字节未动）：
```bash
python3 tools/safe_ota1.py write-ota1 --port <串口路径> \
  --image kabu_dual-v1.0.0.bin \
  --i-have-explicit-user-authorization
```
切换下次启动槽至 `ota_1`（写入 `NEW` 状态，利用原厂 Bootloader 回滚机制，若启动异常复位会自动退回原厂 `ota_0`）：
```bash
python3 tools/safe_ota1.py switch-ota1 --port <串口路径> --i-have-explicit-user-authorization
```

### 4. 配网、测试与固化确认（`confirm`）
1. 首次启动无 Wi-Fi 凭据时，设备呈橙色灯光并开启热点 `KABU-CAST-XXXX`（`192.168.4.1`），手机连接后按弹窗配网即可。
2. 确认 AirPlay 2、小米妙播、按键与网页均正常后，通过串口发送 `confirm` 命令将 `ota_1` 标记为 `VALID`（取消自动回滚）；否则下次断电重启将自动回退至原厂 `ota_0`。
3. 日后如需切回原厂固件：在网页控制台点击 **「切回原厂固件」**，或通过串口发送 `factory`，或执行 `python3 tools/safe_ota1.py switch-ota0 --port <串口路径> --i-have-explicit-user-authorization`。详细故障处理见 [docs/recovery.md](docs/recovery.md)。

---

## 从源码构建

本项目基于 **ESP-IDF 5.5.0** 与锁定版本的离线组件清单构建，构建系统通过 `ESPTOOL_WRAPPER`（[tools/image_only.py](tools/image_only.py)）屏蔽所有默认串口刷写目标，仅允许本地生成镜像。

```bash
# 1. 安装隔离的 ESP-IDF 5.5.0 工具链至 .tools/（需 Python 3.13、Git、Make）
PYTHON=python3.13 sh tools/setup.sh

# 2. 下载并校验锁定版本的 ESP-IDF 组件（mdns、esp_audio_codec、libsodium）
python3 tools/fetch_deps.py

# 3. 运行全部离线校验与宿主机 C 单元测试
make check

# 4. 编译生成 build/kabu_dual.bin 并自动核验分区表、镜像摘要与防刷写保护
make build
```

更多技术细节见 [docs/architecture.md](docs/architecture.md)、[docs/recovery.md](docs/recovery.md) 与 [CHANGELOG.md](CHANGELOG.md)。

---

## 开源协议、第三方组件与参考项目致谢

本项目整体采用 **GNU General Public License v3.0 or later（GPL-3.0-or-later）** 发布，见 [LICENSE](LICENSE)；并保留依据 GPLv3 第 7 条授予的 **Espressif 预编译二进制组件链接附加许可**，见 [LICENSE-EXCEPTION](LICENSE-EXCEPTION)。完整版权与许可清单见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

### 直接复用与集成的开源项目 / 组件

| 项目 / 组件 | 来源 | 固定版本 / 提交 | 许可证 | 在本项目中的用途 |
| --- | --- | --- | --- | --- |
| **airplay-esp32** | [rbouteiller/airplay-esp32](https://github.com/rbouteiller/airplay-esp32) | `35be6fcb` | GPL-3.0-or-later + LICENSE-EXCEPTION | 移植 AirPlay 2 接收引擎（HAP/SRP/FairPlay/RTSP/ALAC+AAC/PTP+NTP）至 `components/kabu_airplay2/`，适配 ESP-IDF 5.5 `mbedtls/*` 并增加可重复启停与 NVS 命名空间隔离 |
| **audio-resampler** | David Bryant（随 `airplay-esp32` 引入） | 2006–2025 | BSD-3-Clause | `components/audio-resampler/` 音频重采样与漂移补偿 |
| **ESP-IDF** | [espressif/esp-idf](https://github.com/espressif/esp-idf) | `v5.5.0` | Apache-2.0 | ESP32-S3 底层 RTOS、Wi-Fi、lwIP、I²S、RMT、HTTPD、NVS 与 OTA 框架 |
| **espressif/mdns** | [espressif/esp-protocols](https://github.com/espressif/esp-protocols) | `1.13.1` | Apache-2.0 | 统一 mDNS 服务发现与管理 |
| **espressif/esp_audio_codec** | [espressif/esp-adf-libs](https://components.espressif.com/components/espressif/esp_audio_codec) | `2.6.2` | Espressif Modified MIT License（仅限乐鑫产品） | ALAC 与 AAC-LC 音频解码（受 `LICENSE-EXCEPTION` 覆盖） |
| **espressif/libsodium** | [jedisct1/libsodium](https://github.com/jedisct1/libsodium) | `1.0.22~1` | ISC | AirPlay 2 Ed25519 / Curve25519 / ChaCha20-Poly1305 密码学原语 |

### 协议与架构设计参考（未直接复制源码）

以下公开项目在协议分析、交互架构与实机排坑方面提供了宝贵参考，**本项目未从下列项目复制源码**：

| 项目 | 来源 | 原项目许可证 | 参考内容 |
| --- | --- | --- | --- |
| **miplay-mini-amp** | [MYHealer/miplay-mini-amp](https://github.com/MYHealer/miplay-mini-amp) | AGPL-3.0 | 仅作小米妙播（MiPlay）HyperOS 三层发现（`_mi-connect` / `_lyra-mdns` / UDP 5355）、TCP 8899 安全信道与 `SetMirrorKey` PES 解密协议规范参考；本仓库 `components/kabu_miplay/` 为**纯 C11 净室重新实现**，零 AGPL 代码 |
| **esp32-s3_soundbridge** | [qianxiao1234/esp32-s3_soundbridge](https://github.com/qianxiao1234/esp32-s3_soundbridge) | MIT | 参考音源互斥仲裁思想、ADTS 帧头校验与 8899 探测连接处理经验 |
| **airplay-DLNA-esp32** | [dora310/airplay-DLNA-esp32](https://github.com/dora310/airplay-DLNA-esp32) | Non-Commercial License | 仅作 ESP-IDF 5.5 适配思路、EQ 自动 Headroom/限幅与网页交互习惯参考，零代码复制，未引入 DLNA |
| **nqptp / shairport-sync** | [mikebrady/nqptp](https://github.com/mikebrady/nqptp) | GPL-2.0 / MIT | `airplay-esp32` 上游 PTP 非对称时钟平滑算法思想来源 |
| **Cytomic SVF** | Andrew Simper (Cytomic) | 公开技术论文 | `main/audio/kabu_eq_svf.c` 所采用的线性梯形积分状态变量滤波器（Trapezoidal SVF）公式 |

### AI 辅助开发致谢

本项目在硬件分析、架构设计、代码实现、协议联调与测试验证过程中得到了 **GPT** 与 **Gemini** 的辅助支持，特此致谢。

---

## 免责声明

- 本项目为社区开源定制固件，与 KABU 官方、Apple Inc. 及小米集团无任何隶属、授权或合作关系。
- “AirPlay”、“Apple Music”为 Apple Inc. 的商标；“小米妙播”、“HyperOS”为小米科技有限责任公司的商标。
- 请遵守所引用第三方组件的许可条款（特别是 `esp_audio_codec` 仅限用于乐鑫 Espressif 产品）。
