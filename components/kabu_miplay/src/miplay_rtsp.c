#include "miplay_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decoder/esp_audio_dec.h"
#include "decoder/impl/esp_aac_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"

static const char *TAG = "mp_rtsp";

#define RECEIVER_VERSION "2.1.5071614"

static const char WFD_CAPS[] =
    "wfd_audio_codecs_v2: 15 3 3\r\n"
    "wfd_video_formats: none\r\n"
    "wfd_video_enctype: none\r\n"
    "wfd_video_gamuttype: none\r\n"
    "wfd_video_bitrate: none\r\n"
    "wfd_current_video_info: none\r\n"
    "wfd_client_rtp_ports: RTP/AVP/TCP;interleaved mode=play\r\n"
    "miplay_support_image: none\r\n"
    "wfd_standby_resume_capability: supported\r\n"
    "wfd_content_SP_protection: 4 1 256 3 1 1 0 0\r\n"
    "wfd_support_secure_win:enable\r\n"
    "device_info: -1 -1 -1 -1 -1 -1 -1\r\n";

typedef struct {
    miplay_media_ctx_t *mctx;
    char host[48];
    uint16_t port;
    uint8_t auth_key[32];
    uint32_t gen;
} rtsp_args_t;

typedef struct {
    int sock;
    miplay_media_ctx_t *mctx;
    uint32_t gen;
} drain_args_t;

static volatile int s_active_rtsp_tasks = 0;

static int connect_with_timeout(const char *host, uint16_t port, int timeout_ms)
{
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        return -1;
    }
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_aton(host, &addr.sin_addr) == 0) {
        close(sock);
        return -1;
    }

    int rc = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(sock);
        return -1;
    }
    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
        if (select(sock + 1, NULL, &wfds, NULL, &tv) <= 0) {
            close(sock);
            return -1;
        }
        int so_err = 0;
        socklen_t len = sizeof(so_err);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &len) != 0 || so_err != 0) {
            close(sock);
            return -1;
        }
    }

    fcntl(sock, F_SETFL, flags);
    int nodelay = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    int ka = 1, ka_idle = 10, ka_intvl = 3, ka_cnt = 3;
    setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &ka, sizeof(ka));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &ka_idle, sizeof(ka_idle));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &ka_intvl, sizeof(ka_intvl));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &ka_cnt, sizeof(ka_cnt));
    struct timeval rtv = {.tv_sec = 0, .tv_usec = 500000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &rtv, sizeof(rtv));
    return sock;
}

static bool send_all(int sock, const void *buf, size_t len)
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

static bool recv_exact_gen(int sock, uint8_t *dst, size_t len, miplay_media_ctx_t *mctx, uint32_t gen)
{
    size_t got = 0;
    while (got < len && mctx->generation == gen) {
        ssize_t n = recv(sock, dst + got, len - got, 0);
        if (n == 0) {
            return false;
        }
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                continue;
            }
            return false;
        }
        got += (size_t)n;
    }
    return got == len;
}

static void drain_image_task(void *arg)
{
    drain_args_t *da = (drain_args_t *)arg;
    uint8_t tmp[512];
    while (da->mctx->generation == da->gen) {
        ssize_t n = recv(da->sock, tmp, sizeof(tmp), 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            break;
        }
    }
    close(da->sock);
    free(da);
    vTaskDelete(NULL);
}

static const char *find_header_value(const char *hdr, const char *key, char *out, size_t out_cap)
{
    size_t klen = strlen(key);
    const char *p = hdr;
    while (*p) {
        const char *eol = strstr(p, "\r\n");
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        if (llen >= klen && strncasecmp(p, key, klen) == 0) {
            const char *v = p + klen;
            while (v < p + llen && (*v == ' ' || *v == '\t')) {
                v++;
            }
            size_t vlen = (size_t)((p + llen) - v);
            if (vlen >= out_cap) vlen = out_cap - 1;
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return out;
        }
        if (!eol) break;
        p = eol + 2;
    }
    return NULL;
}

