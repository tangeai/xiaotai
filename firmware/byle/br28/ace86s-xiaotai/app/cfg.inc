/* XiaoTai on Byle ACE86S: build configuration.
 * Included from src/byle_studio_cfg.h. Do not define SDK product macros here
 * that belong to the Byle SDK itself; only XiaoTai build identity. */
#ifndef XIAOTAI_APP_CFG_INC
#define XIAOTAI_APP_CFG_INC
#include "xiaotai_page_diag_config.h"

#define XIAOTAI_APP_EN 1
#define XIAOTAI_HEADLESS 1
/*152: retain BLE provisioning, omit classic host/profiles. */
#define XIAOTAI_CLASSIC_BT_OFF 1

#endif
