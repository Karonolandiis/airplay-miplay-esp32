#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *key;
    const char *value;
} kabu_mdns_txt_t;

/*
 * Single-owner mDNS manager backed by espressif/mdns.
 * Protocol engines register/remove only their own services and never call mdns_init/mdns_free.
 */
esp_err_t kabu_mdns_start(const char *hostname, const char *instance_name);
void kabu_mdns_stop(void);
bool kabu_mdns_is_running(void);

esp_err_t kabu_mdns_set_instance_name(const char *instance_name);

esp_err_t kabu_mdns_add_service(const char *instance_name,
                                const char *service_type,
                                const char *proto,
                                uint16_t port,
                                const kabu_mdns_txt_t *txt,
                                size_t num_txt);

esp_err_t kabu_mdns_remove_service(const char *service_type, const char *proto);

/* Trigger multicast keepalive refresh (mirrors factory mcast_keep strategy). */
void kabu_mdns_keepalive_refresh(void);

#ifdef __cplusplus
}
#endif
