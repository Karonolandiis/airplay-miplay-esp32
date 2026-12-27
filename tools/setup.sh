#!/bin/sh
# Project-local dependencies only. No device access.
set -eu
cd "$(dirname "$0")/.."
python=${PYTHON:-python3.13}
"$python" -c 'import sys; sys.exit(0 if sys.version_info[:2]==(3,13) else "Use CPython 3.13")'
export PLATFORMIO_CORE_DIR="$PWD/.tools/pio"
export PLATFORMIO_SETTING_ENABLE_TELEMETRY=no
export IDF_PATH="$PLATFORMIO_CORE_DIR/packages/framework-espidf"
export IDF_TOOLS_PATH="$PWD/.tools/idf-tools"
export PIP_DISABLE_PIP_VERSION_CHECK=1
"$python" -m venv .tools/venv
.tools/venv/bin/python -m pip install 'platformio==6.1.18'
.tools/venv/bin/pio pkg install --global --tool 'platformio/framework-espidf@3.50500.0' \
    --tool 'platformio/toolchain-xtensa-esp-elf@14.2.0+20241119'
# The registry archive omits version.txt. Avoid embedding the parent Git revision as IDF_VER.
grep -q 'IDF_VERSION_MAJOR 5)' "$IDF_PATH/tools/cmake/version.cmake"
grep -q 'IDF_VERSION_MINOR 5)' "$IDF_PATH/tools/cmake/version.cmake"
grep -q 'IDF_VERSION_PATCH 0)' "$IDF_PATH/tools/cmake/version.cmake"
printf 'v5.5.0\n' > "$IDF_PATH/version.txt"
"$python" -m venv .tools/idf
.tools/idf/bin/python -m pip install -r tools/idf-requirements.txt
.tools/idf/bin/python -m pip check
.tools/idf/bin/python "$IDF_PATH/tools/idf_tools.py" install esp-rom-elfs
.tools/idf/bin/python tools/fetch_deps.py
