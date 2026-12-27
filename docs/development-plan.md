# KABU CAST 双协议固件分阶段开发计划

本计划严格遵循 [AGENTS.md](../AGENTS.md) 与 [recovery.md](recovery.md) 的安全边界：默认离线开发、离线编译与离线单测；**任何读取/刷写设备、切换 `otadata` 启动槽的操作均须获得用户的逐次明确授权**。

## Git 分支与提交策略

- `main`：仅保存原厂备份与恢复基线（`factory-v2.1.0`），日常开发不直接提交。
- `develop`：集成分支，每个稳定阶段合并后打轻量/附注版本标签（例如 `stage0-plan`、`stage1-hal`、`stage2-net`、`stage3-airplay2`、`stage4-miplay`、`stage5-dual`、`stage6-tuning`、`stage7-ota`）。
- **功能分支**：每个阶段或子特性从 `develop` 拉出独立分支（如 `docs/stage0-architecture`、`feat/stage1-hal-audio`、`feat/stage2-net-web`）。
- **提交规范**：中文 Conventional Commits（`feat` / `fix` / `docs` / `refactor` / `test` / `build`），正文写清改动动机、`make check` / `make build` 校验结果及未验证项；不修改历史，未经授权不推送。

## 阶段调整说明（风险前置）

总体沿用阶段 0 ～ 7 顺序，但鉴于 **R1（小米手机 HyperOS 上安卓版 Apple Music 经妙播投送的真实兼容性）** 是整个项目最大的外部不确定性，建议在 **阶段 2（网络就绪）后，允许根据用户实测安排决定先做阶段 3（AirPlay 2）还是先做阶段 4（妙播验证）**——甚至优先验证妙播 + Apple Music，以尽早确认核心场景可行性，再投入深度整合。

---

## 阶段 0：项目接手与技术方案（当前阶段）

- **目标**：核查本地环境与原厂基线，审计 4 个公开参考项目，确定统一音频架构、内存预算与开发计划。
- **交付物**：
  - [docs/architecture.md](architecture.md)
  - [docs/development-plan.md](development-plan.md)
  - 更新 [PROGRESS.md](../PROGRESS.md)
- **验收标准**：`make check`、`make build` 通过；Git 分支与提交规范就绪；无设备写入。

---

## 阶段 1：硬件抽象层（HAL）与统一音频内核

- **分支**：`feat/stage1-hal-audio`
- **开发内容**：
  1. **系统自检模块（`kabu_sys`）**：启动打印运行分区（断言 `ota_1`）、芯片/PSRAM 容量、内部 SRAM 余量、复位原因与 USB Serial/JTAG 可用性；提供受控的镜像确认钩子（默认待硬件验收后确认）。
  2. **统一音频输出管线（`kabu_audio`）**：
     - PCM5102A I²S STD 32-bit 立体声驱动（GPIO8/17/18，无 MCLK），开机默认静音。
     - PSRAM 环形缓冲（支持双任务解耦）、软斜坡静音/淡入淡出（10 ms）、无爆音采样率重配序列（44.1 kHz ⇄ 48 kHz）。
     - 对数曲线平滑软件音量（0–100%，`float32` → `int32` 输出）与声道模式（立体声/单声道/声道互换）。
     - 离线内置测试音发生器（仅调试模式手动触发，-30 dBFS 左右声道交替正弦波，用于低音量验证接线和声道）。
  3. **RGB 状态灯（`kabu_led`）**：基于 ESP-IDF 5.5 原生 `esp_driver_rmt` 驱动 GPIO16 上 2 颗 WS2812，支持亮度限制与状态灯效（待机/配网/AirPlay2/妙播/播放中/错误）。
  4. **实体按键（`kabu_button`）**：GPIO6 去抖状态机，准确识别单击、**双击（模式切换）**与长按（如进入配网模式），支持上拉/下拉极性配置。
  5. **离线主机单测**：为音量曲线、软斜坡、按键双击状态机、环形缓冲边界补齐离线单元测试并接入 `make check`。
- **退出与验收条件**：
  - 离线：`make check` 与 `make build` 通过，确认二进制大小与 `image_only.py` 保护有效。
  - 实机（需用户单独授权写入 `ota_1` 与切槽）：低音量下确认 I²S 左右声道、无爆音启停与切频、GPIO6 电平与双击触发、GPIO16 双灯色序与亮度、以及切回原厂 `ota_0` 正常。

---

## 阶段 2：网络基础设施、配置隔离与网页管理框架

