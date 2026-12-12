/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "gpu.h"

static inline void store16(uint8_t* p, uint16_t value)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap16(value);
#endif
    *(volatile uint16_t*)p = value;
}

static inline void store32(uint8_t* p, uint32_t value)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap32(value);
#endif
    *(volatile uint32_t*)p = value;
}

static inline uint16_t load16(const uint8_t* p)
{
    uint16_t value = *(const volatile uint16_t*)p;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap16(value);
#else
    return value;
#endif
}

static inline uint32_t load32(const uint8_t* p)
{
    uint32_t value = *(const volatile uint32_t*)p;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(value);
#else
    return value;
#endif
}

enum {
    GPU_CTRL_DESC = 0,
    GPU_CTRL_AVAIL = 64,
    GPU_CTRL_USED = 128,
    GPU_CTRL_REQUEST = 192,
    GPU_CTRL_RESPONSE = 256,
    GPU_HEADER_BYTES = 24
};

uint8_t* gpuRequest(struct Gpu* gpu, uint32_t command);
const uint8_t* gpuSubmit(struct Gpu* gpu, uint32_t length, uint32_t response_type, uint32_t response_length);
bool gpuQueryDisplay(struct Gpu* gpu, bool has_edid);
