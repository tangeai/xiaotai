include $(TOP)/$(TIRTC_DIR)/board_compat/board_compat.mk

CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR) -I $(TOP)/$(TIRTC_DIR)/port -I $(TOP)/$(TIRTC_DIR)/ui -I $(TOP)/$(TIRTC_DIR)/network
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/resources -I $(TOP)/$(TIRTC_DIR)/storage
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/status
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/preferences
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/keys
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/platform
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/ai -I $(TOP)/$(TIRTC_DIR)/media -I $(TOP)/$(TIRTC_DIR)/resource_store
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/group
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/contacts -I $(TOP)/$(TIRTC_DIR)/calls -I $(TOP)/$(TIRTC_DIR)/video
CFLAGS_INC += -I $(TOP)/$(TIRTC_DIR)/ui/assets -I $(TOP)/$(TIRTC_DIR)/ui/fonts
CFLAGS_DEFS += -DLV_CONF_PATH=$(TOP)/$(TIRTC_DIR)/ui/lv_conf.h
EXDEMO_LVGL_USE_SOURCE_LIB := y

TIRTC_UI_CFILES := $(wildcard $(TOP)/$(TIRTC_DIR)/ui/*.c) \
                  $(wildcard $(TOP)/$(TIRTC_DIR)/ui/*/*.c) \
                  $(wildcard $(TOP)/$(TIRTC_DIR)/ui/*/*/*.c)
