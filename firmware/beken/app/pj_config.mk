# SPDX-License-Identifier: MIT
# Allow the pinned ARM toolchain to live outside the SDK's default /opt path.
ifneq ($(strip $(XIAOTAI_TOOLCHAIN_DIR)),)
COMPILER_TOOLCHAIN_PATH := $(XIAOTAI_TOOLCHAIN_DIR)
endif
