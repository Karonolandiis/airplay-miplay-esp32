#include "miplay_proto.h"

#include <stdio.h>
#include <string.h>

static uint32_t s_crc_table[256];
static bool s_crc_ready = false;

static void ensure_crc_table(void)
{
    if (s_crc_ready) {
        return;
    }
    for (uint32_t idx = 0; idx < 256U; idx++) {
        uint32_t v = idx << 24;
        for (int b = 0; b < 8; b++) {
            v = (v & 0x80000000U) ? ((v << 1) ^ 0x04C11DB7U) : (v << 1);
        }
        uint32_t bswap = ((v & 0x000000FFU) << 24) |
                         ((v & 0x0000FF00U) << 8) |
                         ((v & 0x00FF0000U) >> 8) |
                         ((v & 0xFF000000U) >> 24);
        s_crc_table[idx] = bswap;
    }
    s_crc_ready = true;
}

uint32_t miplay_crc32(const uint8_t *data, size_t len)
{
    ensure_crc_table();
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc = s_crc_table[(crc & 0xFFU) ^ data[i]] ^ (crc >> 8);
    }
    return crc;
}

static inline void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}

static inline void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static inline uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int miplay_safety_encrypt(const uint8_t *pt, size_t pt_len,
                          const uint8_t key[16], uint8_t iv[16],
                          miplay_aes_cbc_fn_t aes_fn,
                          uint8_t *out, size_t out_cap)
{
    if (!key || !iv || !aes_fn || !out) {
        return -1;
    }
    size_t pad_len = 16U - (pt_len % 16U);
    size_t padded_len = pt_len + pad_len;
    if (9U + padded_len > out_cap) {
        return -1;
    }

    uint8_t *ct = out + 9;
    if (pt_len > 0 && pt) {
        memcpy(ct, pt, pt_len);
    }
    memset(ct + pt_len, 0, pad_len);

    if (aes_fn(true, key, iv, ct, ct, padded_len) != 0) {
        return -1;
    }

    uint32_t crc = miplay_crc32(ct, padded_len);
    out[0] = 0x00;
    out[1] = 0x07;
    out[2] = 0x01;
    out[3] = 0xE0;
    out[4] = (uint8_t)pad_len;
    put_be32(out + 5, crc);
    return (int)(9U + padded_len);
}

int miplay_safety_decrypt(const uint8_t *wire, size_t wire_len,
                          const uint8_t key[16], uint8_t iv[16],
                          miplay_aes_cbc_fn_t aes_fn,
                          uint8_t *out, size_t out_cap)
{
    if (!wire || !key || !iv || !aes_fn || !out) {
        return -1;
    }
    if (wire_len < 9 || wire[0] != 0x00 || wire[1] != 0x07 || wire[2] != 0x01) {
        return -1;
    }
    uint8_t flags = wire[3];
    if ((flags & 0x80U) == 0) {
        return -1;
    }
    uint8_t pad_len = (flags & 0x40U) ? wire[4] : 0;
    uint32_t expected_crc = get_be32(wire + 5);
    const uint8_t *ct = wire + 9;
    size_t ct_len = wire_len - 9;

    if (ct_len == 0 || (ct_len % 16U) != 0 || pad_len > ct_len || ct_len > out_cap) {
        return -1;
    }
    if (miplay_crc32(ct, ct_len) != expected_crc) {
        return -1;
    }

    uint8_t iv_copy[16];
    memcpy(iv_copy, iv, 16);
    if (aes_fn(false, key, iv_copy, ct, out, ct_len) != 0) {
        return -1;
    }

    size_t pt_len = ct_len - pad_len;
    for (size_t i = pt_len; i < ct_len; i++) {
        if (out[i] != 0) {
            return -1; /* Wrong key/IV: zero padding failed */
        }
    }
    memcpy(iv, iv_copy, 16);
    return (int)pt_len;
}

size_t miplay_safety_envelope(bool is_ack, const uint8_t *payload, size_t payload_len,
                              uint8_t *out, size_t out_cap)
{
    if (!payload || payload_len > 255U || !out || out_cap < 9U + payload_len) {
        return 0;
    }
    const char *tag = is_ack ? "ack" : "cmd";
    out[0] = 3;
    memcpy(out + 1, tag, 3);
    /* Little-endian uint32(30) */
    out[4] = 30;
    out[5] = 0;
    out[6] = 0;
    out[7] = 0;
    out[8] = (uint8_t)payload_len;
    memcpy(out + 9, payload, payload_len);
    return 9U + payload_len;
}

