#include "miplay_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_rom_md5.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/sha256.h"

static const char *TAG = "mp_disc";

static const char B64_URL[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

static TaskHandle_t s_lan_task;
static volatile bool s_running;
static miplay_identity_t s_id;
static int s_lan_sock = -1;

void miplay_identity_build(miplay_identity_t *id, const uint8_t mac[6],
                           uint32_t ip_be, const char *display_name)
{
    memset(id, 0, sizeof(*id));
    memcpy(id->mac, mac, 6);
    id->ip_be = ip_be;
    memcpy(id->ip4, &ip_be, 4);
    snprintf(id->ip_str, sizeof(id->ip_str), "%u.%u.%u.%u",
             id->ip4[0], id->ip4[1], id->ip4[2], id->ip4[3]);

    const char *name = (display_name && display_name[0]) ? display_name : "KABU CAST";
    strncpy(id->display_name, name, sizeof(id->display_name) - 1);

    snprintf(id->device_id, sizeof(id->device_id), "%02X%02X%02X%02X",
             mac[2], mac[3], mac[4], mac[5]);
    snprintf(id->lan_hostname, sizeof(id->lan_hostname), "kabu-%02x%02x%02x%02x",
             mac[2], mac[3], mac[4], mac[5]);

    uint8_t h[32];
    mbedtls_sha256((const uint8_t *)id->device_id, strlen(id->device_id), h, 0);

    uint32_t v = ((uint32_t)h[0] << 16) | ((uint32_t)h[1] << 8) | (uint32_t)h[2];
    char short_id[4];
    short_id[0] = B64_URL[(v >> 18) & 63U];
    short_id[1] = B64_URL[(v >> 12) & 63U];
    short_id[2] = B64_URL[(v >> 6) & 63U];
    short_id[3] = '\0';
    miplay_b64_encode((const uint8_t *)short_id, 3, id->idhash, sizeof(id->idhash));

    char suffix[11];
    for (int i = 0; i < 10; i++) {
        int bi = (i * 6) / 8;
        int bo = (i * 6) % 8;
        uint32_t val = ((uint32_t)h[bi] << 16) | ((uint32_t)h[bi + 1] << 8) | (uint32_t)h[bi + 2];
        suffix[i] = B64_URL[(val >> (18 - bo)) & 63U];
    }
    suffix[10] = '\0';
    snprintf(id->inst_name, sizeof(id->inst_name), "%.48s(%s)", id->display_name, suffix);

    miplay_b64_encode(mac, 6, id->mac_b64, sizeof(id->mac_b64));

    /* Build Lyra binary AppData and Base64 encode it. */
    static const uint8_t FIXED_HDR[] = {
        0x00, 0x05, 0x19, 0x24,
        0x10, 0x01, 0x03, 0x0A, 0x03, 0x01, 0xDA, 0xAE, 0x01, 0x01, 0x80, 0x02
    };
    uint8_t raw_app[96];
    size_t pos = 0;
    size_t nlen = strlen(id->display_name);
    if (nlen > 48) nlen = 48;
    raw_app[pos++] = 0x00;
    raw_app[pos++] = 0x40;
    raw_app[pos++] = 0x03;
    memcpy(raw_app + pos, mac + 2, 4); pos += 4;
    memcpy(raw_app + pos, FIXED_HDR, sizeof(FIXED_HDR)); pos += sizeof(FIXED_HDR);
    raw_app[pos++] = (uint8_t)nlen;
    memcpy(raw_app + pos, id->display_name, nlen); pos += nlen;
    raw_app[pos++] = 0x25;
    raw_app[pos++] = 0x01;
    raw_app[pos++] = 0x03;
    miplay_b64_encode(raw_app, pos, id->lyra_appdata, sizeof(id->lyra_appdata));

    /* 14-digit deterministic DID from MD5(MAC_HEX) */
    char mac_hex[13];
    snprintf(mac_hex, sizeof(mac_hex), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    md5_context_t md5;
    uint8_t dig[16];
    esp_rom_md5_init(&md5);
    esp_rom_md5_update(&md5, (const uint8_t *)mac_hex, 12);
    esp_rom_md5_final(dig, &md5);

    uint64_t num = 0;
    for (int i = 0; i < 8; i++) {
        num = (num << 8) | dig[i];
    }
    num %= 100000000000000ULL;
    snprintf(id->did_str, sizeof(id->did_str), "%014llu", (unsigned long long)num);

    uint32_t sid = ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
                   ((uint32_t)mac[4] << 8) | (uint32_t)mac[5];
    id->stable_id = sid & 0x7FFFFFFFU;
}

static void lan_5355_task(void *arg)
{
    (void)arg;
    static const uint8_t SVC_QNAME[] = {
        11, '_', 'm', 'i', 'p', 'l', 'a', 'y', '_', 'l', 'a', 'n',
        4, '_', 't', 'c', 'p',
        5, 'l', 'o', 'c', 'a', 'l', 0
    };

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "UDP 5355 socket failed: errno=%d", errno);
        s_lan_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct timeval tv = {.tv_sec = 0, .tv_usec = 300000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(MIPLAY_LAN_PORT);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        ESP_LOGE(TAG, "UDP 5355 bind failed: errno=%d", errno);
        close(sock);
        s_lan_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    struct ip_mreq mreq;
    mreq.imr_multiaddr.s_addr = inet_addr("224.0.0.251");
    mreq.imr_interface.s_addr = s_id.ip_be;
    setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    struct in_addr mif = {.s_addr = s_id.ip_be};
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF, &mif, sizeof(mif));
    uint8_t loop = 0;
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    s_lan_sock = sock;

    struct sockaddr_in mcast_dst;
    memset(&mcast_dst, 0, sizeof(mcast_dst));
    mcast_dst.sin_family = AF_INET;
    mcast_dst.sin_port = htons(MIPLAY_LAN_PORT);
    mcast_dst.sin_addr.s_addr = inet_addr("224.0.0.251");

    uint8_t pkt[512];
    size_t plen = miplay_build_lan_5355_pkt(0, false, s_id.inst_name, s_id.lan_hostname,
                                            s_id.mac, s_id.ip4, s_id.stable_id, s_id.idhash,
                                            pkt, sizeof(pkt));
    for (int i = 0; i < 3 && s_running && plen > 0; i++) {
        sendto(sock, pkt, plen, 0, (struct sockaddr *)&mcast_dst, sizeof(mcast_dst));
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    ESP_LOGI(TAG, "UDP 5355 _miplay_lan responder ready (inst='%s')", s_id.inst_name);

    uint8_t rx[512];
    struct sockaddr_in from;
    socklen_t from_len;
    int64_t last_announce_us = esp_timer_get_time();

    while (s_running) {
        int64_t now = esp_timer_get_time();
        if (now - last_announce_us >= 15000000LL) {
            if (plen > 0) {
                sendto(sock, pkt, plen, 0, (struct sockaddr *)&mcast_dst, sizeof(mcast_dst));
            }
            last_announce_us = now;
        }

        from_len = sizeof(from);
        int n = recvfrom(sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &from_len);
        if (n < 12) {
            continue;
        }
        uint16_t flags = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);
        uint16_t qd = (uint16_t)(((uint16_t)rx[4] << 8) | rx[5]);
        if ((flags & 0x8000U) != 0 || qd == 0) {
            continue;
        }
        /* Match _miplay_lan._tcp.local QNAME anywhere in query */
        bool match = false;
        for (int i = 12; i + (int)sizeof(SVC_QNAME) <= n; i++) {
            if (memcmp(rx + i, SVC_QNAME, sizeof(SVC_QNAME)) == 0) {
                match = true;
                break;
            }
        }
        if (match) {
            uint16_t tx_id = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
            uint8_t reply[512];
            size_t rlen = miplay_build_lan_5355_pkt(tx_id, true, s_id.inst_name, s_id.lan_hostname,
                                                    s_id.mac, s_id.ip4, s_id.stable_id, s_id.idhash,
                                                    reply, sizeof(reply));
            if (rlen > 0) {
                sendto(sock, reply, rlen, 0, (struct sockaddr *)&from, from_len);
            }
        }
    }

    close(sock);
    s_lan_sock = -1;
    s_lan_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t miplay_discovery_start(const miplay_identity_t *id, const kabu_miplay_config_t *cfg)
{
    if (!id || !cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    s_id = *id;

    if (cfg->mdns_add) {
        char dbg_ip[32];
        char dbg_info[72];
        char ts_str[24];
        miplay_encode_debug_ip(id->ip4, dbg_ip, sizeof(dbg_ip));
        snprintf(dbg_info, sizeof(dbg_info), "{msg:init, ifname:STA, v4:%s}", dbg_ip);
        snprintf(ts_str, sizeof(ts_str), "%lld", (long long)(esp_timer_get_time() / 1000LL));

        const kabu_mp_mdns_txt_t micon_txt[] = {
            {"version", "196608"},
            {"apps", "[5]"},
            {"flags", "CgE="},
            {"name", id->display_name},
            {"idHash", id->idhash},
            {"dev", "4"},
            {"sec", "4"},
            {"appsData", "gQAEBIMiww=="},
            {"mac", id->mac_b64},
        };
        cfg->mdns_add(id->inst_name, "_mi-connect", "_udp", MIPLAY_COAP_PORT,
                      micon_txt, sizeof(micon_txt) / sizeof(micon_txt[0]));

        const kabu_mp_mdns_txt_t lyra_txt[] = {
            {"AppData", id->lyra_appdata},
            {"MediumType", "8192"},
            {"CH", "0"},
            {"DebugInfo", dbg_info},
            {"TS", ts_str},
        };
        cfg->mdns_add(id->device_id, "_lyra-mdns", "_udp", MIPLAY_MDNS_PORT,
                      lyra_txt, sizeof(lyra_txt) / sizeof(lyra_txt[0]));
    }

    s_running = true;
    BaseType_t rc = xTaskCreatePinnedToCore(lan_5355_task, "mp_lan5355", 4096, NULL, 5, &s_lan_task, 0);
    if (rc != pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void miplay_discovery_stop(const kabu_miplay_config_t *cfg)
{
    s_running = false;
    for (int i = 0; i < 30 && s_lan_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    if (cfg && cfg->mdns_remove) {
        cfg->mdns_remove("_mi-connect", "_udp");
        cfg->mdns_remove("_lyra-mdns", "_udp");
    }
}
