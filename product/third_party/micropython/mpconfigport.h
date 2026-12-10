#include <port/mpconfigport_common.h>
#include <stdbool.h>
void xiaotai_mp_hook(void);
#define MICROPY_CONFIG_ROM_LEVEL (MICROPY_CONFIG_ROM_LEVEL_MINIMUM)
#define MICROPY_ENABLE_COMPILER (1)
#define MICROPY_ENABLE_GC (1)
#if UINTPTR_MAX == UINT32_MAX
#define MICROPY_LONGINT_IMPL (MICROPY_LONGINT_IMPL_LONGLONG)
#endif
#define MICROPY_PY_GC (0)
#define MICROPY_PY_SYS (0)
#define MICROPY_ENABLE_EXTERNAL_IMPORT (0)
#define MICROPY_STACK_CHECK (1)
#define MICROPY_VM_HOOK_LOOP xiaotai_mp_hook();
#define MICROPY_VM_HOOK_RETURN xiaotai_mp_hook();
// The core Xtensa nlr tail jump can exceed the full firmware link range.
#ifdef __XTENSA__
#define MICROPY_NLR_SETJMP (1)
#endif
