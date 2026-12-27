#include "kabu_miplay.h"
#include "miplay_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_md5.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/aes.h"
#include "mbedtls/md.h"

static const char *TAG = "kabu_miplay";

#define RECEIVER_VERSION "2.1.5071614"

static const char SELECTION_JSON[] =
    "{\n\t\"aesIvType\": \"2\",\n\t\"aesKeyType\": \"1\",\n"
    "\t\"authAlgorithmType\": \"4\",\n\t\"authKeyType\": \"1\",\n"
    "\t\"integrityType\": \"1\",\n\t\"result\": \"0\" \n} \n";

static const uint8_t EMPTY_MEDIA_INFO_EX[] = {
    0x0B, 'm', 'e', 'd', 'i', 'a', 'I', 'n', 'f', 'o', 'E', 'x',
    0x16, 0x00, 0x00, 0x00, 0x0C, 0x06,
    'm', 'T', 'i', 't', 'l', 'e',
    0x14, 0x00, 0x00, 0x00, 0x00,
};

typedef struct {
    int sock;
    bool active;
    bool encrypted_ready;
    SemaphoreHandle_t send_lock;
    uint8_t aes_key[16];
    uint8_t enc_iv[16];
    uint8_t dec_iv[16];
    uint8_t auth_key[32];
    uint16_t notify_seq;
} mp_ctrl_session_t;

static volatile bool s_running = false;
static TaskHandle_t s_srv_task = NULL;
static volatile int s_client_tasks = 0;
static int s_srv_sock = -1;
static miplay_identity_t s_id;
static miplay_media_ctx_t s_mctx;
static volatile uint8_t s_volume = 60;
static mp_ctrl_session_t *s_active_sess = NULL;
static SemaphoreHandle_t s_sess_lock = NULL;

int miplay_mbedtls_aes_cbc(bool encrypt, const uint8_t key[16], uint8_t iv[16],
                           const uint8_t *in, uint8_t *out, size_t len)
{
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    int rc = encrypt ? mbedtls_aes_setkey_enc(&aes, key, 128)
                     : mbedtls_aes_setkey_dec(&aes, key, 128);
    if (rc == 0) {
        rc = mbedtls_aes_crypt_cbc(&aes, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                   len, iv, in, out);
    }
    mbedtls_aes_free(&aes);
    return (rc == 0) ? 0 : -1;
}