static void hmac_sha256_hex(const uint8_t *key, size_t klen,
                            const uint8_t *msg, size_t mlen,
                            char out_hex[65])
{
    uint8_t dig[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    mbedtls_md_hmac(md, key, klen, msg, mlen, dig);
    for (int i = 0; i < 32; i++) {
        snprintf(out_hex + i * 2, 3, "%02x", dig[i]);
    }
}

static void send_rtsp_200(int sock, int cseq, const char *body)
{
    char resp[1024];
    int n;
    if (body && body[0]) {
        n = snprintf(resp, sizeof(resp),
                     "RTSP/1.0 200 OK\r\nCSeq: %d\r\nContent-Length: %u\r\n\r\n%s",
                     cseq, (unsigned)strlen(body), body);
    } else {
        n = snprintf(resp, sizeof(resp), "RTSP/1.0 200 OK\r\nCSeq: %d\r\n\r\n", cseq);
    }
    if (n > 0) {
        send_all(sock, resp, (size_t)n);
    }
}

static int read_rtsp_msg(int sock, char *buf, size_t cap, size_t *blen,
                         char *hdr_out, size_t hdr_cap,
                         char *body_out, size_t body_cap,
                         miplay_media_ctx_t *mctx, uint32_t gen)
{
    while (mctx->generation == gen) {
        /* Skip any interleaved '$' frames if present on control channel during setup */
        while (*blen >= 4 && buf[0] == '$') {
            uint16_t rlen = (uint16_t)(((uint8_t)buf[2] << 8) | (uint8_t)buf[3]);
            if (*blen < (size_t)(4 + rlen)) {
                break;
            }
            memmove(buf, buf + 4 + rlen, *blen - (4 + rlen));
            *blen -= (size_t)(4 + rlen);
        }

        buf[*blen] = '\0';
        char *sep = strstr(buf, "\r\n\r\n");
        if (sep) {
            size_t hlen = (size_t)(sep - buf) + 4U;
            if (hlen >= hdr_cap) return -1;
            memcpy(hdr_out, buf, hlen);
            hdr_out[hlen] = '\0';

            char cl_str[16];
            int clen = 0;
            if (find_header_value(hdr_out, "Content-Length:", cl_str, sizeof(cl_str))) {
                clen = atoi(cl_str);
                if (clen < 0) clen = 0;
            }
            size_t total = hlen + (size_t)clen;
            if (*blen >= total) {
                size_t copy_b = (size_t)clen;
                if (copy_b >= body_cap) copy_b = body_cap - 1;
                if (copy_b > 0) {
                    memcpy(body_out, buf + hlen, copy_b);
                }
                body_out[copy_b] = '\0';
                memmove(buf, buf + total, *blen - total);
                *blen -= total;
                return 1;
            }
        }

        if (*blen + 1 >= cap) {
            *blen = 0;
            return -1;
        }
        ssize_t n = recv(sock, buf + *blen, cap - 1 - *blen, 0);
        if (n == 0) return -1;
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return 0; /* timeout tick */
            }
            return -1;
        }
        *blen += (size_t)n;
    }
    return -1;
}