# Storage compiles only wrappers; vendor littlefs is included once by the
# namespaced wrapper, avoiding duplicate SDK lfs_* implementations.
TIRTC_UI_ASSET_MODE ?= external
ifeq ($(filter $(TIRTC_UI_ASSET_MODE),external embedded),)
$(error Unsupported TIRTC_UI_ASSET_MODE "$(TIRTC_UI_ASSET_MODE)")
endif
ifeq ($(TIRTC_UI_ASSET_MODE),embedded)
CFLAGS_DEFS += -DTIRTC_EMBEDDED_UI_ASSETS=1
TIRTC_STORAGE_CFILES :=
TIRTC_ASSET_CFILES := $(TOP)/$(TIRTC_DIR)/resource_store/embedded_assets.c
else
TIRTC_STORAGE_CFILES := $(wildcard $(TOP)/$(TIRTC_DIR)/storage/*.c) \
                       $(TOP)/$(TIRTC_DIR)/storage/examples/tirtc_storage_example.c
TIRTC_ASSET_CFILES := $(TOP)/$(TIRTC_DIR)/resource_store/assets.c \
                      $(TOP)/$(TIRTC_DIR)/resource_store/asset_io.c \
                      $(TOP)/$(TIRTC_DIR)/resource_store/font_cache.c
endif
TIRTC_NETWORK_CFILES := $(wildcard $(TOP)/$(TIRTC_DIR)/network/*.c)
TIRTC_PLATFORM_CFILES := $(wildcard $(TOP)/$(TIRTC_DIR)/platform/*.c)
TIRTC_CALL_CFILES := $(wildcard $(TOP)/$(TIRTC_DIR)/contacts/*.c) \
                    $(wildcard $(TOP)/$(TIRTC_DIR)/calls/*.c) \
                    $(wildcard $(TOP)/$(TIRTC_DIR)/video/*.c)
ifneq ($(TIRTC_ASSET_INSTALLER),y)
include $(TOP)/$(TIRTC_DIR)/runtime/runtime.mk
CFLAGS_DEFS += -DHWDEMO_GROUP_ROOM_EN
ifneq ($(TIRTC_UI_ASSET_MODE),embedded)
CFLAGS_DEFS += -DTIRTC_EXTERNAL_UI_ASSETS=1
endif
ifeq ($(BOARD_PROFILE),nt26f9d0_prodisplay)
include $(TIRTC_BOARD_PROFILE_DIR)/audio.mk
else
# Preserve the verified F6D_D late-buffer protection in normal AEC builds.
# A non-AEC fallback build has no 3A callbacks to intercept.
TIRTC_AUDIO_FREE_GUARD_EN ?= $(TIRTC_AUDIO_AEC_EN)
ifeq ($(filter y n,$(TIRTC_AUDIO_FREE_GUARD_EN)),)
$(error TIRTC_AUDIO_FREE_GUARD_EN must be y or n)
endif
ifeq ($(TIRTC_AUDIO_FREE_GUARD_EN),y)
ifneq ($(TIRTC_AUDIO_AEC_EN),y)
$(error The F6D_D audio free guard requires TIRTC_AUDIO_AEC_EN=y)
endif
CFLAGS_DEFS += -DTIRTC_AUDIO_FREE_GUARD_ENABLE=1
LDFLAGS += -Wl,--wrap=audioFreeRecordBuf
LDFLAGS += -Wl,--wrap=halSetVoiceEngRetCallback
# These private entries exist in the pinned base ELF, but are absent
# from lib_baseapi's public exports. Thumb entry addresses are valid only
# with the exact F6D_D ELF hash checked below; never enable for another base.
LDFLAGS += -Wl,--defsym=ccioGetAudioServEnt=0x00934725
LDFLAGS += -Wl,--defsym=ccioRbufGetFreePcbCnt=0x009290d1
LDFLAGS += -Wl,--defsym=ccioRbufUngetPtUlPcb=0x00928f4d
LDFLAGS += -Wl,--defsym=pro_audio_pcb_pool=0x080600a8
LDFLAGS += -Wl,--defsym=halSetVoiceEngRetCallback=0x00a27c31
endif
# Keep the stream ABI tied to the official archive tested by Lite. No SDK
# sources are patched; a changed vendor binary requires another contract audit.
ifeq ($(filter y n,$(TIRTC_AUDIO_AEC_EN)),)
$(error TIRTC_AUDIO_AEC_EN must be y or n)
endif
ifeq ($(TIRTC_AUDIO_AEC_EN),y)
TIRTC_AUDIO_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libliot_audio2.a"))
ifneq ($(TIRTC_AUDIO_SHA256),2307921e29b8930f1de61009c9519f0d70c8efe3d1cbfe02d5b4bb86b9ab9cbb)
$(error F6D_D audio library changed; re-audit the AEC stream contracts)
endif
CFLAGS_DEFS += -DDEMO_AI_AUDIO_AEC_ENABLE=1 -DDEMO_AI_AUDIO_AEC_DELAY=$(TIRTC_AUDIO_AEC_DELAY)
CFLAGS_DEFS += -DFEATURE_LIERDA_AUDIO_3A -DFEATURE_SUPPORT_APP_PCM_MEM_POOL
else
CFLAGS_DEFS += -DDEMO_AI_AUDIO_AEC_ENABLE=0
endif
endif # F6D_D audio / independent F9D_D audio contract
# Command-line backend changes must also rebuild existing product objects.
ifeq ($(BOARD_PROFILE),nt26f9d0_prodisplay)
TIRTC_F9_MEDIA_FLAGS := $(if $(filter y,$(TIRTC_CALL_MEDIA_DIAGNOSTICS)),1,0) $(if $(filter y,$(TIRTC_VIDEO_PERF_DIAGNOSTICS)),1,0) $(if $(filter y,$(TIRTC_LOCAL_ACK_ENABLE)),1,0)
endif
# The HM Pro release includes the recorder. Application-only builds can opt out.
TIRTC_RECORDER ?= $(if $(filter nt26f9d0_prodisplay,$(BOARD_PROFILE)),y,n)
ifneq ($(TIRTC_RECORDER),n)
ifneq ($(TIRTC_RECORDER),y)
$(error TIRTC_RECORDER must be y or n)
endif
endif
ifeq ($(TIRTC_RECORDER),y)
ifneq ($(BOARD_PROFILE)/$(TIRTC_AUDIO_AEC_EN),nt26f9d0_prodisplay/y)
$(error HM recorder needs F9D_D and the AEC capture worker)
endif
CFLAGS_DEFS += -DTIRTC_RECORDER=1 -DTIRTC_RECORDER_DMA=1
LDFLAGS += -Wl,--wrap=Liot_I2sInit
# Recorder-only Thumb entries for halI2cInit/DeInit. The base ELF is
# pinned by boards/f9d_d/abi.mk. Never use them with a different image.
ifneq ($(word 1,$(shell sha256sum "$(BASEPKG_MDM_DIR)/ap_lierda_app.elf")),9a207e256c2ef91eb98dc09e094a729275aa02118d073bd0d0baef1173462815)
$(error The recorder requires the verified F9D_D 1.7.0 control bus ABI)
endif
LDFLAGS += -Wl,--defsym=recorder_bus_acquire=0x0092d5e1
LDFLAGS += -Wl,--defsym=recorder_bus_release=0x0092d695
CFLAGS_INC += -I $(TOP)/components/thirdparty/mbedtls
endif
TIRTC_BUILD_SETTINGS := $(strip $(if $(filter y,$(TIRTC_RECORDER)),recorder) $(TIRTC_AUDIO_AEC_EN) $(TIRTC_AUDIO_AEC_DELAY) $(TIRTC_AUDIO_FREE_GUARD_EN) $(TIRTC_F9_MEDIA_FLAGS))
TIRTC_AEC_STAMP := $(BUILDDIR)/pro_aec_config.h
# The bundled shell has read/test built-ins but does not include cmp.
TIRTC_AEC_STAMP_UPDATE := $(shell mkdir -p "$(BUILDDIR)"; tirtc_aec_previous=''; if test -f "$(TIRTC_AEC_STAMP)"; then IFS= read -r tirtc_aec_previous < "$(TIRTC_AEC_STAMP)"; fi; if test "$$tirtc_aec_previous" != '$(TIRTC_BUILD_SETTINGS)'; then printf '%s\n' '$(TIRTC_BUILD_SETTINGS)' > "$(TIRTC_AEC_STAMP)"; fi)
endif
# The D SDK OS restores the scheduler itself. The remaining binary contracts
# were re-audited against the complete official F6D_D package.
ifeq ($(MODEMPKG),F6D_D)
TIRTC_MQTT_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libliot_mqtts.a"))
ifneq ($(TIRTC_MQTT_SHA256),e2cb8a61ddcca04d63fdc671e293b78454727a064c31d453b2bb06d276a33746)
$(error F6D_D libliot_mqtts.a changed; review asynchronous MQTT cleanup compatibility)
endif
CFLAGS_DEFS += -DTIRTC_MQTT_F6D_ABI_VERIFIED=1

# App-only camera DMA completion fence. The SDK's frame-end IRQ and DMA-end
# callback release the same capture semaphore; wait for the latter explicitly.
# The copied callback table ABI also depends on the base ELF hash below.
TIRTC_CSPI_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libliot_cspi.a"))
TIRTC_CAMERA_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libliot_camera.a"))
TIRTC_CAMERA_HEADER_SHA256 := $(word 1,$(shell sha256sum "$(TOP)/components/kernel/lierda_api/liot_camera/liot_camera.h"))
ifneq ($(TIRTC_CSPI_SHA256),177b27bf03ce11fdac4dcbeafc3dceac7f85ca9078223c24cd09226e128a7c2d)
$(error F6D_D libliot_cspi.a changed; review the camera DMA completion fence)
endif
ifneq ($(TIRTC_CAMERA_SHA256),3cbaaed84d6b967be211781b844f2ab4b83d377f515dee266daf0f34116c0311)
$(error F6D_D libliot_camera.a changed; review the camera DMA completion fence)
endif
ifneq ($(TIRTC_CAMERA_HEADER_SHA256),e173ef09a0539d79bbb5c41537ffd47f9cb0263afb9b9663ca63cde67fd2ee09)
$(error F6D_D liot_camera.h changed; review the camera DMA completion fence ABI)
endif
CFLAGS_DEFS += -DTIRTC_CAMERA_F6D_ABI_VERIFIED=1
ifneq ($(TIRTC_ASSET_INSTALLER),y)
LDFLAGS += -Wl,--wrap=liot_cspi_get_intf
endif

# Video buffer sizes and JPEG DecodeLine ownership are verified against these
# untouched SDK artifacts. A vendor upgrade requires a fresh contract audit.
TIRTC_JPEG_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libmm_jpeg.a"))
TIRTC_VIDEO_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libmm_videoutil.a"))
TIRTC_JPEG_HEADER_SHA256 := $(word 1,$(shell sha256sum "$(TOP)/components/kernel/ecapi/PLAT/prebuild/PLAT/inc/mm_jpeg_if.h"))
ifneq ($(TIRTC_JPEG_SHA256),07979ccc137d323b7e86715abed5ef416748dcb1f43f8d216ca6de192654e032)
$(error F6D_D libmm_jpeg.a changed; review JPEG buffers and DecodeLine ownership)
endif
ifneq ($(TIRTC_VIDEO_SHA256),b534ae2cb5c90d5d29da2550d715ac281997fdbcc429dfca39938ccec758242e)
$(error F6D_D libmm_videoutil.a changed; review video buffer contract)
endif
ifneq ($(TIRTC_JPEG_HEADER_SHA256),5b9b583c78e0eda11935d2eeafc356ac82ed909598050865cb7cc58aeffed644)
$(error F6D_D mm_jpeg_if.h changed; review JPEG API contract)
endif
# The read-only LFS_stat entry preserves NOENT, unlike liot_stat/NVM wrappers.
# Gate its signature/layout/error contract against the audited base package.
TIRTC_PREFS_BASE_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/ap_lierda_app.elf"))
TIRTC_PREFS_API_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/lib_baseapi.a"))
TIRTC_PREFS_NV_SHA256 := $(word 1,$(shell sha256sum "$(TIRTC_BOARD_BASEPKG)/lib/libliot_nv.a"))
ifneq ($(TIRTC_PREFS_BASE_SHA256),9553cae08079eab350557b86d5474464ffabb3086e7055739c7b57fccc930c3d)
$(error F6D_D base ELF changed; review preference stat error compatibility)
endif
ifneq ($(TIRTC_PREFS_API_SHA256),c5df45aa9df60fdb53fb176a72964f90b84b5900185b80777a3c5991988a00ba)
$(error F6D_D lib_baseapi.a changed; review preference stat ABI)
endif
ifneq ($(TIRTC_PREFS_NV_SHA256),663a0e0fb53b5dd56436d3bf2d4e6f0c3f758434b99a1e7b735e869a209ab766)
$(error F6D_D libliot_nv.a changed; review preference NVM return/path semantics)
endif
CFLAGS_DEFS += -DTIRTC_PREFS_F6D_ABI_VERIFIED=1
else ifneq ($(BOARD_PROFILE),nt26f9d0_prodisplay)
$(error This standalone board port is verified only against F6D_D)
endif
TIRTC_CFILES := $(TOP)/$(TIRTC_DIR)/user_main.c \
                $(TOP)/$(TIRTC_DIR)/remote/tirtc_remote.c \
                $(wildcard $(TOP)/$(TIRTC_DIR)/group/*.c) \
                $(TOP)/$(TIRTC_DIR)/port/tirtc_port.c \
                $(TIRTC_NETWORK_CFILES) \
                $(TIRTC_PLATFORM_CFILES) \
                $(TIRTC_CALL_CFILES) \
                $(TIRTC_RUNTIME_CFILES) \
                $(TOP)/$(TIRTC_DIR)/ai/tirtc_ai.c \
                $(TOP)/$(TIRTC_DIR)/ai/ai_call_protocol.c \
                $(TOP)/$(TIRTC_DIR)/preferences/tirtc_preferences.c \
                $(TOP)/$(TIRTC_DIR)/keys/tirtc_keys.c \
                $(TOP)/$(TIRTC_DIR)/media/audio_device.c \
                $(TOP)/$(TIRTC_DIR)/media/g711_codec.c \
                $(TOP)/$(TIRTC_DIR)/media/opus_codec.c \
                $(TIRTC_ASSET_CFILES) \
                $(TOP)/$(TIRTC_DIR)/resources/tirtc_resources.c \
                $(TOP)/$(TIRTC_DIR)/resources/tirtc_resources_layout.c \
                $(TOP)/$(TIRTC_DIR)/resources/tirtc_resources_workers.c \
                $(TOP)/$(TIRTC_DIR)/status/tirtc_status.c \
                $(TIRTC_STORAGE_CFILES) \
                $(TIRTC_UI_CFILES)
ifeq ($(TIRTC_LOCAL_ACK_ENABLE),y)
CFLAGS_DEFS += -DTIRTC_LOCAL_ACK_ENABLE=1
TIRTC_CFILES += $(TOP)/$(TIRTC_DIR)/media/local_ack.c
endif
ifeq ($(TIRTC_AUDIO_FREE_GUARD_EN),y)
TIRTC_CFILES += $(TOP)/$(TIRTC_DIR)/media/audio_free_guard.c
endif
# Keep archive order stable when enabling the recorder on an incremental build.
ifeq ($(TIRTC_RECORDER),y)
TIRTC_CFILES += $(TOP)/$(TIRTC_DIR)/recorder/recorder.c \
                $(TOP)/$(TIRTC_DIR)/recorder/storage.c \
                $(TOP)/$(TIRTC_DIR)/recorder/ogg.c \
                $(TOP)/$(TIRTC_DIR)/recorder/upload.c \
                $(TOP)/$(TIRTC_DIR)/recorder/https.c \
                $(TOP)/$(TIRTC_DIR)/recorder/page.c
endif
ifeq ($(TIRTC_ASSET_INSTALLER),y)
# Temporary resource installer uses the same base package / APP region.
# It contains original resource bytes, with no RTC or UI application linked.
BUILD_THPART_LVGL_ENABLE := n
BUILD_THPART_CJSON_ENABLE := n
BUILD_THPART_MBEDTLS_ENABLE := n
BUILD_THPART_LWIP_ENABLE := n
BUILD_DRIVER_LCD_EN := n
BUILD_DRIVER_CAMERA_EN := n
BUILD_DRIVER_TP_EN := n
TIRTC_CFILES := $(TIRTC_STORAGE_CFILES) \
                $(TOP)/$(TIRTC_DIR)/resource_store/installer_main.c \
                $(TOP)/$(TIRTC_DIR)/resource_store/asset_installer.c \
                $(TOP)/$(TIRTC_DIR)/resource_store/asset_io.c \
                $(TOP)/$(TIRTC_DIR)/resource_store/installer_blob.c
endif
CUSTOM_COBJSTEMP := $(patsubst $(TOP)/%.c,%.o,$(TIRTC_CFILES))
CUSTOM_COBJS := $(addprefix $(BUILDDIR)/,$(CUSTOM_COBJSTEMP))
PP_FILES += $(CUSTOM_COBJS:.o=.pp)
# Vendor rules do not load .d files, and preprocessing can overwrite them
# with bare targets. Track product headers/includes locally instead; tests
# are host-only. A header change conservatively rebuilds the product objects.
tirtc_pro_files = $(foreach entry,$(wildcard $(1)*),$(if $(filter %/tests,$(entry)),,$(filter $(2),$(entry)) $(call tirtc_pro_files,$(entry)/,$(2))))
TIRTC_PRO_INCLUDES := $(call tirtc_pro_files,$(TOP)/$(TIRTC_DIR)/,%.h %.inc)
$(CUSTOM_COBJS) $(CUSTOM_COBJS:.o=.pp): $(TIRTC_PRO_INCLUDES)
# LVGL also compiles against the product configuration. Its object list is
# declared later by the SDK, so derive these paths without editing SDK rules.
TIRTC_PRO_LVGL_OBJS := $(patsubst $(TOP)/%.c,$(BUILDDIR)/%.o,$(call tirtc_pro_files,$(TOP)/components/thirdparty/lvgl/lvgl-8.3.10/,%.c))
$(TIRTC_PRO_LVGL_OBJS) $(TIRTC_PRO_LVGL_OBJS:.o=.pp): $(TOP)/$(TIRTC_DIR)/ui/lv_conf.h
ifneq ($(TIRTC_ASSET_INSTALLER),y)
$(CUSTOM_COBJS): $(TIRTC_AEC_STAMP)
# The SDK does not load generated .d files; rebuild the adapter when its
# included AEC implementation changes.
$(BUILDDIR)/$(TIRTC_DIR)/media/audio_device.o $(BUILDDIR)/$(TIRTC_DIR)/media/audio_device.pp: \
    $(TOP)/$(TIRTC_DIR)/media/audio_aec.inc $(if $(filter y,$(TIRTC_RECORDER)),$(TOP)/$(TIRTC_DIR)/media/recorder_dma.inc)
endif

$(BUILDDIR)/$(BINNAME).elf: $(TOP)/$(TIRTC_DIR)/tirtc_app.mk
ifeq ($(BOARD_PROFILE),nt26f9d0_prodisplay)
TIRTC_F9_BUILD_INPUTS := $(TOP)/$(TIRTC_DIR)/config \
                         $(TOP)/$(TIRTC_DIR)/tirtc_app.mk \
                         $(TOP)/$(TIRTC_DIR)/runtime/runtime.mk \
                         $(TIRTC_BOARD_PROFILE_DIR)/config.mk \
                         $(TIRTC_BOARD_PROFILE_DIR)/abi.mk \
                         $(TIRTC_BOARD_PROFILE_DIR)/audio.mk \
                         $(TIRTC_BASE_MAKE_PLAN) \
                         $(TOP)/rules/Makefile.defs \
                         $(TOP)/rules/Makefile.modem
$(CUSTOM_COBJS:.o=.pp): $(TIRTC_AEC_STAMP)
$(CUSTOM_COBJS) $(CUSTOM_COBJS:.o=.pp) $(TIRTC_PRO_LVGL_OBJS) $(TIRTC_PRO_LVGL_OBJS:.o=.pp): $(TIRTC_F9_BUILD_INPUTS)
# Native 1.7.0 main reads the application version and syncs its socket errno.
$(BUILDDIR)/components/kernel/core/main.o $(BUILDDIR)/components/kernel/core/main.pp: $(TIRTC_F9_BUILD_INPUTS) $(TIRTC_AEC_STAMP)
$(BUILDDIR)/$(BINNAME).elf: $(TIRTC_F9_BUILD_INPUTS)
endif

ifeq ($(TOOLCHAIN),GCC)
libusr-y += lib_tirtc_v04_ui.a
$(BUILDDIR)/lib/libusr/lib_tirtc_v04_ui.a: $(CUSTOM_COBJS)
	@mkdir -p $(dir $@)
	$(ECHO) AR $@
	$(Q)$(AR) -cr $@ $^
endif
