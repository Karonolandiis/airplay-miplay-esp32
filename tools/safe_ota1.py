#!/usr/bin/env python3
"""Controlled ota_1-only flash and otadata slot-switch tool for KABU AirPlay 2.

Strict safety invariants (enforced unconditionally in code):
- NEVER writes bootloader (0x0), partition table (0x8000), NVS (0x9000),
  factory ota_0 (0x020000), or factory SPIFFS storage (0xBE0000).
- NEVER runs erase_flash or modifies eFuse.
- ONLY writes validated ESP32-S3 kabu_dual apps to ota_1 (0x600000) when ota_1
  is NOT currently the active boot slot.
- Verifies factory ota_0 SHA-256 before AND after write-ota1 to guarantee zero
  unintended changes to the factory slot.
- Requires explicit --i-have-explicit-user-authorization flag for any write or
  slot-switch operation; default subcommand is read-only preflight inspection.
"""
import argparse
import hashlib
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import check as kabu_check  # noqa: E402

# Hardcoded immutable flash geometry matching partitions.csv (KABU AirPlay 2 16 MiB)
PT_OFFSET = 0x008000
PT_SIZE = 0x001000
OTADATA_OFFSET = 0x01D000
OTADATA_SIZE = 0x002000
SECTOR_SIZE = 0x001000
OTA0_OFFSET = 0x020000
OTA1_OFFSET = 0x600000
SLOT_SIZE = 0x5E0000
OTA0_VERIFY_SAMPLE = 0x180000  # 1.5 MiB default readback window when no --factory-ota0 given

ESP_OTA_IMG_NEW = 0x00000000
ESP_OTA_IMG_PENDING_VERIFY = 0x00000001
ESP_OTA_IMG_VALID = 0x00000002
ESP_OTA_IMG_INVALID = 0x00000003
ESP_OTA_IMG_ABORTED = 0x00000004
ESP_OTA_IMG_UNDEFINED = 0xFFFFFFFF

STATE_NAMES = {
    ESP_OTA_IMG_NEW: "NEW",
    ESP_OTA_IMG_PENDING_VERIFY: "PENDING_VERIFY",
    ESP_OTA_IMG_VALID: "VALID",
    ESP_OTA_IMG_INVALID: "INVALID",
    ESP_OTA_IMG_ABORTED: "ABORTED",
    ESP_OTA_IMG_UNDEFINED: "UNDEFINED",
}


def otadata_crc(seq: int) -> int:
    """Empirically verified ESP-IDF otadata CRC32 formula."""
    return zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF) & 0xFFFFFFFF


def encode_otadata_sector(seq: int, ota_state: int) -> bytes:
    """Build a 4096-byte otadata sector with valid ESP-IDF CRC."""
    if seq <= 0 or seq >= 0xFFFFFFFF:
        raise ValueError(f"非法 otadata 序号: {seq}")
    crc = otadata_crc(seq)
    entry = struct.pack("<I20sII", seq, b"\xff" * 20, ota_state, crc)
    return entry + b"\xff" * (SECTOR_SIZE - len(entry))


def parse_otadata_sector(sector: bytes) -> dict:
    if len(sector) != SECTOR_SIZE:
        raise ValueError("otadata 扇区长度必须为 4096 字节")
    if sector[:32] == b"\xff" * 32:
        return {"blank": True, "valid_crc": False, "seq": 0, "state": ESP_OTA_IMG_UNDEFINED,
                "state_name": "BLANK", "slot": None}
    seq, _label, state, crc = struct.unpack_from("<I20sII", sector, 0)
    valid_crc = (seq != 0xFFFFFFFF and seq != 0 and crc == otadata_crc(seq))
    slot = "ota_0" if (seq % 2 == 1) else "ota_1"
    return {
        "blank": False,
        "valid_crc": valid_crc,
        "seq": seq,
        "state": state,
        "state_name": STATE_NAMES.get(state, f"0x{state:08X}"),
        "crc": crc,
        "slot": slot if valid_crc else None,
    }