void miplay_map_digits_to_alpha(const char *src, char *dst, size_t dst_size)
{
    if (!src || !dst || dst_size == 0) {
        return;
    }
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < dst_size; i++) {
        char c = src[i];
        if (c >= '0' && c <= '9') {
            dst[i] = (char)('a' + (c - '0'));
        } else {
            dst[i] = c;
        }
    }
    dst[i] = '\0';
}

static void encode_octet_digits(uint8_t val, char *out, size_t out_cap)
{
    char tmp[8];
    snprintf(tmp, sizeof(tmp), "%u", (unsigned)val);
    size_t i = 0;
    for (; tmp[i] != '\0' && i + 1 < out_cap; i++) {
        out[i] = (char)('#' + (tmp[i] - '0'));
    }
    out[i] = '\0';
}

void miplay_encode_debug_ip(const uint8_t ip4[4], char *dst, size_t dst_size)
{
    char s1[8], s2[8];
    encode_octet_digits(ip4[1], s1, sizeof(s1));
    encode_octet_digits(ip4[2], s2, sizeof(s2));
    snprintf(dst, dst_size, "%u.%s.%s.%u",
             (unsigned)ip4[0], s1, s2, (unsigned)ip4[3]);
}

size_t miplay_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap)
{
    static const char B64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = ((in_len + 2U) / 3U) * 4U;
    if (!in || !out || out_cap < need + 1U) {
        return 0;
    }
    size_t o = 0;
    for (size_t i = 0; i < in_len; i += 3U) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1U < in_len) v |= ((uint32_t)in[i + 1U]) << 8;
        if (i + 2U < in_len) v |= (uint32_t)in[i + 2U];

        out[o++] = B64[(v >> 18) & 63U];
        out[o++] = B64[(v >> 12) & 63U];
        out[o++] = (i + 1U < in_len) ? B64[(v >> 6) & 63U] : '=';
        out[o++] = (i + 2U < in_len) ? B64[v & 63U] : '=';
    }
    out[o] = '\0';
    return o;
}

static const uint32_t ADTS_RATES[13] = {
    96000, 88200, 64000, 48000, 44100, 32000,
    24000, 22050, 16000, 12000, 11025, 8000, 7350
};

bool miplay_parse_adts_header(const uint8_t *buf, size_t len, miplay_adts_info_t *info)
{
    if (!buf || len < 7 || !info) {
        return false;
    }
    if (buf[0] != 0xFF || (buf[1] & 0xF6U) != 0xF0U) {
        return false;
    }
    uint8_t sr_idx = (uint8_t)((buf[2] >> 2) & 0x0FU);
    uint8_t ch_cfg = (uint8_t)(((buf[2] & 0x01U) << 2) | (buf[3] >> 6));
    uint8_t profile = (uint8_t)(((buf[2] >> 6) & 0x03U) + 1U);
    uint16_t flen = (uint16_t)(((uint16_t)(buf[3] & 0x03U) << 11) |
                               ((uint16_t)buf[4] << 3) |
                               ((uint16_t)(buf[5] >> 5)));
    if (sr_idx >= 13U || ch_cfg == 0 || flen < 7U || flen > 8191U) {
        return false;
    }
    info->sample_rate_hz = ADTS_RATES[sr_idx];
    info->channels = ch_cfg;
    info->profile = profile;
    info->frame_len = flen;
    return true;
}

void miplay_pes_decryptor_init(miplay_pes_decryptor_t *dec)
{
    if (dec) {
        memset(dec, 0, sizeof(*dec));
    }
}

void miplay_pes_decryptor_set_key(miplay_pes_decryptor_t *dec, const uint8_t key[16])
{
    if (!dec || !key) {
        return;
    }
    memcpy(dec->stream_key, key, 16);
    dec->has_key = true;
}