static bool tcp_send_all(int sock, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(sock, p + sent, len - sent, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                continue;
            }
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static void ctrl_send_plain(mp_ctrl_session_t *s, uint16_t cmd, uint16_t seq,
                            const uint8_t *payload, size_t plen)
{
    uint8_t hdr[9];
    hdr[0] = 0x24;
    hdr[1] = (uint8_t)(cmd >> 8);
    hdr[2] = (uint8_t)(cmd & 0xFFU);
    hdr[3] = (uint8_t)(seq >> 8);
    hdr[4] = (uint8_t)(seq & 0xFFU);
    hdr[5] = (uint8_t)(plen >> 24);
    hdr[6] = (uint8_t)((plen >> 16) & 0xFFU);
    hdr[7] = (uint8_t)((plen >> 8) & 0xFFU);
    hdr[8] = (uint8_t)(plen & 0xFFU);

    xSemaphoreTake(s->send_lock, portMAX_DELAY);
    if (tcp_send_all(s->sock, hdr, 9) && plen > 0 && payload) {
        tcp_send_all(s->sock, payload, plen);
    }
    xSemaphoreGive(s->send_lock);
}

static void ctrl_send_encrypted(mp_ctrl_session_t *s, uint16_t cmd, uint16_t seq,
                                const uint8_t *payload, size_t plen)
{
    uint8_t wire[1024];
    xSemaphoreTake(s->send_lock, portMAX_DELAY);
    int wlen = miplay_safety_encrypt(payload, plen, s->aes_key, s->enc_iv,
                                     miplay_mbedtls_aes_cbc, wire, sizeof(wire));
    if (wlen > 0) {
        uint8_t hdr[9];
        hdr[0] = 0x24;
        hdr[1] = (uint8_t)(cmd >> 8);
        hdr[2] = (uint8_t)(cmd & 0xFFU);
        hdr[3] = (uint8_t)(seq >> 8);
        hdr[4] = (uint8_t)(seq & 0xFFU);
        hdr[5] = (uint8_t)((uint32_t)wlen >> 24);
        hdr[6] = (uint8_t)(((uint32_t)wlen >> 16) & 0xFFU);
        hdr[7] = (uint8_t)(((uint32_t)wlen >> 8) & 0xFFU);
        hdr[8] = (uint8_t)((uint32_t)wlen & 0xFFU);
        if (tcp_send_all(s->sock, hdr, 9)) {
            tcp_send_all(s->sock, wire, (size_t)wlen);
        }
    }
    xSemaphoreGive(s->send_lock);
}

static uint16_t next_notify_seq(mp_ctrl_session_t *s)
{
    uint16_t v = s->notify_seq;
    s->notify_seq++;
    return v;
}

static size_t build_device_info_payload(uint8_t *out, size_t cap)
{
    const char *keys[] = {
        "alonePlayCapacity", "canAlonePlayCtrl", "canHeadsetCtrl", "canRevCtrl",
        "channel", "deviceId", "deviceType", "model",
        "needAblum", "needLrc", "needPos", "romVersion", "support"
    };
    const char *vals[] = {
        "0", "1", "0", "1",
        "", s_id.device_id, "4", "Android TV",
        "1", "1", "1", "", "audio"
    };
    size_t pos = 0;
    if (cap < 4) return 0;
    out[pos++] = 0x00;
    out[pos++] = 0x01;
    out[pos++] = 0x55;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        size_t kl = strlen(keys[i]);
        size_t vl = strlen(vals[i]);
        if (pos + 1 + kl + 3 + vl > cap) break;
        out[pos++] = (uint8_t)kl;
        memcpy(out + pos, keys[i], kl); pos += kl;
        out[pos++] = 0x0C;
        out[pos++] = (uint8_t)(vl >> 8);
        out[pos++] = (uint8_t)(vl & 0xFFU);
        if (vl > 0) {
            memcpy(out + pos, vals[i], vl); pos += vl;
        }
    }
    return pos;
}

static size_t build_empty_media_info_plain(uint8_t *out, size_t cap)
{
    const char *keys[] = {"id", "audioId", "title", "artist", "album", "coverUrl", "duration", "position", "state"};
    const char *vals[] = {"", "", "", "", "", "", "0", "0", "0"};
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        size_t kl = strlen(keys[i]);
        size_t vl = strlen(vals[i]);
        if (pos + 1 + kl + 3 + vl > cap) break;
        out[pos++] = (uint8_t)kl;
        memcpy(out + pos, keys[i], kl); pos += kl;
        out[pos++] = 0x04;
        out[pos++] = (uint8_t)(vl >> 8);
        out[pos++] = (uint8_t)(vl & 0xFFU);
        if (vl > 0) {
            memcpy(out + pos, vals[i], vl); pos += vl;
        }
    }
    return pos;
}

static void parse_json_str_field(const uint8_t *payload, size_t plen,
                                 const char *key, char *out, size_t out_cap)
{
    out[0] = '\0';
    const char *s = (const char *)payload;
    const char *brace = memchr(s, '{', plen);
    if (!brace) return;
    size_t rem = plen - (size_t)(brace - s);
    char *copy = malloc(rem + 1);
    if (!copy) return;
    memcpy(copy, brace, rem);
    copy[rem] = '\0';
    cJSON *root = cJSON_Parse(copy);
    free(copy);
    if (!root) return;
    cJSON *it = cJSON_GetObjectItem(root, key);
    if (cJSON_IsString(it) && it->valuestring) {
        strncpy(out, it->valuestring, out_cap - 1);
        out[out_cap - 1] = '\0';
    }
    cJSON_Delete(root);
}