static void rtsp_client_task(void *arg)
{
    rtsp_args_t *ra = (rtsp_args_t *)arg;
    miplay_media_ctx_t *mctx = ra->mctx;
    uint32_t gen = ra->gen;
    __atomic_add_fetch(&s_active_rtsp_tasks, 1, __ATOMIC_ACQ_REL);

    int rtsp_sock = -1;
    int multi_sock = -1;
    uint16_t image_port = 0;
    uint16_t multi_port = 0;
    void *aac_dec = NULL;
    uint8_t *adts_buf = NULL;
    uint8_t *rtp_buf = NULL;
    uint8_t *pcm_buf = NULL;

    for (int attempt = 0; attempt < 3 && mctx->generation == gen; attempt++) {
        rtsp_sock = connect_with_timeout(ra->host, ra->port, 2500);
        if (rtsp_sock >= 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    if (rtsp_sock < 0) {
        ESP_LOGW(TAG, "RTSP connect to %s:%u failed", ra->host, ra->port);
        goto cleanup;
    }
    ESP_LOGI(TAG, "RTSP connected to %s:%u (gen=%lu)", ra->host, ra->port, (unsigned long)gen);

    char rbuf[2048];
    size_t rlen = 0;
    char hdr[1024];
    char body[1024];
    char pres_url[128];
    snprintf(pres_url, sizeof(pres_url), "rtsp://%s/wfd1.0/streamid=0", ra->host);
    char session_id[64] = {0};

    int cseq = 1;
    int cseq_setup = 0;
    int cseq_play = 0;
    bool sent_options = false;
    int rtsp_state = 0;
    int64_t deadline = esp_timer_get_time() + 25000000LL;

    while (mctx->generation == gen && rtsp_state < 2) {
        if (esp_timer_get_time() > deadline) {
            ESP_LOGW(TAG, "RTSP handshake timeout");
            goto cleanup;
        }
        int rr = read_rtsp_msg(rtsp_sock, rbuf, sizeof(rbuf), &rlen,
                               hdr, sizeof(hdr), body, sizeof(body), mctx, gen);
        if (rr < 0) goto cleanup;
        if (rr == 0) continue;

        char cs_str[16] = {0};
        int peer_cseq = find_header_value(hdr, "CSeq:", cs_str, sizeof(cs_str)) ? atoi(cs_str) : 0;

        if (strncmp(hdr, "RTSP/1.", 7) == 0) {
            if (peer_cseq == cseq_setup && strstr(hdr, "200")) {
                if (find_header_value(hdr, "Session:", session_id, sizeof(session_id))) {
                    char *semi = strchr(session_id, ';');
                    if (semi) *semi = '\0';
                }
                char play_req[256];
                int n = snprintf(play_req, sizeof(play_req),
                                 "PLAY %s RTSP/1.0\r\nCSeq: %d\r\nSession: %s\r\n\r\n",
                                 pres_url, cseq, session_id);
                send_all(rtsp_sock, play_req, (size_t)n);
                cseq_play = cseq++;
            } else if (peer_cseq == cseq_play && strstr(hdr, "200")) {
                ESP_LOGI(TAG, "RTSP PLAY 200 OK (stream started)");
                rtsp_state = 2;
            }
            continue;
        }

        if (strncmp(hdr, "OPTIONS ", 8) == 0) {
            char am[128] = {0};
            char resp[512];
            int n;
            if (find_header_value(hdr, "authMsg:", am, sizeof(am))) {
                char ack_hex[65];
                hmac_sha256_hex(ra->auth_key, 32, (const uint8_t *)am, strlen(am), ack_hex);
                n = snprintf(resp, sizeof(resp),
                             "RTSP/1.0 200 OK\r\n"
                             "User-Agent: stagefright/1.1 (Linux;Android 4.1)\r\n"
                             "CSeq: %d\r\n"
                             "Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER\r\n"
                             "authKeyType:2\r\nauthAlgorithmVal:4\r\nauthMsgAck:%s\r\n\r\n",
                             peer_cseq, ack_hex);
            } else {
                n = snprintf(resp, sizeof(resp),
                             "RTSP/1.0 200 OK\r\n"
                             "User-Agent: stagefright/1.1 (Linux;Android 4.1)\r\n"
                             "CSeq: %d\r\n"
                             "Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER\r\n\r\n",
                             peer_cseq);
            }
            send_all(rtsp_sock, resp, (size_t)n);

            if (!sent_options) {
                uint8_t rnd[16];
                char chal[33];
                esp_fill_random(rnd, sizeof(rnd));
                for (int i = 0; i < 16; i++) snprintf(chal + i * 2, 3, "%02x", rnd[i]);
                char req[256];
                int rn = snprintf(req, sizeof(req),
                                  "OPTIONS * RTSP/1.0\r\nCSeq: %d\r\n"
                                  "Require: org.wfa.wfd1.0\r\n"
                                  "lib_version: audio-display-release2.1 %s\r\n"
                                  "authMsg:%s\r\n\r\n",
                                  cseq++, RECEIVER_VERSION, chal);
                send_all(rtsp_sock, req, (size_t)rn);
                sent_options = true;
            }
        } else if (strncmp(hdr, "GET_PARAMETER ", 14) == 0) {
            if (multi_sock < 0) {
                int img_sock = connect_with_timeout(ra->host, ra->port, 2000);
                int ms = connect_with_timeout(ra->host, ra->port, 2000);
                if (img_sock >= 0 && ms >= 0) {
                    struct sockaddr_in la;
                    socklen_t ll = sizeof(la);
                    if (getsockname(img_sock, (struct sockaddr *)&la, &ll) == 0) {
                        image_port = ntohs(la.sin_port);
                    }
                    ll = sizeof(la);
                    if (getsockname(ms, (struct sockaddr *)&la, &ll) == 0) {
                        multi_port = ntohs(la.sin_port);
                    }
                    multi_sock = ms;
                    drain_args_t *da = malloc(sizeof(drain_args_t));
                    if (da) {
                        da->sock = img_sock;
                        da->mctx = mctx;
                        da->gen = gen;
                        if (xTaskCreatePinnedToCore(drain_image_task, "mp_img", 2560, da, 3, NULL, 0) != pdPASS) {
                            close(img_sock);
                            free(da);
                        }
                    } else {
                        close(img_sock);
                    }
                    ESP_LOGI(TAG, "MultiPort sockets ready (image=%u, multi=%u)", image_port, multi_port);
                } else {
                    if (img_sock >= 0) close(img_sock);
                    if (ms >= 0) close(ms);
                }
            }
            send_rtsp_200(rtsp_sock, peer_cseq, WFD_CAPS);
        } else if (strncmp(hdr, "SET_PARAMETER ", 14) == 0) {
            char *u = strstr(body, "wfd_presentation_URL:");
            if (u) {
                u += strlen("wfd_presentation_URL:");
                while (*u == ' ' || *u == '\t') u++;
                size_t i = 0;
                while (u[i] && u[i] != ' ' && u[i] != '\r' && u[i] != '\n' && i + 1 < sizeof(pres_url)) {
                    pres_url[i] = u[i];
                    i++;
                }
                pres_url[i] = '\0';
            }
            send_rtsp_200(rtsp_sock, peer_cseq, NULL);
            if (strstr(body, "wfd_trigger_method: SETUP")) {
                char req[384];
                int rn;
                if (image_port && multi_port) {
                    rn = snprintf(req, sizeof(req),
                                  "SETUP %s RTSP/1.0\r\nCSeq: %d\r\n"
                                  "Transport: RTP/AVP/TCP;interleaved=0-1\r\n"
                                  "MultiPort: image_port=%u;multi_port=%u\r\n\r\n",
                                  pres_url, cseq, image_port, multi_port);
                } else {
                    rn = snprintf(req, sizeof(req),
                                  "SETUP %s RTSP/1.0\r\nCSeq: %d\r\n"
                                  "Transport: RTP/AVP/TCP;interleaved=0-1\r\n\r\n",
                                  pres_url, cseq);
                }
                send_all(rtsp_sock, req, (size_t)rn);
                cseq_setup = cseq++;
                rtsp_state = 1;
            }
        } else if (strncmp(hdr, "PLAY ", 5) == 0) {
            send_rtsp_200(rtsp_sock, peer_cseq, NULL);
            rtsp_state = 2;
        } else if (strncmp(hdr, "TEARDOWN ", 9) == 0) {
            send_rtsp_200(rtsp_sock, peer_cseq, NULL);
            goto cleanup;
        } else {
            send_rtsp_200(rtsp_sock, peer_cseq, NULL);
        }
    }

    if (rtsp_state < 2) {
        goto cleanup;
    }

    /* Allocate decode & stream buffers in PSRAM so internal SRAM stays clean. */
    adts_buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    rtp_buf  = heap_caps_malloc(8192,  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pcm_buf  = heap_caps_malloc(8192,  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!adts_buf || !rtp_buf || !pcm_buf) {
        ESP_LOGE(TAG, "PSRAM buffer alloc failed");
        goto cleanup;
    }

    esp_aac_dec_cfg_t aac_cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
    aac_cfg.no_adts_header = false;
    aac_cfg.aac_plus_enable = true;
    if (esp_aac_dec_open(&aac_cfg, sizeof(aac_cfg), &aac_dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "esp_aac_dec_open failed");
        goto cleanup;
    }

    miplay_pes_decryptor_t pes_dec;
    miplay_pes_decryptor_init(&pes_dec);
    size_t adts_len = 0;
    uint32_t cur_rate = 0;
    int media_sock = (multi_sock >= 0) ? multi_sock : rtsp_sock;

    if (mctx->cfg.audio_flush) {
        mctx->cfg.audio_flush();
    }
    if (mctx->cfg.audio_set_mute) {
        mctx->cfg.audio_set_mute(false);
    }
    if (mctx->cfg.on_playback_state) {
        mctx->cfg.on_playback_state(true, true, "AAC-LC (MiPlay)", 48000);
    }

    while (mctx->generation == gen) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(media_sock, &rfds);
        int maxfd = media_sock;
        if (multi_sock >= 0) {
            FD_SET(rtsp_sock, &rfds);
            if (rtsp_sock > maxfd) maxfd = rtsp_sock;
        }
        struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
        int sel = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (sel <= 0) {
            continue;
        }

        if (multi_sock >= 0 && FD_ISSET(rtsp_sock, &rfds)) {
            int kr = read_rtsp_msg(rtsp_sock, rbuf, sizeof(rbuf), &rlen,
                                   hdr, sizeof(hdr), body, sizeof(body), mctx, gen);
            if (kr < 0) break;
            if (kr > 0 && strncmp(hdr, "RTSP/1.", 7) != 0) {
                char cs_str[16] = {0};
                int kcs = find_header_value(hdr, "CSeq:", cs_str, sizeof(cs_str)) ? atoi(cs_str) : 0;
                send_rtsp_200(rtsp_sock, kcs, NULL);
                if (strncmp(hdr, "TEARDOWN ", 9) == 0) {
                    break;
                }
            }
        }

        if (!FD_ISSET(media_sock, &rfds)) {
            continue;
        }

        uint8_t peek = 0;
        ssize_t pn = recv(media_sock, &peek, 1, MSG_PEEK);
        if (pn <= 0) {
            break;
        }
        if (peek != '$') {
            int kr = read_rtsp_msg(media_sock, rbuf, sizeof(rbuf), &rlen,
                                   hdr, sizeof(hdr), body, sizeof(body), mctx, gen);
            if (kr < 0) break;
            if (kr > 0 && strncmp(hdr, "RTSP/1.", 7) != 0) {
                char cs_str[16] = {0};
                int kcs = find_header_value(hdr, "CSeq:", cs_str, sizeof(cs_str)) ? atoi(cs_str) : 0;
                send_rtsp_200(media_sock, kcs, NULL);
                if (strncmp(hdr, "TEARDOWN ", 9) == 0) break;
            }
            continue;
        }

        uint8_t h4[4];
        if (!recv_exact_gen(media_sock, h4, 4, mctx, gen)) {
            break;
        }
        uint16_t pkt_len = (uint16_t)(((uint16_t)h4[2] << 8) | h4[3]);
        if (pkt_len < 12 || pkt_len > 8192) {
            break;
        }
        if (!recv_exact_gen(media_sock, rtp_buf, pkt_len, mctx, gen)) {
            break;
        }

        /* Strip RTP header */
        size_t ts_off = 0;
        size_t ts_end = pkt_len;
        if ((rtp_buf[0] & 0xC0U) == 0x80U) {
            ts_off = 12U + (size_t)(rtp_buf[0] & 0x0FU) * 4U;
            if ((rtp_buf[0] & 0x10U) && ts_off + 4U <= ts_end) {
                uint16_t ext_w = (uint16_t)(((uint16_t)rtp_buf[ts_off + 2] << 8) | rtp_buf[ts_off + 3]);
                ts_off += 4U + (size_t)ext_w * 4U;
            }
            if ((rtp_buf[0] & 0x20U) && ts_end > 0) {
                uint8_t pad = rtp_buf[ts_end - 1];
                if (pad < ts_end) ts_end -= pad;
            }
        }
        if (ts_off >= ts_end) {
            continue;
        }
        uint8_t *ts_data = rtp_buf + ts_off;
        size_t ts_len = ts_end - ts_off;

        /* Refresh stream key if SetMirrorKey updated it */
        xSemaphoreTake(mctx->lock, portMAX_DELAY);
        if (mctx->has_stream_key) {
            miplay_pes_decryptor_set_key(&pes_dec, mctx->stream_key);
        }
        xSemaphoreGive(mctx->lock);

        if (pes_dec.has_key) {
            miplay_pes_decrypt_ts(&pes_dec, ts_data, ts_len, miplay_mbedtls_aes_cbc);
        }

        /* Demux MPEG-TS PID 0x1100 payload into ADTS buffer */
        for (size_t off = 0; off + 188U <= ts_len; off += 188U) {
            const uint8_t *p = ts_data + off;
            if (p[0] != 0x47) continue;
            uint16_t pid = (uint16_t)(((uint16_t)(p[1] & 0x1FU) << 8) | p[2]);
            if (pid != 0x1100U) continue;
            uint8_t afc = (uint8_t)((p[3] >> 4) & 0x03U);
            if (afc == 0 || afc == 2) continue;
            bool pusi = (p[1] & 0x40U) != 0;
            size_t pay_off = 4U + ((afc == 3U) ? (1U + (size_t)p[4]) : 0U);
            if (pay_off >= 188U) continue;

            const uint8_t *pl = p + pay_off;
            size_t pl_len = 188U - pay_off;
            if (pusi && pl_len >= 9U && pl[0] == 0x00 && pl[1] == 0x00 &&
                pl[2] == 0x01 && pl[3] == 0xC0) {
                size_t pes_hdr = 9U + (size_t)pl[8];
                if (pes_hdr >= pl_len) continue;
                pl += pes_hdr;
                pl_len -= pes_hdr;
            }
            if (adts_len + pl_len > 16384U) {
                adts_len = 0; /* Overflow resync */
            }
            memcpy(adts_buf + adts_len, pl, pl_len);
            adts_len += pl_len;
        }

        /* Decode complete ADTS frames */
        size_t scan = 0;
        while (scan + 7U <= adts_len && mctx->generation == gen) {
            miplay_adts_info_t info;
            if (!miplay_parse_adts_header(adts_buf + scan, adts_len - scan, &info)) {
                scan++;
                continue;
            }
            if (scan + info.frame_len > adts_len) {
                break;
            }

            esp_audio_dec_in_raw_t raw = {
                .buffer = adts_buf + scan,
                .len = info.frame_len,
            };
            esp_audio_dec_out_frame_t out_f = {
                .buffer = pcm_buf,
                .len = 8192,
            };
            esp_audio_dec_info_t dinfo;
            memset(&dinfo, 0, sizeof(dinfo));

            if (esp_aac_dec_decode(aac_dec, &raw, &out_f, &dinfo) == ESP_AUDIO_ERR_OK &&
                out_f.decoded_size > 0) {
                uint32_t sr = dinfo.sample_rate ? dinfo.sample_rate : info.sample_rate_hz;
                if ((sr == 44100 || sr == 48000) && sr != cur_rate) {
                    cur_rate = sr;
                    if (mctx->cfg.audio_set_rate) {
                        mctx->cfg.audio_set_rate(sr);
                    }
                    if (mctx->cfg.on_playback_state) {
                        mctx->cfg.on_playback_state(true, true, "AAC-LC (MiPlay)", sr);
                    }
                }
                if (mctx->cfg.audio_push_s16) {
                    size_t frames = out_f.decoded_size / (2U * sizeof(int16_t));
                    const int16_t *samples = (const int16_t *)out_f.buffer;
                    size_t pushed = 0;
                    int retries = 0;
                    while (pushed < frames && mctx->generation == gen && retries < 25) {
                        size_t w = mctx->cfg.audio_push_s16(samples + pushed * 2, frames - pushed);
                        pushed += w;
                        if (pushed < frames) {
                            vTaskDelay(pdMS_TO_TICKS(5));
                            retries++;
                        }
                    }
                }
            }
            scan += info.frame_len;
        }
        if (scan > 0) {
            if (scan < adts_len) {
                memmove(adts_buf, adts_buf + scan, adts_len - scan);
            }
            adts_len -= scan;
        }
    }

cleanup:
    if (aac_dec) esp_aac_dec_close(aac_dec);
    free(adts_buf);
    free(rtp_buf);
    free(pcm_buf);
    if (multi_sock >= 0) close(multi_sock);
    if (rtsp_sock >= 0) close(rtsp_sock);
    if (mctx->generation == gen) {
        if (mctx->cfg.audio_set_mute) mctx->cfg.audio_set_mute(true);
        if (mctx->cfg.on_playback_state) mctx->cfg.on_playback_state(false, false, "", 48000);
    }
    free(ra);
    __atomic_sub_fetch(&s_active_rtsp_tasks, 1, __ATOMIC_ACQ_REL);
    vTaskDelete(NULL);
}

esp_err_t miplay_rtsp_launch(miplay_media_ctx_t *mctx,
                             const char *host, uint16_t port,
                             const uint8_t auth_key[32])
{
    if (!mctx || !host || !host[0] || port == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    rtsp_args_t *ra = calloc(1, sizeof(rtsp_args_t));
    if (!ra) {
        return ESP_ERR_NO_MEM;
    }
    ra->mctx = mctx;
    strncpy(ra->host, host, sizeof(ra->host) - 1);
    ra->port = port;
    if (auth_key) {
        memcpy(ra->auth_key, auth_key, 32);
    }
    xSemaphoreTake(mctx->lock, portMAX_DELAY);
    mctx->generation++;
    ra->gen = mctx->generation;
    xSemaphoreGive(mctx->lock);

    BaseType_t rc = xTaskCreatePinnedToCore(rtsp_client_task, "mp_rtsp", 8192, ra, 7, NULL, 0);
    if (rc != pdPASS) {
        free(ra);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void miplay_rtsp_stop_all(miplay_media_ctx_t *mctx)
{
    if (!mctx || !mctx->lock) {
        return;
    }
    xSemaphoreTake(mctx->lock, portMAX_DELAY);
    mctx->generation++;
    xSemaphoreGive(mctx->lock);

    for (int i = 0; i < 60 && __atomic_load_n(&s_active_rtsp_tasks, __ATOMIC_ACQUIRE) > 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}
