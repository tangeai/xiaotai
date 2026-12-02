#ifndef LINUX_DEVICE_ADAPTER_H
#define LINUX_DEVICE_ADAPTER_H

#include "device_adapter.h"

/** Populate POSIX defaults. The product installs its media adapter before registration. */
int linux_device_adapter_build(DeviceAdapterV1 *adapter_out);

#endif
