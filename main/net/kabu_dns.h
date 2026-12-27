#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Captive-portal DNS server (UDP 53): answers all A queries with ap_ip_be. */
esp_err_t kabu_dns_start(uint32_t ap_ip_be);
void kabu_dns_stop(void);
bool kabu_dns_is_running(void);

#ifdef __cplusplus
}
#endif
