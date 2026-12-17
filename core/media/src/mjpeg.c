// SPDX-License-Identifier: MIT
/* MJPEG frame check: include/xiaotai/mjpeg.h. */
#include "xiaotai/mjpeg.h"

xiaotai_mjpeg_fault_t xiaotai_mjpeg_check(const uint8_t *data, size_t size)
{
    if (!data || size < XIAOTAI_MJPEG_MIN_SIZE) return XIAOTAI_MJPEG_EMPTY;
    if (data[0] != 0xFFU || data[1] != 0xD8U) return XIAOTAI_MJPEG_NO_SOI;
    if (data[size - 2U] != 0xFFU || data[size - 1U] != 0xD9U) return XIAOTAI_MJPEG_NO_EOI;
    return XIAOTAI_MJPEG_OK;
}

const char *xiaotai_mjpeg_fault_name(xiaotai_mjpeg_fault_t fault)
{
    switch (fault) {
    case XIAOTAI_MJPEG_OK: return "ok";
    case XIAOTAI_MJPEG_EMPTY: return "empty";
    case XIAOTAI_MJPEG_NO_SOI: return "no SOI";
    case XIAOTAI_MJPEG_NO_EOI: return "no EOI";
    }
    return "?";
}