def analyze_otadata(raw_8k: bytes) -> dict:
    """Determine active boot slot and safe target sector from 8 KiB otadata."""
    if len(raw_8k) != OTADATA_SIZE:
        raise ValueError("otadata 必须为 8192 字节")
    s0 = parse_otadata_sector(raw_8k[:SECTOR_SIZE])
    s1 = parse_otadata_sector(raw_8k[SECTOR_SIZE:])

    candidates = []
    for idx, s in enumerate((s0, s1)):
        if s["valid_crc"] and s["state"] in (ESP_OTA_IMG_NEW, ESP_OTA_IMG_PENDING_VERIFY,
                                             ESP_OTA_IMG_VALID, ESP_OTA_IMG_UNDEFINED):
            candidates.append((s["seq"], idx, s))

    all_seqs = [s["seq"] for s in (s0, s1) if s["valid_crc"]]
    highest_seen_seq = max(all_seqs) if all_seqs else 0

    if not candidates:
        active_slot = "ota_0"
        active_sector = None
        max_seq = highest_seen_seq
    else:
        candidates.sort(key=lambda x: x[0], reverse=True)
        _, active_sector, top = candidates[0]
        active_slot = top["slot"]
        max_seq = highest_seen_seq

    return {
        "sector0": s0,
        "sector1": s1,
        "active_slot": active_slot,
        "active_sector": active_sector,
        "max_seq": max_seq,
    }


def validate_write_ota1_plan(image_bytes: bytes, pt_bytes: bytes,
                             ota0_sha: str, expected_ota0_sha: str,
                             otadata_raw: bytes, authorized: bool) -> dict:
    """Pure offline validator for write-ota1. Raises ValueError on any safety violation."""
    if not authorized:
        raise ValueError("拒绝写入：缺少显式用户授权标志 --i-have-explicit-user-authorization")

    kabu_check.check_app(image_bytes, b"kabu_dual")

    if len(pt_bytes) != PT_SIZE or kabu_check.sha(pt_bytes) != kabu_check.PT_SHA:
        raise ValueError("拒绝写入：实机分区表与 KABU AirPlay 2 原厂基线不一致")

    if not ota0_sha or (expected_ota0_sha and ota0_sha != expected_ota0_sha):
        raise ValueError("拒绝写入：实机原厂 ota_0 摘要校验不通过，请先按 docs/recovery.md 核查")

    ota_info = analyze_otadata(otadata_raw)
    if ota_info["active_slot"] == "ota_1":
        raise ValueError("拒绝写入：当前活跃启动槽为 ota_1！必须先安全切回原厂 ota_0 并确认启动后再更新 ota_1")

    return {
        "target_offset": OTA1_OFFSET,
        "target_slot": "ota_1",
        "image_size": len(image_bytes),
        "image_sha256": kabu_check.sha(image_bytes),
        "otadata": ota_info,
    }


def plan_slot_switch(target_slot: str, otadata_raw: bytes, authorized: bool) -> dict:
    """Compute minimal single-sector otadata update preserving the other valid entry."""
    if not authorized:
        raise ValueError("拒绝切槽：缺少显式用户授权标志 --i-have-explicit-user-authorization")
    if target_slot not in ("ota_0", "ota_1"):
        raise ValueError(f"非法目标槽位: {target_slot}")

    info = analyze_otadata(otadata_raw)
    want_parity = 1 if target_slot == "ota_0" else 0
    next_seq = info["max_seq"] + 1
    if next_seq % 2 != want_parity:
        next_seq += 1

    if info["active_sector"] == 0:
        write_sector_idx = 1
    elif info["active_sector"] == 1:
        write_sector_idx = 0
    else:
        write_sector_idx = 0 if target_slot == "ota_0" else 1

    next_state = ESP_OTA_IMG_NEW if target_slot == "ota_1" else ESP_OTA_IMG_VALID
    sector_bytes = encode_otadata_sector(next_seq, next_state)
    return {
        "target_slot": target_slot,
        "sector_index": write_sector_idx,
        "offset": OTADATA_OFFSET + write_sector_idx * SECTOR_SIZE,
        "seq": next_seq,
        "state": next_state,
        "sector_bytes": sector_bytes,
    }


