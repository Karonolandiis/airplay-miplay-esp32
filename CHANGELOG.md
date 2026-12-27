# Changelog

All notable changes to **airplay-miplay-esp32** are documented here.
All hardware validation and tests are performed on the **KABU AirPlay 2 (KABU CAST)** device (ESP32-S3-WROOM-1-N16R8 + TI PCM5102A).

## [v1.0.0]

### Added
- **Unified Core 1 Audio Engine**: 32-bit I²S output to TI PCM5102A (GPIO8/17/18), PSRAM PCM ring buffer with pre-roll watermark, soft ramp mute/unmute, stereo/mono/L/R channel routing, and 10-band ISO Cytomic trapezoidal SVF EQ (lock-free 44.1 kHz / 48 kHz dual-bank coefficients, automatic headroom, `tanh` soft limiter).
- **AirPlay 2 Receiver (`components/kabu_airplay2`)**: Ported from `rbouteiller/airplay-esp32` to ESP-IDF 5.5 (`mbedtls/*`), supporting Apple Music on iPhone, iPad, and Mac (ALAC/AAC, PTP/NTP sync, metadata, bidirectional volume), with repeatable start/stop teardown and isolated `"kabu_dual"` NVS pairing storage.
- **Clean-Room Xiaomi MiPlay Receiver (`components/kabu_miplay`)**: Pure C11 implementation supporting HyperOS + Android Apple Music: three-layer discovery (`_mi-connect._udp`, `_lyra-mdns._udp`, UDP 5355 `_miplay_lan._tcp`), TCP 8899 SafetyData dual-chain AES-128-CBC + mutual SafetyAuth, RTSP WFD MultiPort, `SetMirrorKey` PES decrypt compatibility, AAC-LC decode, track-skip pause-burst debounce, TCP keepalive + dead-peer watchdog.
- **Mutually Exclusive Dual-Mode Manager (`main/sys/kabu_mode.c`)**: Serialized AirPlay 2 ⇄ MiPlay transitions via GPIO6 double-click or Web UI with zero RAM leak across repeated switches, RGB status LEDs (GPIO16), and 3-second debounced NVS volume persistence.
- **Network & Embedded Chinese Web UI**: Low-jitter Wi-Fi (`WIFI_STORAGE_RAM`, `WIFI_PS_NONE`, captive portal provisioning, exponential backoff reconnect), single-owner mDNS manager, aggregated `GET /api/dashboard` endpoint, full audio/EQ/LED/Wi-Fi settings, and one-click factory rollback.
- **Safe `ota_1`-Only Deployment & Factory Rollback**:
  - Permanent preservation of factory `ota_0@0x020000`, bootloader, partition table, eFuse, factory NVS, and SPIFFS `storage`.
  - `tools/safe_ota1.py` with active-`ota_1` write refusal, full readback verification, and post-write `ota_0` integrity re-verification.
  - `kabu_sys_switch_to_factory_ota0()` marks `ota_0` as `ESP_OTA_IMG_VALID` in `otadata` so subsequent reboots stay cleanly on factory firmware.
- **Offline Verification Suite**: `make check` (image/partition guards + host C unit tests for ring buffer, DSP, button state machine, config model, MiPlay protocol/crypto/ADTS/PES/DNS5355, 10-band SVF EQ, and `safe_ota1.py` guard tests) and `make build`.

### Fixed (during bring-up prior to `v1.0.0`)
- Expanded `CONFIG_LWIP_MAX_SOCKETS` to 32, consolidated Web UI polling into `GET /api/dashboard`, and guarded `rtsp_server.c` handover cleanup against muting replacement AirPlay 2 streams.
- Eliminated duplicate `esp_wifi_connect()` call on cold boot with saved Wi-Fi credentials (`ESP_ERR_WIFI_CONN`).
- Ensured `safe_ota1.py` keeps `otadata` sequence numbers strictly monotonic even after `ABORTED` rollback sectors.
