SDK_ROOT ?= $(abspath ../luckfox-pico)
CROSS ?= $(SDK_ROOT)/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-
CC := $(CROSS)gcc
CXX := $(CROSS)g++
SYSROOT ?= $(SDK_ROOT)/sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot
MEDIA ?= $(SDK_ROOT)/output/out/media_out
DEPS_ROOT ?= $(CURDIR)/.deps/media
DEPS ?= $(DEPS_ROOT)/install
TIRTC ?= $(abspath ../tirtc-rv1103)
BUILD ?= build
UI ?= 1
KWS ?= 0
# Optional official RKNN SDK headers. Runtime is supplied by the board image.
RKNN_INCLUDE ?=
KWS_RUNTIME ?= $(CURDIR)/.deps/kws-runtime
# Use CPU/NEON by default. The optional CMA/RGA path handles the rotated
# 320x240 downlink in the 720x512 call viewport.
VIDEO_RGA ?= 0
RGA_DIR ?= $(SDK_ROOT)/media/rga/out
APP_VERSION ?= xiaotai-rv1106-dev
# The package label names a deployment, not the version compared by the server.
override FIRMWARE_VERSION := 2.1.6
PRODUCT := ../../../../product
CORE := vendor/device-core/src
CPPFLAGS += -I$(PRODUCT)/include
CPPFLAGS += -D_GNU_SOURCE -I../../../../platforms/common/include -Iinclude -I$(CORE) -I$(TIRTC)/include -I$(DEPS)/include -I$(SYSROOT)/usr/include -I$(MEDIA)/include
CPPFLAGS += $(addprefix -I,$(shell find $(MEDIA)/include/rkaiq -type d))
CPPFLAGS += -DDEVICE_SIM_CHIP_MODEL=\"RV1106\" -DDEVICE_SIM_BOARD_MODEL=\"Luckfox-Pico-Ultra-W\" -DDEVICE_SIM_FIRMWARE_VERSION=\"$(FIRMWARE_VERSION)\"
CFLAGS += --sysroot=$(SYSROOT) -std=gnu11 -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -O2 -g -Wall -Wextra -pthread -fstack-protector-strong -ffunction-sections -fdata-sections
CXXFLAGS = $(filter-out -std=gnu11,$(CFLAGS)) -std=c++17 -fno-rtti -fno-exceptions -fno-threadsafe-statics
LDFLAGS += --sysroot=$(SYSROOT) -pthread -Wl,--gc-sections -Wl,-z,relro,-z,now -Wl,--disable-new-dtags -Wl,-rpath,'$$ORIGIN/../lib'
LDFLAGS += -Wl,-rpath-link,$(MEDIA)/lib -Wl,-rpath-link,$(SYSROOT)/usr/lib -Wl,-rpath-link,$(DEPS)/lib
LDLIBS += $(TIRTC)/lib/libTiRTC.a -L$(DEPS)/lib -L$(SYSROOT)/usr/lib -L$(MEDIA)/lib -lmosquitto -lopus -lcurl -lcjson -lssl -lcrypto -lrockit -lrkaiq -ljpeg -lm -ldl
SOURCES := $(filter-out $(CORE)/reference_main.c,$(wildcard $(CORE)/*.c)) $(filter-out src/app_supervisor.c,$(wildcard src/*.c))
SOURCES += $(filter-out src/services/kws_features.c src/services/wakeword_service.c,$(wildcard src/services/*.c))
ifeq ($(KWS),1)
SOURCES := $(filter-out src/kws_model_stub.c,$(SOURCES))
SOURCES += src/services/kws_features.c src/services/wakeword_service.c
endif
SOURCES += src/platform/video_rga.c
ifneq ($(strip $(RKNN_INCLUDE)),)
CPPFLAGS += -DAPP_WITH_RKNN=1 -isystem $(RKNN_INCLUDE)
endif
ifeq ($(VIDEO_RGA),1)
CPPFLAGS += -DAPP_VIDEO_RGA=1 -I$(RGA_DIR)/include/rga
LDLIBS += -L$(RGA_DIR)/lib -lrga
endif
ifeq ($(UI),1)
RK_PLATFORM := ../../../../platforms/rk
CPPFLAGS += -DAPP_WITH_UI=1 -DLV_CONF_INCLUDE_SIMPLE -Iconfig/lvgl -Ivendor/lvgl -I$(RK_PLATFORM)/include
SOURCES += $(wildcard src/ui/*.c) $(shell find vendor/lvgl/src -name '*.c')
DISPLAY_OBJECT := $(BUILD)/platform/display_fbdev.o
$(BUILD)/src/ui/app_ui.o: $(PRODUCT)/assets/qr/wx_xiaotai.png
endif
OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(SOURCES)) $(DISPLAY_OBJECT)
OBJECTS += $(BUILD)/product/xiaotai_ai_protocol.o $(BUILD)/product/xiaotai_contacts.o
APP_LINKER := $(CC)
APP_LINK_FLAGS = $(CFLAGS) $(LDFLAGS)
ifeq ($(KWS),1)
CPPFLAGS += -DAPP_WITH_KWS=1 -isystem $(KWS_RUNTIME)/include -I$(BUILD)/generated
CPPFLAGS += -DTFLM_REMOVE_VIRTUAL_DELETE -DTF_LITE_DISABLE_X86_NEON -DFLATBUFFERS_LOCALE_INDEPENDENT=0 -DFLATBUFFERS_PREFER_PRINTF=1
OBJECTS += $(BUILD)/src/kws_model.o
KWS_LIBRARY := $(KWS_RUNTIME)/lib/libtensorflow-microlite.a
LDLIBS := $(KWS_LIBRARY) $(LDLIBS)
APP_LINKER := $(CXX)
APP_LINK_FLAGS = $(CXXFLAGS) $(LDFLAGS) -static-libstdc++ -static-libgcc
endif

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
.PHONY: all clean FORCE
all: $(BUILD)/luckfox-tirtc $(BUILD)/tirtcctl $(BUILD)/tirtc-supervisor

# Make does not otherwise notice a changed compiler, feature set or version
# when a developer reuses BUILD. Keep the timestamp for identical settings.
$(BUILD)/.build-options: private export RV_BUILD_OPTIONS := $(CC)|$(CXX)|$(CPPFLAGS)|$(CFLAGS)|$(CXXFLAGS)|$(LDFLAGS)|$(LDLIBS)
$(BUILD)/.build-options: FORCE
	@mkdir -p $(dir $@)
	@set -e; tmp="$@.$$$$"; printf '%s\n' "$$RV_BUILD_OPTIONS" > "$$tmp"; \
	  if cmp -s "$$tmp" "$@"; then rm -f "$$tmp"; else mv -f "$$tmp" "$@"; fi

# Only recompile the reporting object on an otherwise incremental build.
# Counters are per checkout, shared across package labels and RKNN variants.
$(BUILD)/build-number: FORCE
	@mkdir -p $(dir $@) .deps
	@set -eu; exec 9>.deps/build-number.lock; flock 9; \
	  n=0; if test -e .deps/BUILD_NUMBER; then n=$$(cat .deps/BUILD_NUMBER); fi; \
	  case "$$n" in ''|*[!0-9]*|0?*) echo "Invalid .deps/BUILD_NUMBER" >&2; exit 2;; esac; \
	  test "$$n" -lt 2147483647; echo $$((n + 1)) > .deps/BUILD_NUMBER.tmp; \
	  mv .deps/BUILD_NUMBER.tmp .deps/BUILD_NUMBER; cp .deps/BUILD_NUMBER "$@"
$(BUILD)/$(CORE)/device_flow.o: $(BUILD)/build-number
$(BUILD)/$(CORE)/device_flow.o: private CPPFLAGS += -DDEVICE_SIM_BUILD_NUMBER=$$(cat "$(BUILD)/build-number")

$(BUILD)/product/%.o: $(PRODUCT)/src/%.c Makefile $(BUILD)/.build-options
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) -I$(SYSROOT)/usr/include/cjson $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/tirtc-supervisor: src/app_supervisor.c Makefile $(BUILD)/.build-options
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $<
$(BUILD)/luckfox-tirtc: private export RV_APP_VERSION := $(APP_VERSION)
# The manifest is written by the link recipe. Recover a partial build by
# relinking before certifying the binary and its version for packaging.
ifeq ($(wildcard $(BUILD)/features.json),)
$(BUILD)/luckfox-tirtc: FORCE
endif
$(BUILD)/luckfox-tirtc: $(OBJECTS) $(TIRTC)/lib/libTiRTC.a $(KWS_LIBRARY)
	$(APP_LINKER) $(APP_LINK_FLAGS) -o $@ $(OBJECTS) $(LDLIBS)
	@python3 -c 'import hashlib, json, os, pathlib, sys; print(json.dumps({ \
		"firmware_family": "xiaotai", "firmware_version": "$(FIRMWARE_VERSION)", \
		"build_number": int(pathlib.Path(sys.argv[1]).with_name("build-number").read_text()), \
		"app_version": os.environ["RV_APP_VERSION"], "app_sha256": hashlib.sha256(pathlib.Path(sys.argv[1]).read_bytes()).hexdigest(), \
		"wakeword": $(if $(filter 1,$(KWS)),True,False), "vision_rknn": $(if $(strip $(RKNN_INCLUDE)),True,False)}))' "$@" > $(BUILD)/features.json.tmp
	@mv $(BUILD)/features.json.tmp $(BUILD)/features.json
$(BUILD)/tirtcctl: $(BUILD)/luckfox-tirtc
	ln -sf luckfox-tirtc $@
$(BUILD)/%.o: %.c Makefile $(BUILD)/.build-options
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
ifeq ($(UI),1)
$(DISPLAY_OBJECT): $(RK_PLATFORM)/src/display_fbdev.c Makefile $(BUILD)/.build-options
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
endif
$(BUILD)/generated/kws_model_data.inc: assets/kws/nihaoxiaotai-v9.3.tflite scripts/embed-kws-model.py
	python3 scripts/embed-kws-model.py $< $@
$(BUILD)/src/kws_model.o: src/kws_model.cpp $(BUILD)/generated/kws_model_data.inc Makefile $(BUILD)/.build-options
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@
-include $(OBJECTS:.o=.d)
clean:
	@test "$(BUILD)" = build
	rm -rf build