static void parse_media_info_json(const uint8_t *payload, size_t plen)
{
    const char *brace = memchr(payload, '{', plen);
    if (!brace) return;
    size_t rem = plen - (size_t)((const uint8_t *)brace - payload);
    char *copy = malloc(rem + 1);
    if (!copy) return;
    memcpy(copy, brace, rem);
    copy[rem] = '\0';
    cJSON *root = cJSON_Parse(copy);
    free(copy);
    if (!root) return;

    cJSON *t = cJSON_GetObjectItem(root, "mTitle");
    cJSON *a = cJSON_GetObjectItem(root, "mArtist");
    cJSON *al = cJSON_GetObjectItem(root, "mAlbum");
    cJSON *dur = cJSON_GetObjectItem(root, "mDuration");
    cJSON *pos = cJSON_GetObjectItem(root, "mPosition");

    const char *title = cJSON_IsString(t) ? t->valuestring : NULL;
    const char *artist = cJSON_IsString(a) ? a->valuestring : NULL;
    const char *album = cJSON_IsString(al) ? al->valuestring : NULL;
    uint32_t d_ms = cJSON_IsNumber(dur) ? (uint32_t)dur->valuedouble : 0;
    uint32_t p_ms = cJSON_IsNumber(pos) ? (uint32_t)pos->valuedouble : 0;

    if (s_mctx.cfg.on_metadata && (title || artist || album || d_ms > 0)) {
        s_mctx.cfg.on_metadata(title, artist, album, d_ms, p_ms);
    }
    cJSON_Delete(root);
}

