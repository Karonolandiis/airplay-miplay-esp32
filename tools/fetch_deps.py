#!/usr/bin/env python3
"""Download and SHA-256 verify pinned offline ESP-IDF 5.5 components into .tools/components."""
import hashlib
import io
import json
import shutil
import sys
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEST_ROOT = ROOT / ".tools" / "components"
MANIFEST = DEST_ROOT / "manifest.json"

DEPS = [
    {
        "name": "mdns",
        "version": "1.13.1",
        "license": "Apache-2.0",
        "url": "https://components-file.espressif.com/components/espressif/mdns/1.13.1/espressif__mdns-v1.13.1.zip",
        "zip_sha256": "8b1047b691343257de210d83ae5b27df9dc8f259b94ce37aa680501867404a74",
    },
    {
        "name": "esp_audio_codec",
        "version": "2.6.2",
        "license": "Espressif Modified MIT",
        "url": "https://components-file.espressif.com/components/espressif/esp_audio_codec/2.6.2/espressif__esp_audio_codec-v2.6.2.zip",
        "zip_sha256": "6f9f06958b195bc3631cc092120ac00e21fa54594ef47c60950503f237bd809e",
    },
    {
        "name": "libsodium",
        "version": "1.0.22~1",
        "license": "ISC",
        "url": "https://components-file.espressif.com/components/espressif/libsodium/1.0.22~1/espressif__libsodium-v1.0.22_1.zip",
        "zip_sha256": "7f037ce4fa81a09f0f7e93688d172a152c9a693a1f8013a7adfd855c6726ff2d",
    },
]


def verify_installed():
    if not MANIFEST.is_file():
        return False
    try:
        recorded = json.loads(MANIFEST.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    expected = {d["name"]: d["zip_sha256"] for d in DEPS}
    if recorded != expected:
        return False
    return all((DEST_ROOT / d["name"] / "CMakeLists.txt").is_file() for d in DEPS)


def fetch_all(force=False):
    if not force and verify_installed():
        print("离线组件已就绪且校验一致：", ", ".join(f"{d['name']}@{d['version']}" for d in DEPS))
        return
    DEST_ROOT.mkdir(parents=True, exist_ok=True)
    recorded = {}
    for dep in DEPS:
        print(f"下载 {dep['name']}@{dep['version']} ({dep['license']}) ...")
        raw = urllib.request.urlopen(dep["url"], timeout=60).read()
        actual = hashlib.sha256(raw).hexdigest()
        if actual != dep["zip_sha256"]:
            raise ValueError(
                f"{dep['name']} SHA-256 不匹配: 期望 {dep['zip_sha256']} 实际 {actual}"
            )
        target = DEST_ROOT / dep["name"]
        if target.exists():
            shutil.rmtree(target)
        target.mkdir(parents=True)
        with zipfile.ZipFile(io.BytesIO(raw)) as zf:
            for member in zf.infolist():
                resolved = (target / member.filename).resolve()
                if target.resolve() not in resolved.parents and resolved != target.resolve():
                    raise ValueError(f"非法归档路径: {member.filename}")
            zf.extractall(target)
        recorded[dep["name"]] = actual
        print(f"  校验通过: {actual[:16]}...")
    MANIFEST.write_text(json.dumps(recorded, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print("所有离线组件已锁定并写入", MANIFEST)


def main():
    check_only = "--check" in sys.argv
    force = "--force" in sys.argv
    if check_only:
        if not verify_installed():
            sys.exit("离线组件缺失或版本不匹配，请先运行 python3 tools/fetch_deps.py")
        print("离线组件清单通过：", ", ".join(f"{d['name']}@{d['version']}" for d in DEPS))
        return
    fetch_all(force=force)


if __name__ == "__main__":
    main()
