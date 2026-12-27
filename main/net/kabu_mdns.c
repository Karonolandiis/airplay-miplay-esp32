#include "net/kabu_mdns.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mdns.h"

static const char *TAG = "kabu_mdns";

static SemaphoreHandle_t s_lock;
static bool s_started;
static char s_hostname[36];
static char s_instance[48];

#define MAX_TRACKED_SERVICES 6
typedef struct {
    bool used;
    char type[24];
    char proto[8];
} tracked_svc_t;
static tracked_svc_t s_tracked[MAX_TRACKED_SERVICES];

static int find_tracked_locked(const char *type, const char *proto)
{
    for (int i = 0; i < MAX_TRACKED_SERVICES; i++) {
        if (s_tracked[i].used &&
            strcmp(s_tracked[i].type, type) == 0 &&
            strcmp(s_tracked[i].proto, proto) == 0) {
            return i;
        }
    }
    return -1;
}

static void ensure_lock(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
}

esp_err_t kabu_mdns_start(const char *hostname, const char *instance_name)
{
    ensure_lock();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_started) {
        if (instance_name && instance_name[0]) {
            strncpy(s_instance, instance_name, sizeof(s_instance) - 1);
            s_instance[sizeof(s_instance) - 1] = '\0';
            mdns_instance_name_set(s_instance);
        }
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_init failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_lock);
        return err;
    }

    strncpy(s_hostname, (hostname && hostname[0]) ? hostname : "kabu-cast", sizeof(s_hostname) - 1);
    s_hostname[sizeof(s_hostname) - 1] = '\0';
    strncpy(s_instance, (instance_name && instance_name[0]) ? instance_name : "KABU CAST",
            sizeof(s_instance) - 1);
    s_instance[sizeof(s_instance) - 1] = '\0';

    mdns_hostname_set(s_hostname);
    mdns_instance_name_set(s_instance);

    /* Expose management web UI as _http._tcp so user can reach http://<hostname>.local/ */
    mdns_service_add(s_instance, "_http", "_tcp", 80, NULL, 0);

    s_started = true;
    ESP_LOGI(TAG, "mDNS ready: host=%s.local instance='%s'", s_hostname, s_instance);
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

void kabu_mdns_stop(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_started) {
        mdns_free();
        memset(s_tracked, 0, sizeof(s_tracked));
        s_started = false;
        ESP_LOGI(TAG, "mDNS stopped");
    }
    xSemaphoreGive(s_lock);
}

bool kabu_mdns_is_running(void)
{
    return s_started;
}

esp_err_t kabu_mdns_set_instance_name(const char *instance_name)
{
    if (!instance_name || !instance_name[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    ensure_lock();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    strncpy(s_instance, instance_name, sizeof(s_instance) - 1);
    s_instance[sizeof(s_instance) - 1] = '\0';
    esp_err_t err = ESP_OK;
    if (s_started) {
        err = mdns_instance_name_set(s_instance);
        mdns_service_instance_name_set("_http", "_tcp", s_instance);
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t kabu_mdns_add_service(const char *instance_name,
                                const char *service_type,
                                const char *proto,
                                uint16_t port,
                                const kabu_mdns_txt_t *txt,
                                size_t num_txt)
{
    if (!service_type || !proto) {
        return ESP_ERR_INVALID_ARG;
    }
    ensure_lock();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_started) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }

    mdns_txt_item_t *items = NULL;
    if (txt && num_txt > 0) {
        items = calloc(num_txt, sizeof(mdns_txt_item_t));
        if (!items) {
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
        for (size_t i = 0; i < num_txt; i++) {
            items[i].key = txt[i].key;
            items[i].value = txt[i].value;
        }
    }

    /* Replace only if previously registered to avoid spurious mdns_responder error logs. */
    int prev = find_tracked_locked(service_type, proto);
    if (prev >= 0) {
        mdns_service_remove(service_type, proto);
        s_tracked[prev].used = false;
    }
    const char *inst = (instance_name && instance_name[0]) ? instance_name : s_instance;
    esp_err_t err = mdns_service_add(inst, service_type, proto, port, items, num_txt);
    free(items);

    if (err == ESP_OK) {
        for (int i = 0; i < MAX_TRACKED_SERVICES; i++) {
            if (!s_tracked[i].used) {
                s_tracked[i].used = true;
                strncpy(s_tracked[i].type, service_type, sizeof(s_tracked[i].type) - 1);
                strncpy(s_tracked[i].proto, proto, sizeof(s_tracked[i].proto) - 1);
                break;
            }
        }
        ESP_LOGI(TAG, "mDNS registered %s.%s:%u ('%s', %u TXT)",
                 service_type, proto, port, inst, (unsigned)num_txt);
    } else {
        ESP_LOGE(TAG, "mDNS add %s.%s failed: %s", service_type, proto, esp_err_to_name(err));
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t kabu_mdns_remove_service(const char *service_type, const char *proto)
{
    if (!service_type || !proto) {
        return ESP_ERR_INVALID_ARG;
    }
    ensure_lock();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (s_started) {
        int idx = find_tracked_locked(service_type, proto);
        if (idx >= 0) {
            err = mdns_service_remove(service_type, proto);
            s_tracked[idx].used = false;
            if (err == ESP_ERR_NOT_FOUND) {
                err = ESP_OK;
            }
        }
    }
    xSemaphoreGive(s_lock);
    return err;
}

void kabu_mdns_keepalive_refresh(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_started) {
        /* Re-setting instance triggers unsolicited mDNS announcement to keep AP multicast tables warm. */
        mdns_instance_name_set(s_instance);
    }
    xSemaphoreGive(s_lock);
}
