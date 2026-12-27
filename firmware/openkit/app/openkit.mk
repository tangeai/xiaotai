# SPDX-License-Identifier: MIT
# Included from the selected OpenKit application before CUSTOM_COBJS expands.
# The PM Pro external-resource installer has its own entry point.
ifneq ($(TIRTC_ASSET_INSTALLER),y)
include $(TOP)/$(XT_ROOT)/sources.mk
# Retain the BSP's original speed/space trade-off.
CFLAGS_DEFS += -DXT_ALAW_LOOKUP=TIRTC_F9_G711_FAST
CFLAGS_INC += $(addprefix -I$(TOP)/$(XT_ROOT)/,$(XT_INCLUDES))
CUSTOM_COBJSTEMP += $(addprefix $(XT_ROOT)/,$(XT_SOURCES:.c=.o))
$(addprefix $(BUILDDIR)/$(XT_ROOT)/,$(XT_SOURCES:.c=.o)): private CFLAGS += -std=gnu11
endif

# Preserve the LittleFS diagnostic file and line in both PM Pro images, without
# embedding the SDK checkout directory. Rebuild the wrapper on rule changes.
XT_LFS_OBJ := $(addprefix $(BUILDDIR)/,$(filter %/storage/tirtc_lfs.o,$(CUSTOM_COBJSTEMP)))
ifneq ($(XT_LFS_OBJ),)
$(XT_LFS_OBJ) $(XT_LFS_OBJ:.o=.pp): private CFLAGS += -fmacro-prefix-map=$(TOP)/=
$(XT_LFS_OBJ) $(XT_LFS_OBJ:.o=.pp): $(TOP)/$(XT_ROOT)/openkit.mk
endif