void miplay_pes_decrypt_ts(miplay_pes_decryptor_t *dec, uint8_t *ts_buf, size_t ts_len,
                           miplay_aes_cbc_fn_t aes_fn)
{
    if (!dec || !ts_buf || !aes_fn || !dec->has_key) {
        return;
    }
    for (size_t off = 0; off + 188U <= ts_len; off += 188U) {
        uint8_t *pkt = ts_buf + off;
        if (pkt[0] != 0x47) {
            continue;
        }
        uint16_t pid = (uint16_t)(((uint16_t)(pkt[1] & 0x1FU) << 8) | pkt[2]);
        if (pid != 0x1100U) {
            continue;
        }
        uint8_t afc = (uint8_t)((pkt[3] >> 4) & 0x03U);
        if (afc == 0 || afc == 2) {
            continue;
        }
        bool pusi = (pkt[1] & 0x40U) != 0;
        size_t pay_off = 4U + ((afc == 3U) ? (1U + (size_t)pkt[4]) : 0U);
        if (pay_off >= 188U) {
            continue;
        }
        size_t pay_len = 188U - pay_off;
        uint8_t *pay = pkt + pay_off;

        if (pusi) {
            if (pay_len < 9U || pay[0] != 0x00 || pay[1] != 0x00 ||
                pay[2] != 0x01 || pay[3] != 0xC0) {
                dec->remaining = 0;
                continue;
            }
            uint16_t pes_len = (uint16_t)(((uint16_t)pay[4] << 8) | pay[5]);
            size_t hdr_len = 9U + (size_t)pay[8];
            if (hdr_len > pay_len) {
                hdr_len = pay_len;
            }
            uint8_t flags = pay[7];
            bool iv_ok = false;
            if ((flags & 0x01U) && (9U + (size_t)pay[8] + 17U <= pay_len)) {
                size_t cursor = 9U + (size_t)pay[8];
                if (pay[cursor] & 0x80U) {
                    memcpy(dec->iv, pay + cursor + 1U, 16);
                    iv_ok = true;
                }
            }
            if (iv_ok) {
                dec->encrypted_pes_count++;
                int rem = (pes_len > 0) ? ((int)pes_len - (int)hdr_len + 6) : 256;
                if (rem < 0) rem = 0;
                if (rem > 256) rem = 256;
                dec->remaining = (uint16_t)rem;
            } else {
                dec->plain_pes_count++;
                dec->remaining = 0;
            }
            dec->pes_pay_off = (uint16_t)hdr_len;
        }

        if (dec->remaining > 0) {
            size_t start = pusi ? (size_t)dec->pes_pay_off : 0U;
            if (start >= pay_len) {
                continue;
            }
            size_t avail = pay_len - start;
            if (avail < 16U) {
                dec->remaining = 0;
                continue;
            }
            size_t n = (avail < dec->remaining) ? avail : dec->remaining;
            n -= (n % 16U);
            if (n > 0) {
                uint8_t *chunk = pay + start;
                if (aes_fn(false, dec->stream_key, dec->iv, chunk, chunk, n) == 0) {
                    dec->remaining = (uint16_t)(dec->remaining - n);
                } else {
                    dec->remaining = 0;
                }
            } else {
                dec->remaining = 0;
            }
        }
    }
}

