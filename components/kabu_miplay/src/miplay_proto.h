#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 clean-room Xiaomi MiPlay wire-protocol primitives.
 * Zero ESP-IDF dependencies so every algorithm is host-unit-tested.
 */

#define MIPLAY_CTRL_PORT        8899U
#define MIPLAY_COAP_PORT        56666U
#define MIPLAY_LAN_PORT         5355U
#define MIPLAY_MDNS_PORT        5353U

typedef int (*miplay_aes_cbc_fn_t)(bool encrypt,
                                   const uint8_t key[16],
                                   uint8_t iv[16],
                                   const uint8_t *in,
                                   uint8_t *out,
                                   size_t len);

/* MPEG-2 CRC32 with byte-swapped table lookup, no final XOR. */
uint32_t miplay_crc32(const uint8_t *data, size_t len);

/* SafetyData (0x00 0x07 0x01 0xE0 pad crc32 ct) encrypt/decrypt with chained IV. */
int miplay_safety_encrypt(const uint8_t *pt, size_t pt_len,
                          const uint8_t key[16], uint8_t iv[16],
                          miplay_aes_cbc_fn_t aes_fn,
                          uint8_t *out, size_t out_cap);

int miplay_safety_decrypt(const uint8_t *wire, size_t wire_len,
                          const uint8_t key[16], uint8_t iv[16],
                          miplay_aes_cbc_fn_t aes_fn,
                          uint8_t *out, size_t out_cap);

/* Build SafetyInfo/SafetyAuth inner envelope ("cmd"/"ack" + u32le(30) + u8(len) + body). */
size_t miplay_safety_envelope(bool is_ack, const uint8_t *payload, size_t payload_len,
                              uint8_t *out, size_t out_cap);

/* Map digits '0'..'9' -> 'a'..'j' for TCP 8899 session seed. */
void miplay_map_digits_to_alpha(const char *src, char *dst, size_t dst_size);

/* Encode middle IPv4 octets ('0'..'9' -> '#'..',') for _lyra-mdns DebugInfo. */
void miplay_encode_debug_ip(const uint8_t ip4[4], char *dst, size_t dst_size);

/* Base64 standard encoder (returns output length excluding NUL, or 0 on overflow). */
size_t miplay_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);

/* ADTS frame header parser & validator. */
typedef struct {
    uint32_t sample_rate_hz;
    uint8_t channels;
    uint8_t profile;
    uint16_t frame_len;
} miplay_adts_info_t;

bool miplay_parse_adts_header(const uint8_t *buf, size_t len, miplay_adts_info_t *info);

/* MPEG-TS PID 0x1100 PES first-256-byte AES-128-CBC decryptor (SetMirrorKey). */
typedef struct {
    bool has_key;
    uint8_t stream_key[16];
    uint8_t iv[16];
    uint16_t remaining;
    uint16_t pes_pay_off;
    uint32_t encrypted_pes_count;
    uint32_t plain_pes_count;
} miplay_pes_decryptor_t;

void miplay_pes_decryptor_init(miplay_pes_decryptor_t *dec);
void miplay_pes_decryptor_set_key(miplay_pes_decryptor_t *dec, const uint8_t key[16]);
void miplay_pes_decrypt_ts(miplay_pes_decryptor_t *dec, uint8_t *ts_buf, size_t ts_len,
                           miplay_aes_cbc_fn_t aes_fn);

/* Build UDP 5355 legacy DNS-SD _miplay_lan._tcp response/announce packet. */
size_t miplay_build_lan_5355_pkt(uint16_t tx_id, bool is_unicast,
                                 const char *inst_name, const char *lan_hostname,
                                 const uint8_t mac[6], const uint8_t ip4[4],
                                 uint32_t stable_id, const char *idhash,
                                 uint8_t *out, size_t out_cap);

/* Debounce rapid PAUSE/RESUME bursts observed during Xiaomi Apple Music track skips. */
typedef struct {
    bool effective_paused;
    bool pending_pause;
    int64_t pause_req_ms;
    uint32_t hold_ms;
} miplay_pause_debounce_t;

void miplay_pause_debounce_init(miplay_pause_debounce_t *db, uint32_t hold_ms);
bool miplay_pause_debounce_on_pause(miplay_pause_debounce_t *db, int64_t now_ms);
bool miplay_pause_debounce_on_resume(miplay_pause_debounce_t *db, int64_t now_ms);
bool miplay_pause_debounce_poll(miplay_pause_debounce_t *db, int64_t now_ms);

#ifdef __cplusplus
}
#endif