- **分支**：`feat/stage2-net-web`
- **开发内容**：
  1. **隔离配置层（`kabu_cfg`）**：独立 NVS 命名空间 `kabu_dual`（设备名、Wi-Fi 凭据、默认模式、音量、EQ、LED 亮度），绝不写原厂命名空间与 SPIFFS。
  2. **Wi-Fi 与强制门户配网（`kabu_wifi` + `kabu_dns`）**：
     - 显式调用 `esp_wifi_set_storage(WIFI_STORAGE_RAM)`，保护原厂 `nvs.net80211`。
     - STA 自动连网与指数退避断线重连；无凭据或长按按键时启动软 AP + DNS 劫持强制门户。
  3. **统一 mDNS 托管（`kabu_mdns`）**：引入锁定版本的 `espressif/mdns`（离线缓存），单实例初始化与服务注册/注销接口。
  4. **内嵌网页管理界面（`kabu_web`）**：
     - `esp_http_server` + Gzip 静态资源内嵌进 `ota_1` 镜像。
     - 延续原厂 API 路径风格：`/api/device/mode`、`/api/device/name`、`/api/audio/volume`、`/api/audio/channel`、`/api/eq`、`/api/led/brightness`、`/api/wifi/*`、`/api/system/info`、`/api/system/memory`、`/api/system/restart`。
     - 首期前端提供状态总览、模式切换按钮（AirPlay 2 / 小米妙播）、音量滑块、Wi-Fi 配网与系统内存/运行槽监控。
- **退出与验收条件**：
  - 离线：`make check` 与 `make build` 通过；API JSON 序列化/反序列化离线自检。
  - 实机（获授权后）：AP 强制门户配网成功、路由器断电恢复自动重连、重启后保留 `kabu_dual` 配置、切回原厂 `ota_0` 验证原厂 Wi-Fi 配置丝毫未受影响。

---

## 阶段 3：AirPlay 2 接收引擎（可与阶段 4 按优先级互换）

- **分支**：`feat/stage3-airplay2`
- **开发内容**：
  1. 引入锁定版本的离线组件：`espressif/esp_audio_codec`（2.6.2，ALAC+AAC）、`espressif/libsodium`（1.0.22~1）、`audio-resampler`（BSD-3-Clause）。
  2. 基于 `rbouteiller/airplay-esp32`（`35be6fcb`）移植核心 AirPlay 2 栈至 ESP-IDF 5.5.0：
     - 将 4 个文件中的 `psa/crypto.h` 适配为 IDF 5.5 原生 `mbedtls/*`（RSA OAEP/PKCS1v15、AES-CTR、AES-CBC、SHA-256）。
     - 接入 `kabu_mdns`（`_airplay._tcp` / `_raop._tcp`）、HAP 配对/验证、FairPlay、RTSP、PTP/NTP 时钟同步、`audio_engine_v2`（RTP 时间线与漂移伺服）。
     - 完整对接阶段 1 的 `kabu_audio` 统一输出接口与音量/元数据回调，**实现可重复 `start()` / `stop()` 的干净生命周期**（原上游假设常驻不销毁，此处须重点改造并验证内存释放）。
- **退出与验收条件**：
  - 离线：`make check`、`make build` 通过，应用体积仍在 `ota_1` 合理预算内。
  - 实机（获授权后）：iPhone / iPad / Mac 打开 **Apple Music**，通过 AirPlay 2 稳定播放（无损 ALAC 与 AAC 曲目）、切歌（验证 `FLUSHBUFFERED` 无杂音）、调音量、暂停/恢复、多设备抢占与断连释放。

---

## 阶段 4：小米妙播（MiPlay）接收引擎（高风险项，建议优先实测）

- **分支**：`feat/stage4-miplay`
- **开发内容**：
  1. 构建独立妙播模块（`kabu_miplay`），完整覆盖 HyperOS 协议链路：
     - 三层发现：`kabu_mdns` 注册 `_mi-connect._udp` + `_lyra-mdns._udp`、UDP 5355 legacy DNS-SD 单播应答（`_miplay_lan._tcp`，idHash 一致且动态填当前 IP）、周期主动宣告。
     - TCP 8899 控制通道：先发 `DEVICE_ID(0x28)`、版本协商、独立收发链 AES-128-CBC 加密信封与小米定制 CRC32、安全鉴权、`HEART_BEAT(0x1a → 0x1b)` 保活、空 `mediaInfoEx` NOTIFY（开启元数据与反控）、双向音量（`SET_VOLUME` / `NOTIFY`）与暂停/恢复回调。
     - RTSP WFD 与媒体解密：非阻塞带超时反连手机 wfd 端口、声明 `wfd_audio_codecs_v2: 15 3 3` 与 **`wfd_content_SP_protection: 4 1 256 3 1 1 0 0` + `wfd_support_secure_win:enable`**、处理 `SetMirrorKey` 跨 TS 包 PES 前 256 字节 AES-128-CBC 解密、严格 ADTS 帧头校验、`esp_aac_dec` 解码后送入 `kabu_audio` PSRAM 抖动环。
     - 完整 `start()` / `stop()` 生命周期与资源回收（含 PSRAM 任务栈正确释放、屏蔽 8899 后台空连探测误判）。