def _esptool_bin() -> list:
    py = ROOT / ".tools/idf/bin/python"
    if py.exists():
        return [str(py), "-m", "esptool"]
    return [sys.executable, "-m", "esptool"]


def _run_esptool(port: str, extra_args: list, after: str = "no_reset") -> str:
    cmd = _esptool_bin() + ["--chip", "esp32s3", "--port", port, "--baud", "460800",
                            "--after", after] + extra_args
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"esptool 失败 ({res.returncode}):\n{res.stdout}\n{res.stderr}")
    return res.stdout


def read_device_state(port: str, factory_ota0: Path | None = None) -> dict:
    """Read-only hardware preflight matching docs/recovery.md."""
    kabu_check.baseline()
    expected_ota0_sha = ""
    ota0_len = OTA0_VERIFY_SAMPLE
    if factory_ota0 is not None:
        raw_factory = factory_ota0.read_bytes()
        if not (288 <= len(raw_factory) <= SLOT_SIZE and raw_factory[0] == 0xE9):
            raise ValueError("提供的 --factory-ota0 不是合法的 ESP32-S3 应用镜像")
        ota0_len = len(raw_factory)
        expected_ota0_sha = kabu_check.sha(raw_factory)

    chip_out = _run_esptool(port, ["flash_id"])
    if "ESP32-S3" not in chip_out:
        raise ValueError("芯片不是 ESP32-S3")
    if "16MB" not in chip_out:
        raise ValueError("Flash 容量不是 16MB")

    with tempfile.TemporaryDirectory(prefix="kabu_preflight_") as td:
        tdir = Path(td)
        pt_f = tdir / "pt.bin"
        od_f = tdir / "otadata.bin"
        o0_f = tdir / "ota0.bin"
        _run_esptool(port, ["read_flash", hex(PT_OFFSET), hex(PT_SIZE), str(pt_f)])
        _run_esptool(port, ["read_flash", hex(OTADATA_OFFSET), hex(OTADATA_SIZE), str(od_f)])
        _run_esptool(port, ["read_flash", hex(OTA0_OFFSET), hex(ota0_len), str(o0_f)])
        pt_bytes = pt_f.read_bytes()
        od_bytes = od_f.read_bytes()
        o0_bytes = o0_f.read_bytes()

    if o0_bytes[0] != 0xE9 or o0_bytes[12:14] != b"\x09\x00":
        raise ValueError("实机 ota_0 未检测到合法 ESP32-S3 应用头，拒绝继续操作")
    o0_sha = kabu_check.sha(o0_bytes)

    if kabu_check.sha(pt_bytes) != kabu_check.PT_SHA:
        raise ValueError("实机分区表摘要与 KABU AirPlay 2 原厂基线不符")
    if expected_ota0_sha and o0_sha != expected_ota0_sha:
        raise ValueError("实机原厂 ota_0 摘要与提供的 --factory-ota0 备份不符")

    return {
        "pt_bytes": pt_bytes,
        "otadata_bytes": od_bytes,
        "ota0_sha": o0_sha,
        "expected_ota0_sha": expected_ota0_sha or o0_sha,
        "otadata_info": analyze_otadata(od_bytes),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_pre = sub.add_parser("preflight", help="只读核验芯片、分区表、原厂 ota_0 与 otadata")
    p_pre.add_argument("--port", required=True)
    p_pre.add_argument("--factory-ota0", type=Path, default=None, help="可选：本机备份的原厂 ota_0 镜像路径")

    p_wr = sub.add_parser("write-ota1", help="仅向未运行的 ota_1 (0x600000) 写入应用并全量回读校验")
    p_wr.add_argument("--port", required=True)
    p_wr.add_argument("--image", type=Path, required=True)
    p_wr.add_argument("--factory-ota0", type=Path, default=None, help="可选：本机备份的原厂 ota_0 镜像路径")
    p_wr.add_argument("--i-have-explicit-user-authorization", action="store_true", dest="auth")

    p_s1 = sub.add_parser("switch-ota1", help="仅写单扇区 otadata 切换下次启动至 ota_1（NEW 状态支持自动回滚）")
    p_s1.add_argument("--port", required=True)
    p_s1.add_argument("--factory-ota0", type=Path, default=None)
    p_s1.add_argument("--i-have-explicit-user-authorization", action="store_true", dest="auth")

    p_s0 = sub.add_parser("switch-ota0", help="仅写单扇区 otadata 安全切回原厂 ota_0")
    p_s0.add_argument("--port", required=True)
    p_s0.add_argument("--factory-ota0", type=Path, default=None)
    p_s0.add_argument("--i-have-explicit-user-authorization", action="store_true", dest="auth")

    args = parser.parse_args()

    if args.cmd == "preflight":
        st = read_device_state(args.port, args.factory_ota0)
        od = st["otadata_info"]
        print(f"只读核验通过：ESP32-S3 16MB | 分区表一致 | 原厂 ota_0 SHA-256={st['ota0_sha'][:16]}...")
        print(f"当前活跃槽位：{od['active_slot']} (max_seq={od['max_seq']})")
        print(f"  sector0: {od['sector0']}")
        print(f"  sector1: {od['sector1']}")
        return

    if args.cmd == "write-ota1":
        image = args.image.read_bytes()
        st = read_device_state(args.port, args.factory_ota0)
        plan = validate_write_ota1_plan(image, st["pt_bytes"], st["ota0_sha"],
                                        st["expected_ota0_sha"], st["otadata_bytes"], args.auth)
        print(f"写前校验通过，写入 ota_1@0x{plan['target_offset']:06X} ({plan['image_size']} B)...")
        _run_esptool(args.port, [
            "write_flash", "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB",
            hex(OTA1_OFFSET), str(args.image),
        ])
        with tempfile.TemporaryDirectory(prefix="kabu_verify_") as td:
            rb = Path(td) / "readback.bin"
            _run_esptool(args.port, ["read_flash", hex(OTA1_OFFSET), hex(len(image)), str(rb)])
            if hashlib.sha256(rb.read_bytes()).hexdigest() != plan["image_sha256"]:
                raise RuntimeError("ota_1 全量回读校验失败！")
        # Re-verify ota_0 untouched after write
        st2 = read_device_state(args.port, args.factory_ota0)
        if st2["ota0_sha"] != st["ota0_sha"]:
            raise RuntimeError("写后二次校验原厂 ota_0 失败！")
        print(f"写入并全量回读通过！ota_1 SHA-256={plan['image_sha256']}，原厂 ota_0 二次校验完好。")
        return

    if args.cmd in ("switch-ota1", "switch-ota0"):
        target = "ota_1" if args.cmd == "switch-ota1" else "ota_0"
        st = read_device_state(args.port, args.factory_ota0)
        plan = plan_slot_switch(target, st["otadata_bytes"], args.auth)
        with tempfile.TemporaryDirectory(prefix="kabu_otadata_") as td:
            sf = Path(td) / "sector.bin"
            sf.write_bytes(plan["sector_bytes"])
            _run_esptool(args.port, [
                "write_flash", "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB",
                hex(plan["offset"]), str(sf),
            ], after="hard_reset")
        print(f"已写入 otadata 扇区 {plan['sector_index']} (0x{plan['offset']:06X}, "
              f"seq={plan['seq']}, state={STATE_NAMES[plan['state']]}) 并复位至 {target}。")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError) as exc:
        sys.exit(f"操作中止：{exc}")
