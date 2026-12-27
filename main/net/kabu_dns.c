#include "net/kabu_dns.h"

#include <errno.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "kabu_dns";

static TaskHandle_t s_task;
static int s_sock = -1;
static volatile bool s_running;
static uint32_t s_ap_ip_be;

static int build_dns_reply(const uint8_t *req, size_t req_len,
                           uint8_t *resp, size_t resp_cap,
                           uint32_t ip_be)
{
    if (req_len < 12 || req_len + 16 > resp_cap) {
        return -1;
    }
    /* Copy header + question section verbatim, check single question sanity. */
    size_t pos = 12;
    while (pos < req_len && req[pos] != 0) {
        uint8_t lab = req[pos];
        if ((lab & 0xC0U) != 0) {
            return -1; /* Unexpected compression pointer in question */
        }
        pos += 1U + lab;
    }
    if (pos + 5 > req_len) {
        return -1;
    }
    pos += 5; /* NUL + QTYPE(2) + QCLASS(2) */
    if (pos + 16 > resp_cap) {
        return -1;
    }

    memcpy(resp, req, pos);
    resp[2] = 0x81; /* QR=1, RD=1 */
    resp[3] = 0x80; /* RA=1, RCODE=0 */
    resp[4] = 0x00;
    resp[5] = 0x01; /* QDCOUNT=1 */
    resp[6] = 0x00;
    resp[7] = 0x01; /* ANCOUNT=1 */
    resp[8] = 0x00;
    resp[9] = 0x00;
    resp[10] = 0x00;
    resp[11] = 0x00;

    /* Answer: pointer to offset 12, TYPE=A(1), CLASS=IN(1), TTL=30s, RDLENGTH=4 */
    uint8_t *ans = resp + pos;
    ans[0] = 0xC0;
    ans[1] = 0x0C;
    ans[2] = 0x00;
    ans[3] = 0x01;
    ans[4] = 0x00;
    ans[5] = 0x01;
    ans[6] = 0x00;
    ans[7] = 0x00;
    ans[8] = 0x00;
    ans[9] = 0x1E;
    ans[10] = 0x00;
    ans[11] = 0x04;
    memcpy(ans + 12, &ip_be, 4);
    return (int)(pos + 16);
}

static void dns_task(void *arg)
{
    (void)arg;
    uint8_t rx[256];
    uint8_t tx[300];
    struct sockaddr_in from;
    socklen_t from_len;

    while (s_running) {
        from_len = sizeof(from);
        int n = recvfrom(s_sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &from_len);
        if (n <= 0) {
            if (!s_running) {
                break;
            }
            continue;
        }
        int resp_len = build_dns_reply(rx, (size_t)n, tx, sizeof(tx), s_ap_ip_be);
        if (resp_len > 0) {
            sendto(s_sock, tx, (size_t)resp_len, 0, (struct sockaddr *)&from, from_len);
        }
    }

    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
    s_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t kabu_dns_start(uint32_t ap_ip_be)
{
    if (s_running) {
        return ESP_OK;
    }
    s_ap_ip_be = ap_ip_be;

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "socket() failed: errno=%d", errno);
        return ESP_FAIL;
    }
    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct timeval tv = {.tv_sec = 0, .tv_usec = 300000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind(:53) failed: errno=%d", errno);
        close(sock);
        return ESP_FAIL;
    }

    s_sock = sock;
    s_running = true;
    BaseType_t rc = xTaskCreatePinnedToCore(dns_task, "kabu_dns", 3072, NULL, 4, &s_task, 0);
    if (rc != pdPASS) {
        s_running = false;
        close(s_sock);
        s_sock = -1;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Captive portal DNS started on UDP :53");
    return ESP_OK;
}

void kabu_dns_stop(void)
{
    if (!s_running) {
        return;
    }
    s_running = false;
    for (int i = 0; i < 30 && s_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    ESP_LOGI(TAG, "Captive portal DNS stopped");
}

bool kabu_dns_is_running(void)
{
    return s_running;
}