static void ctrl_client_task(void *arg)
{
    int sock = (int)(intptr_t)arg;
    __atomic_add_fetch(&s_client_tasks, 1, __ATOMIC_ACQ_REL);

    struct sockaddr_in laddr, paddr;
    socklen_t llen = sizeof(laddr), plen_sa = sizeof(paddr);
    getsockname(sock, (struct sockaddr *)&laddr, &llen);
    getpeername(sock, (struct sockaddr *)&paddr, &plen_sa);

    char lip[16], pip[16];
    inet_ntoa_r(laddr.sin_addr, lip, sizeof(lip));
    inet_ntoa_r(paddr.sin_addr, pip, sizeof(pip));
    uint16_t lport = ntohs(laddr.sin_port);
    uint16_t pport = ntohs(paddr.sin_port);

    char raw_seed[64], mapped[64];
    snprintf(raw_seed, sizeof(raw_seed), "%s%u%s%u", lip, lport, pip, pport);
    miplay_map_digits_to_alpha(raw_seed, mapped, sizeof(mapped));

    md5_context_t md5;
    uint8_t dig[16];
    esp_rom_md5_init(&md5);
    esp_rom_md5_update(&md5, (const uint8_t *)mapped, strlen(mapped));
    esp_rom_md5_final(dig, &md5);

    mp_ctrl_session_t *sess = calloc(1, sizeof(mp_ctrl_session_t));
    uint8_t *rx_buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *dec_buf = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sess || !rx_buf || !dec_buf) {
        free(sess);
        free(rx_buf);
        free(dec_buf);
        close(sock);
        __atomic_sub_fetch(&s_client_tasks, 1, __ATOMIC_ACQ_REL);
        vTaskDelete(NULL);
        return;
    }

    sess->sock = sock;
    sess->active = true;
    sess->send_lock = xSemaphoreCreateMutex();
    sess->notify_seq = 8;

    char auth_hex[33];
    for (int i = 0; i < 16; i++) {
        snprintf(auth_hex + i * 2, 3, "%02x", dig[i]);
    }
    memcpy(sess->auth_key, auth_hex, 32);
    memcpy(sess->aes_key, auth_hex, 16);
    memcpy(sess->enc_iv, sess->aes_key, 16);
    memcpy(sess->dec_iv, sess->aes_key, 16);

    uint8_t rnd[16];
    char my_auth_msg[33];
    esp_fill_random(rnd, sizeof(rnd));
    for (int i = 0; i < 16; i++) snprintf(my_auth_msg + i * 2, 3, "%02x", rnd[i]);

    bool auth_challenge_sent = false;
    bool has_pending_ack = false;
    char pending_ack_hex[65] = {0};
    uint16_t pending_ack_seq = 0;
    bool authenticated = false;

    miplay_pause_debounce_t pause_db;
    miplay_pause_debounce_init(&pause_db, 250);

    struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int nodelay = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    int ka = 1, ka_idle = 10, ka_intvl = 3, ka_cnt = 3;
    setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &ka, sizeof(ka));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &ka_idle, sizeof(ka_idle));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &ka_intvl, sizeof(ka_intvl));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &ka_cnt, sizeof(ka_cnt));

    /* Step 1: immediately send DEVICE_ID (0x0028, seq=4) */
    ctrl_send_plain(sess, 0x0028, 4, (const uint8_t *)s_id.did_str, strlen(s_id.did_str));

    size_t rx_len = 0;
    int64_t last_rx_ms = esp_timer_get_time() / 1000LL;
    while (s_running) {
        int64_t now_ms = esp_timer_get_time() / 1000LL;
        if (miplay_pause_debounce_poll(&pause_db, now_ms)) {
            if (s_mctx.cfg.audio_set_mute) s_mctx.cfg.audio_set_mute(true);
            if (s_mctx.cfg.on_playback_state) {
                s_mctx.cfg.on_playback_state(true, false, "AAC-LC (MiPlay)", 48000);
            }
        }

        int64_t idle_limit_ms = authenticated ? 45000LL : 15000LL;
        if (now_ms - last_rx_ms >= idle_limit_ms) {
            ESP_LOGW(TAG, "Control session idle %lld ms (%s); closing stale peer %s:%u",
                     (long long)(now_ms - last_rx_ms),
                     authenticated ? "auth" : "probe", pip, pport);
            break;
        }

        if (rx_len < 16384U) {
            ssize_t n = recv(sock, rx_buf + rx_len, 16384U - rx_len, 0);
            if (n == 0) {
                break;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                    continue;
                }
                break;
            }
            last_rx_ms = esp_timer_get_time() / 1000LL;
            rx_len += (size_t)n;
        }

        while (rx_len >= 9U) {
            if (rx_buf[0] != 0x24) {
                uint8_t *nxt = memchr(rx_buf + 1, 0x24, rx_len - 1);
                if (nxt) {
                    size_t skip = (size_t)(nxt - rx_buf);
                    memmove(rx_buf, nxt, rx_len - skip);
                    rx_len -= skip;
                } else {
                    rx_len = 0;
                }
                continue;
            }
            uint8_t outer = rx_buf[1];
            uint16_t cmd = (uint16_t)(((uint16_t)rx_buf[1] << 8) | rx_buf[2]);
            uint16_t seq = (uint16_t)(((uint16_t)rx_buf[3] << 8) | rx_buf[4]);
            uint32_t wlen = ((uint32_t)rx_buf[5] << 24) | ((uint32_t)rx_buf[6] << 16) |
                            ((uint32_t)rx_buf[7] << 8) | rx_buf[8];
            if ((outer != 0x00 && outer != 0x04 && outer != 0x14) || wlen > 8192U) {
                memmove(rx_buf, rx_buf + 1, rx_len - 1);
                rx_len -= 1;
                continue;
            }
            if (rx_len < 9U + wlen) {
                break;
            }

            const uint8_t *pl = rx_buf + 9;
            size_t plen = wlen;
            bool was_enc = false;

            if (plen >= 9U && pl[0] == 0x00 && pl[1] == 0x07 && pl[2] == 0x01 && pl[3] == 0xE0) {
                int dl = miplay_safety_decrypt(pl, plen, sess->aes_key, sess->dec_iv,
                                               miplay_mbedtls_aes_cbc, dec_buf, 8192);
                if (dl >= 0) {
                    pl = dec_buf;
                    plen = (size_t)dl;
                    was_enc = true;
                }
            }

            if (outer == 0x14) {
                if (cmd == 0x1400) {
                    uint8_t env[256];
                    size_t el = miplay_safety_envelope(true, (const uint8_t *)SELECTION_JSON,
                                                       strlen(SELECTION_JSON), env, sizeof(env));
                    ctrl_send_plain(sess, 0x1401, seq, env, el);
                    if (!auth_challenge_sent) {
                        char cj[128];
                        int cn = snprintf(cj, sizeof(cj), "{\n\t\"authMsg\": \"%s\" \n} \n", my_auth_msg);
                        el = miplay_safety_envelope(false, (const uint8_t *)cj, (size_t)cn, env, sizeof(env));
                        ctrl_send_encrypted(sess, 0x1402, 0, env, el);
                        auth_challenge_sent = true;
                    }
                } else if (cmd == 0x1402 && was_enc) {
                    char pmsg[96];
                    parse_json_str_field(pl, plen, "authMsg", pmsg, sizeof(pmsg));
                    if (pmsg[0]) {
                        uint8_t hdig[32];
                        const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
                        mbedtls_md_hmac(md, sess->auth_key, 32, (const uint8_t *)pmsg, strlen(pmsg), hdig);
                        for (int i = 0; i < 32; i++) snprintf(pending_ack_hex + i * 2, 3, "%02x", hdig[i]);
                        pending_ack_seq = seq;
                        has_pending_ack = true;
                    }
                } else if (cmd == 0x1403 && was_enc) {
                    char pack[96];
                    parse_json_str_field(pl, plen, "authMsgAck", pack, sizeof(pack));
                    uint8_t edig[32];
                    char exp_hex[65];
                    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
                    mbedtls_md_hmac(md, sess->auth_key, 32,
                                    (const uint8_t *)my_auth_msg, strlen(my_auth_msg), edig);
                    for (int i = 0; i < 32; i++) snprintf(exp_hex + i * 2, 3, "%02x", edig[i]);

                    if (strcmp(pack, exp_hex) == 0) {
                        authenticated = true;
                        sess->encrypted_ready = true;
                        xSemaphoreTake(s_sess_lock, portMAX_DELAY);
                        s_active_sess = sess;
                        xSemaphoreGive(s_sess_lock);

                        if (has_pending_ack) {
                            char aj[192];
                            int an = snprintf(aj, sizeof(aj),
                                              "{\n\t\"authMsgAck\": \"%s\",\n\t\"result\": \"0\" \n} \n",
                                              pending_ack_hex);
                            uint8_t env[256];
                            size_t el = miplay_safety_envelope(true, (const uint8_t *)aj,
                                                               (size_t)an, env, sizeof(env));
                            ctrl_send_encrypted(sess, 0x1403, pending_ack_seq, env, el);
                        }
                        ctrl_send_encrypted(sess, 0x0022, next_notify_seq(sess),
                                            EMPTY_MEDIA_INFO_EX, sizeof(EMPTY_MEDIA_INFO_EX));
                        ESP_LOGI(TAG, "Mutual SafetyAuth verified (%s:%u)", pip, pport);
                    } else {
                        ESP_LOGW(TAG, "SafetyAuth HMAC mismatch from %s", pip);
                        rx_len = 0;
                        goto close_client;
                    }
                }
            } else if (outer == 0x00) {
                switch (cmd) {
                case 0x0036: {
                    char ver[32];
                    int vn = snprintf(ver, sizeof(ver), "%s", RECEIVER_VERSION);
                    ctrl_send_plain(sess, 0x0037, seq, (const uint8_t *)ver, (size_t)vn + 1U);
                    break;
                }
                case 0x0029: {
                    static const uint8_t M_MODE[] = {0x04, 'm', 'o', 'd', 'e', 0x03, 0x02};
                    static const uint8_t M_STATE[] = {0x05, 's', 't', 'a', 't', 'e', 0x03, 0x00};
                    uint8_t em[256];
                    size_t eml = build_empty_media_info_plain(em, sizeof(em));
                    ctrl_send_plain(sess, 0x0022, 5, M_MODE, sizeof(M_MODE));
                    ctrl_send_plain(sess, 0x0022, 6, em, eml);
                    ctrl_send_plain(sess, 0x0022, 7, M_STATE, sizeof(M_STATE));
                    break;
                }
                case 0x001A:
                    ctrl_send_encrypted(sess, 0x001B, seq, NULL, 0);
                    break;
                case 0x001E: {
                    uint8_t di[384];
                    size_t dil = build_device_info_payload(di, sizeof(di));
                    ctrl_send_encrypted(sess, 0x001F, seq, di, dil);
                    break;
                }
                case 0x000C: {
                    if (plen >= 4U) {
                        uint32_t v = ((uint32_t)pl[0] << 24) | ((uint32_t)pl[1] << 16) |
                                     ((uint32_t)pl[2] << 8) | pl[3];
                        if (v > 100U) v = 100U;
                        s_volume = (uint8_t)v;
                        if (s_mctx.cfg.audio_set_volume) s_mctx.cfg.audio_set_volume(s_volume);
                        if (s_mctx.cfg.on_volume_changed) s_mctx.cfg.on_volume_changed(s_volume, false);
                    }
                    uint8_t ack[5] = {0, 0, 0, 0, s_volume};
                    ctrl_send_encrypted(sess, 0x000D, seq, ack, sizeof(ack));
                    uint8_t nb[12] = {0x06, 'v', 'o', 'l', 'u', 'm', 'e', 0x07, 0, 0, 0, s_volume};
                    ctrl_send_encrypted(sess, 0x0022, next_notify_seq(sess), nb, sizeof(nb));
                    break;
                }
                case 0x000E: {
                    uint8_t ack[5] = {0, 0, 0, 0, s_volume};
                    ctrl_send_encrypted(sess, 0x000F, seq, ack, sizeof(ack));
                    break;
                }
                case 0x006C: {
                    char sk[32], siv[32];
                    parse_json_str_field(pl, plen, "streamKey", sk, sizeof(sk));
                    parse_json_str_field(pl, plen, "streamIV", siv, sizeof(siv));
                    if (strlen(sk) >= 16 && strlen(siv) >= 16) {
                        xSemaphoreTake(s_mctx.lock, portMAX_DELAY);
                        memcpy(s_mctx.stream_key, sk, 16);
                        memcpy(s_mctx.stream_iv, siv, 16);
                        s_mctx.has_stream_key = true;
                        xSemaphoreGive(s_mctx.lock);
                        ESP_LOGI(TAG, "SetMirrorKey received");
                    }
                    uint8_t ok = 0;
                    ctrl_send_encrypted(sess, 0x006D, seq, &ok, 1);
                    break;
                }
                case 0x0000: { /* OPEN_DEVICE -> wfd://<ip>:<port> */
                    uint8_t ack[5] = {0, 0, 0, 0, 0};
                    ctrl_send_encrypted(sess, 0x0001, seq, ack, sizeof(ack));
                    ctrl_send_encrypted(sess, 0x0022, next_notify_seq(sess),
                                        EMPTY_MEDIA_INFO_EX, sizeof(EMPTY_MEDIA_INFO_EX));
                    /* Find "wfd://" inside binary payload */
                    for (size_t i = 0; i + 6 < plen; i++) {
                        if (memcmp(pl + i, "wfd://", 6) == 0) {
                            char url[96];
                            size_t ul = 0;
                            while (i + 6 + ul < plen && pl[i + 6 + ul] != 0 && ul + 1 < sizeof(url)) {
                                url[ul] = (char)pl[i + 6 + ul];
                                ul++;
                            }
                            url[ul] = '\0';
                            char host[48] = {0};
                            uint16_t port = 8554;
                            char *colon = strchr(url, ':');
                            char *slash = strchr(url, '/');
                            if (slash) *slash = '\0';
                            if (colon && (!slash || colon < slash)) {
                                *colon = '\0';
                                port = (uint16_t)atoi(colon + 1);
                            }
                            strncpy(host, url, sizeof(host) - 1);
                            ESP_LOGI(TAG, "OPEN_DEVICE -> RTSP %s:%u", host, port);
                            miplay_rtsp_launch(&s_mctx, host, port, sess->auth_key);
                            break;
                        }
                    }
                    break;
                }
                case 0x0002: /* CLOSE / STOP */
                    miplay_rtsp_stop_all(&s_mctx);
                    ctrl_send_encrypted(sess, 0x0003, seq, NULL, 0);
                    break;
                case 0x0004: /* PAUSE (debounced to ignore track-skip burst) */
                    miplay_pause_debounce_on_pause(&pause_db, esp_timer_get_time() / 1000LL);
                    ctrl_send_encrypted(sess, 0x0005, seq, NULL, 0);
                    break;
                case 0x0006: /* RESUME */
                    if (miplay_pause_debounce_on_resume(&pause_db, esp_timer_get_time() / 1000LL)) {
                        if (s_mctx.cfg.audio_set_mute) s_mctx.cfg.audio_set_mute(false);
                        if (s_mctx.cfg.on_playback_state) {
                            s_mctx.cfg.on_playback_state(true, true, "AAC-LC (MiPlay)", 48000);
                        }
                    }
                    ctrl_send_encrypted(sess, 0x0007, seq, NULL, 0);
                    break;
                case 0x0012:
                    parse_media_info_json(pl, plen);
                    ctrl_send_encrypted(sess, 0x0013, seq, NULL, 0);
                    break;
                case 0x0014:
                    ctrl_send_encrypted(sess, 0x0022, next_notify_seq(sess),
                                        EMPTY_MEDIA_INFO_EX, sizeof(EMPTY_MEDIA_INFO_EX));
                    break;
                case 0x0034: {
                    uint8_t ack[5] = {0, 0, 0, 0, 1};
                    ctrl_send_encrypted(sess, 0x0035, seq, ack, sizeof(ack));
                    break;
                }
                case 0x0040:
                    ctrl_send_encrypted(sess, 0x0041, seq, NULL, 0);
                    break;
                case 0x0056:
                    if (plen >= 8U && s_mctx.cfg.on_metadata) {
                        uint64_t pos_ms = 0;
                        for (int i = 0; i < 8; i++) pos_ms = (pos_ms << 8) | pl[i];
                        s_mctx.cfg.on_metadata(NULL, NULL, NULL, 0, (uint32_t)pos_ms);
                    }
                    ctrl_send_encrypted(sess, 0x0057, seq, NULL, 0);
                    break;
                case 0x0058:
                    ctrl_send_encrypted(sess, 0x0059, seq, NULL, 0);
                    break;
                case 0x005E:
                    ctrl_send_encrypted(sess, 0x005F, seq, NULL, 0);
                    break;
                default:
                    break;
                }
            }

            size_t consumed = 9U + wlen;
            if (rx_len > consumed) {
                memmove(rx_buf, rx_buf + consumed, rx_len - consumed);
            }
            rx_len -= consumed;
        }
    }