- **退出与验收条件（核心验收红线）**：
  - 离线：`make check`（含小米 CRC32、加密信封、ADTS 帧头与 PES 解密离线单元测试）与 `make build` 通过。
  - 实机（获授权后，**必须使用目标小米 HyperOS 手机上的安卓版 Apple Music 播放订阅曲目**）：
    - 控制中心「妙播」列表稳定发现并连接；
    - 订阅曲目真实出声无破音/静音；
    - **锁屏续播、后台切歌、音量双向调节、断开重连**全部通过。

---

## 阶段 5：双模式互斥集成与交互联调

- **分支**：`feat/stage5-dual-integration`
- **开发内容**：
  1. 接入 `kabu_mode` 互斥调度器：开机按 `kabu_dual` 记忆的最后模式启动单协议。
  2. 打通 **GPIO6 双击切换** 与 **网页 `/api/device/mode` 切换**（均走同一串行事件队列，锁外停止旧协议、释放内存与 mDNS 后启动新协议）。
  3. 对接 **GPIO16 双 RGB 灯** 语义：明确区分 AirPlay 2 待机/播放、妙播待机/播放、配网 AP、断网重连、模式切换中与异常状态。
  4. 完善网页「正在播放」元数据显示（兼容 AirPlay 2 DACP/RTSP 元数据与妙播 `SET_MEDIA_INFO`）。
- **退出与验收条件**：
  - 实机（获授权后）：AirPlay 2 ⇄ 妙播连续切换 ≥ 20 次无崩溃、无死锁、内部 SRAM/PSRAM 无持续增长、旧模式在手机端及时消失且新模式 3 秒内可发现；断电重启记住上次模式。

---

## 阶段 6：音质、EQ 与长时间稳定性打磨

- **分支**：`feat/stage6-audio-dsp-stability`
- **开发内容**：
  1. 集成梯形 SVF 软件 EQ（10 段或 5/10 段参数均衡 + 预设 + 自动 headroom + 软限幅器）及网页 EQ 调节面板（`/api/eq`），系数持久化至 `kabu_dual`。
  2. 音频缓冲与抖动调优：AirPlay 2 漂移伺服微调、妙播 PSRAM 抖动环水位自适应、切采样率与切模式零爆音验证。
  3. 长时间拷机与异常恢复：连续播放 ≥ 2 小时、模拟 Wi-Fi 弱网/断连恢复、手机突然离网不发 TEARDOWN 时的会话恢复、内存水位监控。

---

## 阶段 7：安全更新与恢复机制（永久保留 `ota_0`）

- **分支**：`feat/stage7-safe-ota`
- **开发内容**：
  1. **严守单槽红线**：任何更新工具与固件代码硬编码拒绝写 `ota_0`（`0x020000`）、引导程序、分区表、NVS 与 `storage`。
  2. **离线安全刷写/切槽脚本**（独立于构建系统，默认不自动运行，需显式参数与交互确认）：
     - 写前强制读取芯片 MAC/Flash ID/安全状态/分区表/`otadata`/当前运行槽并核对原厂 `ota_0` 摘要；
     - 若当前运行在 `ota_1`，按 [recovery.md](recovery.md) 先切回 `ota_0` 并确认原厂启动，再写入新镜像到 `ota_1` 并全量回读校验，最后单独切槽。
  3. **固件内自检与回退策略**：
     - 评估网页维护接口（如提供「一键切回原厂 `ota_0`」安全按钮与状态诊断，而非冒险从 `ota_1` 覆盖 `ota_0`）；
     - 明确记录原厂 bootloader 自动回滚实测结论并补充进 [recovery.md](recovery.md)。
  4. 离线回归测试覆盖越界写入、误写 `ota_0`、非 ESP32-S3 镜像、损坏摘要等所有拒绝用例（禁止用真实设备写入测试保护逻辑）。
