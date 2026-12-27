# Third-Party Notices & Open-Source Attribution

This project (`airplay-miplay-esp32`) is licensed under the **GNU General Public License v3.0 or later (GPL-3.0-or-later)** with the **Additional Permission under GPLv3 Section 7 (Espressif Binary Components)** — see `LICENSE` and `LICENSE-EXCEPTION`.

Below is the complete list of third-party code included, linked dependencies, and referenced open-source projects.

---

## 1. Included / Adapted Third-Party Source Code

### 1.1 `rbouteiller/airplay-esp32` (`components/kabu_airplay2/`)
- **Source**: https://github.com/rbouteiller/airplay-esp32
- **Pinned Commit**: `35be6fcb`
- **Copyright**: Copyright (C) 2026 Rémi Bouteiller and the airplay-esp32 contributors
- **License**: GPL-3.0-or-later + Additional Permission under GPLv3 Section 7 (`LICENSE-EXCEPTION`)
- **Modifications**:
  - Backported PSA Crypto calls (`hap_pair_verify.c`, `audio_crypto.c`, `rtsp_rsa.c`) to ESP-IDF 5.5 native `mbedtls/*` APIs.
  - Isolated Ed25519 pairing keys into dedicated NVS namespace `"kabu_dual"`.
  - Added repeatable `kabu_airplay2_start()` / `kabu_airplay2_stop()` lifecycle teardown and handover race guard in `rtsp_server.c`.
  - Connected audio pull output to the shared `kabu_audio_out` pipeline.

### 1.2 `audio-resampler` (`components/audio-resampler/`)
- **Source**: Bundled via `rbouteiller/airplay-esp32`
- **Copyright**: Copyright (c) 2006 - 2025 David Bryant
- **License**: BSD-3-Clause (full text in `components/audio-resampler/license.txt`)

---

## 2. Linked Build Dependencies (Fetched via `tools/fetch_deps.py` & ESP-IDF)

### 2.1 `espressif/esp-idf` (`v5.5.0`)
- **Source**: https://github.com/espressif/esp-idf
- **License**: Apache-2.0 (with Espressif binary Wi-Fi/PHY libraries covered by `LICENSE-EXCEPTION`)

### 2.2 `espressif/mdns` (`1.13.1`)
- **Source**: https://components.espressif.com/components/espressif/mdns
- **License**: Apache-2.0

### 2.3 `espressif/esp_audio_codec` (`2.6.2`)
- **Source**: https://components.espressif.com/components/espressif/esp_audio_codec
- **Copyright**: Copyright (c) 2025 Espressif Systems (Shanghai) CO., LTD
- **License**: Espressif Modified MIT License (`LicenseRef-Espressif-Modified-MIT`) — **for use exclusively with Espressif Systems products**. Linking with GPL-3.0 code is permitted under `LICENSE-EXCEPTION`.

### 2.4 `espressif/libsodium` (`1.0.22~1` / `jedisct1/libsodium`)
- **Source**: https://github.com/jedisct1/libsodium / https://components.espressif.com/components/espressif/libsodium
- **Copyright**: Copyright (c) 2013-2026 Frank Denis
- **License**: ISC License

---

## 3. Clean-Room Protocol & Design References (Zero Copied Source Code)

The following projects and papers were studied as public technical/protocol references only; **no source files were copied from them**:

1. **`MYHealer/miplay-mini-amp`** (`094ad2f9`, AGPL-3.0): https://github.com/MYHealer/miplay-mini-amp
   - Studied for MiPlay discovery (mDNS `_mi-connect` / `_lyra-mdns` + UDP 5355), TCP 8899 handshake/SafetyData framing, and `SetMirrorKey` PES encryption flow. `components/kabu_miplay/` is an independent clean-room pure C11 implementation containing zero AGPL source code.
2. **`qianxiao1234/esp32-s3_soundbridge`** (`2d8484ba`, MIT): https://github.com/qianxiao1234/esp32-s3_soundbridge
   - Referenced for audio source arbitration concepts, ADTS header validation, and idle control-probe handling notes.
3. **`dora310/airplay-DLNA-esp32`** (`c9f17e58`, Non-Commercial License): https://github.com/dora310/airplay-DLNA-esp32
   - Referenced strictly for high-level ESP-IDF 5.5 compatibility patterns, EQ headroom/limiter concepts, and Web UI ergonomics (no code copied; DLNA not implemented).
4. **`mikebrady/nqptp` / `shairport-sync`**: https://github.com/mikebrady/nqptp
   - Referenced upstream by `airplay-esp32` for passive PTP asymmetric clock-smoothing concepts.
5. **Andrew Simper (Cytomic)** — *Linear Trapezoidal Integrated State Variable Filter (SVF)* technical paper:
   - Public mathematical equations used in `main/audio/kabu_eq_svf.c`.

---

## 4. AI-Assisted Development

This project was developed with AI assistance from **GPT** and **Gemini** across hardware analysis, architecture design, implementation, protocol debugging, and verification.
