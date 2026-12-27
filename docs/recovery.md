# 原厂保留与故障恢复

> 本文档所有分区边界与回滚行为均基于 **KABU AirPlay 2 (KABU CAST)** 实机设备（`ESP32-S3-WROOM-1-N16R8`，16 MiB Flash + 8 MiB PSRAM）验证。

## 原厂备份要求

在首次写入任何自研固件前，请务必自行对目标设备执行完整 16 MiB Flash 备份并妥善离线保管（含设备私有配置与 Wi-Fi 凭据，**切勿提交到 Git 或公开分享**）：

```bash
python3 -m esptool --chip esp32s3 --port <串口路径> --baud 460800 \
  read_flash 0x0 0x1000000 backup/full_16MiB_backup.bin
```

- 建议连续读取两次并核对 SHA-256 一致，确保备份无传输错误。
- 分区表位于 `0x8000`，详见 [partitions.csv](../partitions.csv)。原厂出厂状态下 `otadata` 指向 `ota_0`（VALID），`ota_1` 全为 `0xFF`。

## 日常试验与刷写边界

1. **只读核验先行**：写入前检查芯片身份（ESP32-S3）、16 MiB Flash 容量、USB ROM 可访问性，回读实机分区表、两份 `otadata` 与原厂 `ota_0` 摘要。无法确定当前运行槽或分区表不匹配时立即停止。
2. **永久保留原厂 `ota_0`**：原厂 `ota_0` 位于 `[0x020000, 0x600000)`，严禁写入或擦除。自研固件仅允许写入非运行状态的 `ota_1` `[0x600000, 0xBE0000)`（容量 `0x5E0000`）。若设备当前正在运行 `ota_1`，必须先安全切回 `ota_0` 后再更新 `ota_1`。
3. **镜像校验与回读**：只写已校验的 ESP32-S3 `kabu_dual` 应用镜像，写后执行全量回读比对，并二次校验原厂 `ota_0` 摘要一字节未变。禁止用完整镜像、合并镜像、Bootloader 或分区表当作应用刷入。
4. **受控单扇区切槽**：启动槽位选择位于 `otadata` `[0x1D000, 0x1F000)`。仅写未激活的另一 4 KiB 扇区，始终保留原厂有效扇区，禁止整区擦除。
5. **共享存储零侵入**：`ota_0` 与 `ota_1` 共享 NVS 与原厂 SPIFFS（`storage`）。自研固件仅读写独立命名空间 `"kabu_dual"`，严禁调用 `nvs_flash_erase()`、挂载或格式化原厂 `storage`、或烧录 eFuse。

## 出现故障时

- **能正常通信**：优先将下次启动槽切回原厂 `ota_0`（网页「切回原厂固件」、串口 `factory` 或 `python3 tools/safe_ota1.py switch-ota0 --port <串口> --i-have-explicit-user-authorization`），复位后验证原厂固件恢复正常。
- **卡死或反复重启**：KABU AirPlay 2 原厂 Bootloader（ESP-IDF 5.5.0）已证实开启回滚机制：当 `otadata` 扇区 1 处于 `ESP_OTA_IMG_NEW` 首次启动后进入 `PENDING_VERIFY`，若未执行 `confirm` 即复位/崩溃，Bootloader 会自动将其标为 `ABORTED` 并退回原厂 `ota_0`。若已执行 `confirm` 标记为 `VALID`，则经 USB 进入下载模式运行 `safe_ota1.py switch-ota0` 切回原厂。
- **USB 串口消失**：检查数据线、供电与直连电脑 USB 口。必要时参考乐鑫官方 ESP32-S3 文档通过 Boot 引脚手动进入 ROM 下载模式。
- **原厂槽或引导区异常**：仅在常规切槽无法恢复时，使用你本机事先备份的完整 16 MiB 快照全量恢复，并在重启前做全片回读比对。

[乐鑫 OTA 回滚机制](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/ota.html) · [原生 USB 串口](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/usb-serial-jtag-console.html)
