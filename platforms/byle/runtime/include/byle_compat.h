#ifndef XIAOTAI_BYLE_COMPAT_H
#define XIAOTAI_BYLE_COMPAT_H

/* Beken-to-Byle source compatibility.
 *
 * The XiaoTai platform runtime was written against the Beken SDK. Most of it
 * is product logic; this header provides the Beken type names, error codes and
 * memory aliases so the sources can be copied without renaming every symbol.
 * Behaviour lives in byle_osal.c and the platform adapters. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "os/os_api.h"
#include "system/malloc.h"
#include "system/syscfg_id.h"
#include "system/generic/jiffies.h"
#include "driver/cpu/br28/asm/cpu.h"

typedef OS_MUTEX *beken_mutex_t;
typedef OS_SEM *beken_semaphore_t;
typedef const char *beken_thread_t;
typedef void *beken_thread_arg_t;
typedef void *beken_queue_t;

typedef int bk_err_t;

#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

#define BEKEN_WAIT_FOREVER 0xFFFFFFFFu
#define BEKEN_APPLICATION_PRIORITY 5

#ifndef XIAOTAI_HEADLESS
#define XIAOTAI_HEADLESS 1
#endif

#define BK_OK 0
#define BK_FAIL (-1)
#define BK_ERR_PARAM (-2)
#define BK_ERR_NO_MEM (-3)
#define BK_ERR_BUSY (-4)
#define BK_ERR_NOT_INIT (-5)
#define BK_ERR_NOT_SUPPORT (-6)
#define BK_ERR_NOT_FOUND (-7)

/* Beken heap aliases. BR28 has no PSRAM; both pools are the internal heap. */
#define psram_malloc malloc
#define psram_free free
#define psram_realloc realloc
#define psram_calloc calloc
#define os_malloc malloc
#define os_free free
#define os_calloc calloc
#define os_realloc realloc

#define bk_reboot() cpu_reset()

#define MAC_TYPE_BASE 0

int bk_get_mac(uint8_t mac[6], int type);

/* Declared by the Byle SDK (system/user_cfg.h) and the Wi-Fi driver. */
void get_random_number(uint8_t *ptr, uint8_t len);
int wifi_get_mac(unsigned char mac[6]);

static inline int bk_fill_rand(void *buffer, uint32_t size)
{
    uint8_t *cursor = (uint8_t *)buffer;
    while (size > 0) {
        uint8_t step = size > 255U ? 255U : (uint8_t)size;
        get_random_number(cursor, step);
        cursor += step;
        size -= step;
    }
    return 0;
}

#endif
