#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "kabu_miplay.h"
#include "miplay_proto.h"

typedef struct {
    uint8_t mac[6];
    uint8_t ip4[4];
    uint32_t ip_be;
    char ip_str[16];
    char display_name[48];
    char device_id[16];      /* 8 hex chars from mac[2..5] */
    char idhash[16];         /* base64(3-char urlsafe sha256 prefix) */
    char inst_name[64];      /* "<display_name>(<10-char suffix>)" */
    char mac_b64[16];
    char lyra_appdata[160];
    char did_str[20];        /* 14-digit decimal ID */
    uint32_t stable_id;
    char lan_hostname[32];   /* "kabu-<device_id_lower>" */
} miplay_identity_t;

/* Shared crypto helper backed by ESP-IDF mbedTLS AES-128-CBC. */
int miplay_mbedtls_aes_cbc(bool encrypt, const uint8_t key[16], uint8_t iv[16],
                           const uint8_t *in, uint8_t *out, size_t len);

/* Discovery subsystem (mDNS hooks + UDP 5355 responder + periodic announce). */
void miplay_identity_build(miplay_identity_t *id, const uint8_t mac[6],
                           uint32_t ip_be, const char *display_name);
esp_err_t miplay_discovery_start(const miplay_identity_t *id, const kabu_miplay_config_t *cfg);
void miplay_discovery_stop(const kabu_miplay_config_t *cfg);

/* RTSP WFD media stream + ADTS AAC decode subsystem. */
typedef struct {
    SemaphoreHandle_t lock;
    volatile uint32_t generation;
    bool has_stream_key;
    uint8_t stream_key[16];
    uint8_t stream_iv[16];
    kabu_miplay_config_t cfg;
} miplay_media_ctx_t;

esp_err_t miplay_rtsp_launch(miplay_media_ctx_t *mctx,
                             const char *host, uint16_t port,
                             const uint8_t auth_key[32]);
void miplay_rtsp_stop_all(miplay_media_ctx_t *mctx);
