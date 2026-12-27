"""ESP-IDF wrapper: allow the local ELF converter only, never a serial command."""
import subprocess
import sys


def allowed(args):
    return args[:3] == ["--chip", "esp32s3", "elf2image"]


if __name__ == "__main__":
    args = sys.argv[2:]
    if not allowed(args):
        sys.exit("KABU 仅允许本地 elf2image，已阻止设备操作。")
    sys.exit(subprocess.call([sys.executable, "-m", "esptool", *args]))
