.PHONY: check
check:
	python3 -B tools/check.py
	python3 -B tools/test_checks.py
	python3 -B tools/test_stage1_c.py
	python3 -B tools/test_stage2_c.py
	python3 -B tools/test_stage4_c.py
	python3 -B tools/test_stage6_c.py
	python3 -B tools/test_stage7_ota.py

TOOLS := $(CURDIR)/.tools
export IDF_PATH := $(TOOLS)/pio/packages/framework-espidf
export IDF_TOOLS_PATH := $(TOOLS)/idf-tools
export ESP_ROM_ELF_DIR := $(TOOLS)/idf-tools/tools/esp-rom-elfs/20241011/
export IDF_PYTHON_ENV_PATH := $(TOOLS)/idf
export IDF_COMPONENT_MANAGER := 0
export IDF_VERSION := v5.5
export PATH := $(TOOLS)/idf/bin:$(TOOLS)/pio/packages/toolchain-xtensa-esp-elf/bin:$(PATH)

.PHONY: build
build: check
	test -x .tools/idf/bin/cmake && test -x .tools/idf/bin/ninja
	python3 -B tools/fetch_deps.py --check
	cmake -S . -B build -G Ninja -DIDF_TARGET=esp32s3 -DPYTHON="$(TOOLS)/idf/bin/python" \
		-DPYTHON_DEPS_CHECKED=1 -DSDKCONFIG="$(CURDIR)/build/sdkconfig"
	cmake --build build --target app partition-table --parallel 6
	python3 -B tools/check.py --build build