size_t miplay_build_lan_5355_pkt(uint16_t tx_id, bool is_unicast,
                                 const char *inst_name, const char *lan_hostname,
                                 const uint8_t mac[6], const uint8_t ip4[4],
                                 uint32_t stable_id, const char *idhash,
                                 uint8_t *out, size_t out_cap)
{
    static const uint8_t SVC_QNAME[] = {
        11, '_', 'm', 'i', 'p', 'l', 'a', 'y', '_', 'l', 'a', 'n',
        4, '_', 't', 'c', 'p',
        5, 'l', 'o', 'c', 'a', 'l', 0
    };
    static const uint8_t LOCAL_TAIL[] = {5, 'l', 'o', 'c', 'a', 'l', 0};

    if (!inst_name || !lan_hostname || !mac || !ip4 || !idhash || !out || out_cap < 384U) {
        return 0;
    }

    size_t inst_len = strlen(inst_name);
    if (inst_len > 63U) inst_len = 63U;
    size_t host_len = strlen(lan_hostname);
    if (host_len > 63U) host_len = 63U;

    char txt_str[256];
    int tlen = snprintf(txt_str, sizeof(txt_str),
                        "appdata={\"supportLyra\":true,\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
                        "\"ID\":%lu,\"type\":3,\"idhash\":\"%s\",\"extraAbility\":0}",
                        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                        (unsigned long)stable_id, idhash);
    if (tlen <= 0 || tlen > 255) {
        return 0;
    }

    uint16_t rclass = 0x8001U;
    uint32_t ttl = is_unicast ? 10U : 60U;
    size_t pos = 0;

    /* DNS Header: 1 answer (PTR), 3 additionals (SRV, TXT, A) */
    put_be16(out + pos, tx_id); pos += 2;
    put_be16(out + pos, 0x8400U); pos += 2;
    put_be16(out + pos, 0); pos += 2;
    put_be16(out + pos, 1); pos += 2;
    put_be16(out + pos, 0); pos += 2;
    put_be16(out + pos, 3); pos += 2;

    /* PTR record */
    uint16_t svc_off = (uint16_t)pos;
    memcpy(out + pos, SVC_QNAME, sizeof(SVC_QNAME)); pos += sizeof(SVC_QNAME);
    put_be16(out + pos, 12); pos += 2; /* PTR */
    put_be16(out + pos, 1); pos += 2;  /* IN */
    put_be32(out + pos, ttl); pos += 4;
    put_be16(out + pos, (uint16_t)(1U + inst_len + 2U)); pos += 2;
    uint16_t inst_off = (uint16_t)pos;
    out[pos++] = (uint8_t)inst_len;
    memcpy(out + pos, inst_name, inst_len); pos += inst_len;
    put_be16(out + pos, (uint16_t)(0xC000U | svc_off)); pos += 2;

    /* SRV record */
    put_be16(out + pos, (uint16_t)(0xC000U | inst_off)); pos += 2;
    put_be16(out + pos, 33); pos += 2; /* SRV */
    put_be16(out + pos, rclass); pos += 2;
    put_be32(out + pos, ttl); pos += 4;
    put_be16(out + pos, (uint16_t)(6U + 1U + host_len + sizeof(LOCAL_TAIL))); pos += 2;
    put_be16(out + pos, 0); pos += 2;
    put_be16(out + pos, 0); pos += 2;
    put_be16(out + pos, MIPLAY_CTRL_PORT); pos += 2;
    uint16_t host_off = (uint16_t)pos;
    out[pos++] = (uint8_t)host_len;
    memcpy(out + pos, lan_hostname, host_len); pos += host_len;
    memcpy(out + pos, LOCAL_TAIL, sizeof(LOCAL_TAIL)); pos += sizeof(LOCAL_TAIL);

    /* TXT record */
    if (pos + 12U + 1U + (size_t)tlen + 16U > out_cap) {
        return 0;
    }
    put_be16(out + pos, (uint16_t)(0xC000U | inst_off)); pos += 2;
    put_be16(out + pos, 16); pos += 2; /* TXT */
    put_be16(out + pos, rclass); pos += 2;
    put_be32(out + pos, ttl); pos += 4;
    put_be16(out + pos, (uint16_t)(1U + (size_t)tlen)); pos += 2;
    out[pos++] = (uint8_t)tlen;
    memcpy(out + pos, txt_str, (size_t)tlen); pos += (size_t)tlen;

    /* A record */
    put_be16(out + pos, (uint16_t)(0xC000U | host_off)); pos += 2;
    put_be16(out + pos, 1); pos += 2; /* A */
    put_be16(out + pos, rclass); pos += 2;
    put_be32(out + pos, ttl); pos += 4;
    put_be16(out + pos, 4); pos += 2;
    memcpy(out + pos, ip4, 4); pos += 4;

    return pos;
}

void miplay_pause_debounce_init(miplay_pause_debounce_t *db, uint32_t hold_ms)
{
    if (!db) {
        return;
    }
    memset(db, 0, sizeof(*db));
    db->hold_ms = hold_ms;
}

bool miplay_pause_debounce_on_pause(miplay_pause_debounce_t *db, int64_t now_ms)
{
    if (!db || db->effective_paused) {
        return false;
    }
    if (!db->pending_pause) {
        db->pending_pause = true;
        db->pause_req_ms = now_ms;
    }
    return false;
}

bool miplay_pause_debounce_on_resume(miplay_pause_debounce_t *db, int64_t now_ms)
{
    (void)now_ms;
    if (!db) {
        return false;
    }
    db->pending_pause = false;
    if (db->effective_paused) {
        db->effective_paused = false;
        return true; /* Transitioned back to playing */
    }
    return false;
}

bool miplay_pause_debounce_poll(miplay_pause_debounce_t *db, int64_t now_ms)
{
    if (!db || !db->pending_pause || db->effective_paused) {
        return false;
    }
    if (now_ms - db->pause_req_ms >= (int64_t)db->hold_ms) {
        db->pending_pause = false;
        db->effective_paused = true;
        return true; /* Pause confirmed after hold window */
    }
    return false;
}
