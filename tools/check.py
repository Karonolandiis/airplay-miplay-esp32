"""Offline checks only. This module never opens a serial port."""
import argparse
import csv
import functools
import hashlib
import operator
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# Deterministic SHA-256 of the padded 4096-byte KABU AirPlay 2 (16 MiB) partition table.
PT_SHA = "92fa38c05ee1ad59b4ae5fa8bdb91adc66cf155b12e61048dc645ac6d1049572"
SLOT_SIZE = 0x5E0000


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def table_bytes():
    # Match the exact seven KABU AirPlay 2 factory partition records.
    types = {"app": 0, "data": 1}
    subtypes = {"nvs": 2, "phy": 1, "nvs_keys": 4, "ota": 0,
                "ota_0": 16, "ota_1": 17, "spiffs": 130}
    entries = bytearray()
    with (ROOT / "partitions.csv").open(encoding="utf-8") as f:
        for row in csv.reader(f):
            if not row or row[0].startswith("#"):
                continue
            name, kind, subtype, start, size, flags = map(str.strip, row)
            require(not flags and len(name.encode()) <= 15, "分区名或标志异常")
            entries.extend(struct.pack("<HBBII16sI", 0x50AA, types[kind],
                                       subtypes[subtype], int(start, 0),
                                       int(size, 0), name.encode(), 0))
    return entries + b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(entries).digest()


def make_synthetic_app(project: bytes) -> bytes:
    """Construct a minimal valid ESP32-S3 app image for offline unit tests."""
    # 24-byte ESP image header + 8-byte segment header + 256-byte esp_app_desc_t
    hdr = bytearray(24)
    hdr[0] = 0xE9           # magic
    hdr[1] = 1              # segment count
    hdr[12:14] = b"\x09\x00"  # ESP32-S3 chip_id = 9
    hdr[23] = 1             # hash_appended = 1

    desc = bytearray(256)
    desc[0:4] = bytes.fromhex("3254cdab")  # ESP_APP_DESC_MAGIC_WORD
    desc[48:80] = project[:31].ljust(32, b"\x00")
    seg_hdr = struct.pack("<II", 0x3C020020, len(desc))

    body = bytearray(hdr) + seg_hdr + desc
    checksum = functools.reduce(operator.xor, desc, 0xEF)
    end = (len(body) + 16) & ~15
    body.extend(b"\x00" * (end - len(body)))
    body[end - 1] = checksum
    body.extend(hashlib.sha256(body[:end]).digest())
    return bytes(body)


def check_app(image, project):
    """Reject merged, truncated, wrong-target and oversized application files."""
    require(288 <= len(image) <= SLOT_SIZE, "应用长度超出范围")
    require(image[0] == 0xE9 and 1 <= image[1] <= 16, "ESP 镜像头异常")
    require(image[12:14] == b"\x09\x00" and image[23] == 1,
            "需要带 SHA-256 的 ESP32-S3 应用")
    require(image[32:36] == bytes.fromhex("3254cdab") and
            image[80:112].split(b"\0")[0] == project, "应用描述或项目名异常")
    pos, checksum = 24, 0xEF
    for _ in range(image[1]):
        require(pos + 8 <= len(image), "段头缺失")
        size = struct.unpack_from("<I", image, pos + 4)[0]
        pos += 8
        require(pos + size <= len(image), "镜像数据段越界")
        checksum = functools.reduce(operator.xor, image[pos:pos + size], checksum)
        pos += size
    end = (pos + 16) & ~15
    require(end + 32 == len(image), "镜像尾部长度异常")
    require(image[end - 1] == checksum, "段校验失败")
    require(hashlib.sha256(image[:end]).digest() == image[end:], "镜像摘要错误")


def check_build(folder):
    # Inspect the generated rules as data. Never run serial targets as a test.
    rules = (folder / "build.ninja").read_text().splitlines()
    serial = [line for line in rules if "SERIAL_TOOL_ARGS=" in line
              and ("write_flash" in line or "erase_flash" in line)]
    require(serial and all("/tools/image_only.py;" in line for line in serial),
            "构建系统的串口写入路径未受保护")
    pt = (folder / "partition_table" / "partition-table.bin").read_bytes()
    require(len(pt) <= 4096 and sha(pt.ljust(4096, b"\xff")) == PT_SHA,
            "生成的分区表与 KABU AirPlay 2 原厂布局不一致")
    app = (folder / "kabu_dual.bin").read_bytes()
    check_app(app, b"kabu_dual")
    print(f"编译产物通过：分区表一致，ESP32-S3 应用 {len(app)}/{SLOT_SIZE} 字节")
    print("应用 SHA-256", sha(app))


def baseline():
    pt = table_bytes().ljust(4096, b"\xff")
    require(sha(pt) == PT_SHA, "partitions.csv 与 KABU AirPlay 2 原厂分区表摘要不符")
    print("分区表基线通过：KABU AirPlay 2 16 MiB 原厂布局（ota_0 保留 / ota_1 专用）")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, help="额外检查本地构建目录")
    args = parser.parse_args()
    baseline()
    if args.build:
        check_build(args.build)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, struct.error) as exc:
        sys.exit(f"校验失败：{exc}")