close_client:
    xSemaphoreTake(s_sess_lock, portMAX_DELAY);
    if (s_active_sess == sess) {
        s_active_sess = NULL;
    }
    xSemaphoreGive(s_sess_lock);

    /* Only stop active RTSP stream if an authenticated control session closed (ignore idle probes). */
    if (authenticated) {
        miplay_rtsp_stop_all(&s_mctx);
        if (s_mctx.cfg.on_volume_changed) {
            s_mctx.cfg.on_volume_changed(s_volume, true);
        }
    }

    close(sock);
    vSemaphoreDelete(sess->send_lock);
    free(sess);
    free(rx_buf);
    free(dec_buf);
    __atomic_sub_fetch(&s_client_tasks, 1, __ATOMIC_ACQ_REL);
    vTaskDelete(NULL);
}

static void ctrl_server_task(void *arg)
{
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv < 0) {
        ESP_LOGE(TAG, "TCP 8899 socket failed");
        s_srv_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    int reuse = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct timeval tv = {.tv_sec = 0, .tv_usec = 300000};
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MIPLAY_CTRL_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 4) != 0) {
        ESP_LOGE(TAG, "TCP 8899 bind/listen failed: errno=%d", errno);
        close(srv);
        s_srv_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    s_srv_sock = srv;
    ESP_LOGI(TAG, "MiPlay TCP :%u control listener ready", MIPLAY_CTRL_PORT);

    while (s_running) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int cs = accept(srv, (struct sockaddr *)&peer, &plen);
        if (cs < 0) {
            continue;
        }
        if (xTaskCreatePinnedToCore(ctrl_client_task, "mp_ctrl", 6144,
                                    (void *)(intptr_t)cs, 6, NULL, 0) != pdPASS) {
            close(cs);
        }
    }

    close(srv);
    s_srv_sock = -1;
    s_srv_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t kabu_miplay_start(const kabu_miplay_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_running) {
        return ESP_OK;
    }

    if (!s_sess_lock) {
        s_sess_lock = xSemaphoreCreateMutex();
    }
    if (!s_mctx.lock) {
        s_mctx.lock = xSemaphoreCreateMutex();
    }
    if (!s_sess_lock || !s_mctx.lock) {
        return ESP_ERR_NO_MEM;
    }

    s_mctx.cfg = *cfg;
    s_mctx.has_stream_key = false;
    s_volume = cfg->initial_volume_percent;

    miplay_identity_build(&s_id, cfg->mac, cfg->local_ip_be, cfg->device_name);

    if (cfg->audio_set_rate) {
        cfg->audio_set_rate(48000);
    }
    if (cfg->audio_flush) {
        cfg->audio_flush();
    }

    s_running = true;
    esp_err_t err = miplay_discovery_start(&s_id, cfg);
    if (err != ESP_OK) {
        s_running = false;
        return err;
    }

    if (xTaskCreatePinnedToCore(ctrl_server_task, "mp_srv", 4096, NULL, 5, &s_srv_task, 0) != pdPASS) {
        kabu_miplay_stop();
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "MiPlay started ('%s', inst='%s', id='%s', IP=%s)",
             s_id.display_name, s_id.inst_name, s_id.device_id, s_id.ip_str);
    return ESP_OK;
}

