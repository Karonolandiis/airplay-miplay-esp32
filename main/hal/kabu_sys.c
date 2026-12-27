#include "kabu_sys.h"

#include <string.h>

#include "bootloader_common.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_flash_partitions.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_system.h"

static const char *TAG = "kabu_sys";

static const char *ota_state_str(esp_ota_img_states_t st)
{
    switch (st) {
    case ESP_OTA_IMG_NEW:            return "NEW";
    case ESP_OTA_IMG_PENDING_VERIFY: return "PENDING_VERIFY";
    case ESP_OTA_IMG_VALID:          return "VALID";
    case ESP_OTA_IMG_INVALID:        return "INVALID";
    case ESP_OTA_IMG_ABORTED:        return "ABORTED";
    default:                         return "UNDEFINED";
    }
}

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "POWERON";
    case ESP_RST_SW:       return "SW";
    case ESP_RST_PANIC:    return "PANIC";
    case ESP_RST_INT_WDT:  return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_USB:      return "USB";
    default:               return "OTHER";
    }
}

bool kabu_sys_is_running_ota1(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running != NULL && strcmp(running->label, "ota_1") == 0 &&
           running->address == 0x600000;
}

void kabu_sys_print_info(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    esp_ota_img_states_t ota_st = ESP_OTA_IMG_UNDEFINED;
    if (running) {
        esp_ota_get_state_partition(running, &ota_st);
    }

    esp_chip_info_t chip = {};
    esp_chip_info(&chip);
    uint32_t flash_bytes = 0;
    esp_flash_get_size(NULL, &flash_bytes);

    ESP_LOGI(TAG, "=== KABU CAST Dual-Protocol Firmware Diagnostics ===");
    ESP_LOGI(TAG, "App: %s v%s (IDF %s)", desc->project_name, desc->version, desc->idf_ver);
    ESP_LOGI(TAG, "Chip: ESP32-S3 rev %u.%u cores=%d Flash=%lu MiB PSRAM=%u KiB",
             chip.revision / 100, chip.revision % 100, chip.cores,
             (unsigned long)(flash_bytes / (1024U * 1024U)),
             (unsigned)(esp_psram_get_size() / 1024U));
    ESP_LOGI(TAG, "Slot: running=%s@0x%06lx (state=%s) boot=%s@0x%06lx reset=%s(%d)",
             running ? running->label : "?",
             running ? (unsigned long)running->address : 0UL,
             ota_state_str(ota_st),
             boot ? boot->label : "?",
             boot ? (unsigned long)boot->address : 0UL,
             reset_reason_str(esp_reset_reason()), (int)esp_reset_reason());
    if (!kabu_sys_is_running_ota1()) {
        ESP_LOGW(TAG, "WARNING: Not running from ota_1@0x600000!");
    }
    ESP_LOGI(TAG, "RAM: internal_free=%u KiB (max_blk=%u KiB), psram_free=%u KiB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024U),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024U),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U));
}

esp_err_t kabu_sys_confirm_ota1(void)
{
    if (!kabu_sys_is_running_ota1()) {
        ESP_LOGE(TAG, "Refusing confirm: not running from ota_1@0x600000");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "esp_ota_mark_app_valid_cancel_rollback() -> %s", esp_err_to_name(err));
    return err;
}

esp_err_t kabu_sys_switch_to_factory_ota0(void)
{
    const esp_partition_t *ota0 = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (!ota0 || ota0->address != 0x020000 || ota0->size != 0x5E0000) {
        ESP_LOGE(TAG, "Factory ota_0 partition layout mismatch; refusing switch");
        return ESP_ERR_INVALID_STATE;
    }
    const esp_partition_t *otadata = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    if (!otadata || otadata->address != 0x01D000 || otadata->size != 0x002000 ||
        otadata->erase_size != 0x001000) {
        ESP_LOGE(TAG, "otadata partition layout mismatch; refusing switch");
        return ESP_ERR_INVALID_STATE;
    }

    /* Validate factory ota_0 image integrity and write odd ota_seq to alternate sector. */
    esp_err_t err = esp_ota_set_boot_partition(ota0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition(ota_0) failed: %s", esp_err_to_name(err));
        return err;
    }

    /*
     * Factory ota_0 does not call esp_ota_mark_app_valid_cancel_rollback().
     * Upgrade the newly written ota_0 otadata entry from NEW -> VALID so
     * subsequent reboots stay permanently on factory ota_0 instead of rolling
     * back to ota_1. Only the single alternate 4 KiB otadata sector is touched.
     */
    esp_ota_select_entry_t entries[2];
    err = esp_partition_read(otadata, 0, &entries[0], sizeof(entries[0]));
    if (err == ESP_OK) {
        err = esp_partition_read(otadata, otadata->erase_size, &entries[1], sizeof(entries[1]));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read otadata back: %s", esp_err_to_name(err));
        return err;
    }

    int active = bootloader_common_get_active_otadata(entries);
    if (active < 0 || active > 1 || (entries[active].ota_seq % 2U) != 1U) {
        ESP_LOGE(TAG, "Unexpected active otadata sector=%d after switch", active);
        return ESP_ERR_INVALID_STATE;
    }

    if (entries[active].ota_state != ESP_OTA_IMG_VALID) {
        entries[active].ota_state = ESP_OTA_IMG_VALID;
        entries[active].crc = bootloader_common_ota_select_crc(&entries[active]);
        size_t sec_off = (size_t)active * otadata->erase_size;
        err = esp_partition_erase_range(otadata, sec_off, otadata->erase_size);
        if (err == ESP_OK) {
            err = esp_partition_write(otadata, sec_off, &entries[active], sizeof(entries[active]));
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to mark ota_0 VALID in otadata sector %d: %s",
                     active, esp_err_to_name(err));
            return err;
        }
        esp_ota_select_entry_t rb;
        err = esp_partition_read(otadata, sec_off, &rb, sizeof(rb));
        if (err != ESP_OK || rb.ota_seq != entries[active].ota_seq ||
            rb.ota_state != ESP_OTA_IMG_VALID || rb.crc != entries[active].crc) {
            ESP_LOGE(TAG, "otadata sector %d readback verification failed", active);
            return ESP_ERR_INVALID_STATE;
        }
    }

    ESP_LOGW(TAG, "Set next boot partition -> factory ota_0@0x020000 (sector=%d seq=%lu state=VALID)",
             active, (unsigned long)entries[active].ota_seq);
    return ESP_OK;
}