void kabu_miplay_stop(void)
{
    if (!s_running) {
        return;
    }
    ESP_LOGI(TAG, "Stopping MiPlay engine...");
    s_running = false;

    /* 1. Unregister mDNS + stop UDP 5355 first. */
    miplay_discovery_stop(&s_mctx.cfg);

    /* 2. Stop RTSP stream & AAC decoder and mute output cleanly. */
    if (s_mctx.cfg.audio_set_mute) {
        s_mctx.cfg.audio_set_mute(true);
    }
    miplay_rtsp_stop_all(&s_mctx);
    if (s_mctx.cfg.audio_flush) {
        s_mctx.cfg.audio_flush();
    }

    /* 3. Wait for TCP 8899 listener & active control clients to exit. */
    for (int i = 0; i < 40 && (s_srv_task != NULL || __atomic_load_n(&s_client_tasks, __ATOMIC_ACQUIRE) > 0); i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }

    if (s_mctx.cfg.on_playback_state) {
        s_mctx.cfg.on_playback_state(false, false, "", 48000);
    }
    ESP_LOGI(TAG, "MiPlay stopped cleanly");
}

bool kabu_miplay_is_running(void)
{
    return s_running;
}

void kabu_miplay_update_name(const char *device_name)
{
    if (!device_name || !device_name[0]) {
        return;
    }
    if (!s_running) {
        return;
    }
    kabu_miplay_config_t cfg = s_mctx.cfg;
    cfg.device_name = device_name;
    miplay_discovery_stop(&cfg);
    miplay_identity_build(&s_id, cfg.mac, cfg.local_ip_be, device_name);
    miplay_discovery_start(&s_id, &cfg);
}

void kabu_miplay_set_volume_percent(uint8_t percent)
{
    if (percent > 100U) percent = 100U;
    s_volume = percent;
    if (!s_sess_lock) {
        return;
    }
    xSemaphoreTake(s_sess_lock, portMAX_DELAY);
    mp_ctrl_session_t *s = s_active_sess;
    if (s && s->encrypted_ready) {
        uint8_t nb[12] = {0x06, 'v', 'o', 'l', 'u', 'm', 'e', 0x07, 0, 0, 0, s_volume};
        ctrl_send_encrypted(s, 0x0022, next_notify_seq(s), nb, sizeof(nb));
    }
    xSemaphoreGive(s_sess_lock);
}
